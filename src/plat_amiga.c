/*
 * plat_amiga.c - plat.h on AmigaOS 3.1+ (dos.library v37+, optional
 * xpkmaster.library).
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "ab.h"

extern struct ExecBase   *SysBase;
extern struct DosLibrary *DOSBase;
static struct Library *XpkBase = NULL;
static BOOL xpk_tried = FALSE;
static LONG lasterr;

/* ---- memory, console ---------------------------------------------- */
void *mem_alloc(ULONG size) { return AllocVec(size ? size : 1, MEMF_ANY | MEMF_CLEAR); }
void  mem_free(void *p) { if (p) FreeVec(p); }

void plat_puts(const char *s)
{
    BPTR out = Output();
    if (out) Write(out, (APTR)s, (LONG)strlen(s));
}

BOOL plat_break(void) { return (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) != 0; }
void plat_now(ABDate *d) { DateStamp((struct DateStamp *)d); }
void plat_delay(ULONG ticks) { if (ticks) Delay((LONG)ticks); }

/* ---- files ---------------------------------------------------------- */
static void fail(void) { lasterr = IoErr(); }

PFile *pf_open(const char *path, int mode)
{
    BPTR fh;
    if (mode == PF_READ) fh = Open((STRPTR)path, MODE_OLDFILE);
    else if (mode == PF_WRITE) fh = Open((STRPTR)path, MODE_NEWFILE);
    else {
        fh = Open((STRPTR)path, MODE_READWRITE);
        if (fh) Seek(fh, 0, OFFSET_END);
    }
    if (!fh) fail();
    return (PFile *)fh;
}

LONG pf_read(PFile *f, void *buf, LONG len)
{
    LONG n = Read((BPTR)f, buf, len);
    if (n < 0) fail();
    return n;
}

LONG pf_write(PFile *f, const void *buf, LONG len)
{
    LONG n = Write((BPTR)f, (APTR)buf, len);
    if (n != len) fail();
    return n;
}

BOOL pf_seek(PFile *f, LONG pos)
{
    if (Seek((BPTR)f, pos, OFFSET_BEGINNING) < 0) { fail(); return FALSE; }
    return TRUE;
}

LONG pf_size(PFile *f)
{
    LONG old = Seek((BPTR)f, 0, OFFSET_END), size;
    if (old < 0) { fail(); return -1; }
    size = Seek((BPTR)f, old, OFFSET_BEGINNING);
    return size;
}

void pf_close(PFile *f) { if (f) Close((BPTR)f); }

LONG plat_ioerr(void) { return lasterr ? lasterr : IoErr(); }

void plat_errtext(LONG code, char *buf, LONG size)
{
    buf[0] = 0;
    if (code) Fault(code, NULL, (STRPTR)buf, size);
    if (!buf[0]) snprintf(buf, (size_t)size, "error %ld", code);
}

/* ---- objects -------------------------------------------------------- */
static UBYTE map_type(LONG t)
{
    switch (t) {
    case ST_SOFTLINK: return REC_SOFTLINK;
    case ST_LINKDIR:  return REC_HARDDIR;
    case ST_LINKFILE: return REC_HARDFILE;
    default:          return t > 0 ? REC_DIR : REC_FILE;
    }
}

static void fib_info(const struct FileInfoBlock *fib, PInfo *pi)
{
    memset(pi, 0, sizeof(*pi));
    pi->type = map_type(fib->fib_DirEntryType);
    pi->size = (ULONG)fib->fib_Size;
    pi->prot = (ULONG)fib->fib_Protection;
    memcpy(&pi->date, &fib->fib_Date, sizeof(pi->date));
    if (DOSBase->dl_lib.lib_Version >= 39) { pi->uid = fib->fib_OwnerUID; pi->gid = fib->fib_OwnerGID; }
    ab_strlcpy(pi->name, fib->fib_FileName, sizeof(pi->name));
    ab_strlcpy(pi->comment, fib->fib_Comment, sizeof(pi->comment));
}

BOOL plat_examine(const char *path, PInfo *pi)
{
    struct FileInfoBlock *fib;
    BPTR lock = Lock((STRPTR)path, SHARED_LOCK);
    BOOL ok = FALSE;
    if (!lock) { fail(); return FALSE; }
    fib = (struct FileInfoBlock *)AllocVec(sizeof(*fib), MEMF_ANY);
    if (fib && Examine(lock, fib)) { fib_info(fib, pi); ok = TRUE; }
    else fail();
    if (fib) FreeVec(fib);
    UnLock(lock);
    return ok;
}

LONG plat_scandir(const char *dir, PDirFn fn, void *ud)
{
    struct FileInfoBlock *fib;
    PInfo *pi;
    BPTR lock = Lock((STRPTR)dir, SHARED_LOCK);
    LONG err = 0;
    if (!lock) { fail(); return lasterr ? lasterr : ERROR_OBJECT_NOT_FOUND; }
    fib = (struct FileInfoBlock *)AllocVec(sizeof(*fib), MEMF_ANY);
    pi = (PInfo *)AllocVec(sizeof(*pi), MEMF_ANY);
    if (!fib || !pi) err = ERROR_NO_FREE_STORE;
    else if (!Examine(lock, fib)) err = IoErr();
    else if (fib->fib_DirEntryType <= 0) err = ERROR_OBJECT_WRONG_TYPE;
    else {
        while (ExNext(lock, fib)) {
            fib_info(fib, pi);
            if (!fn(ud, pi)) break;
        }
        err = IoErr();
        if (err == ERROR_NO_MORE_ENTRIES) err = 0;
    }
    if (fib) FreeVec(fib);
    if (pi) FreeVec(pi);
    UnLock(lock);
    if (err) lasterr = err;
    return err;
}

BOOL plat_readlink(const char *path, UBYTE type, char *buf, LONG size)
{
    BOOL ok = FALSE;
    buf[0] = 0;
    if (type == REC_SOFTLINK) {
        char parent[AB_PATHLEN];
        const char *name = ab_basename(path);
        BPTR dl;
        ULONG l = (ULONG)(name - path);
        if (l >= sizeof(parent)) return FALSE;
        memcpy(parent, path, l);
        parent[l] = 0;
        if (l > 1 && parent[l - 1] == '/') parent[l - 1] = 0;
        dl = Lock((STRPTR)parent, SHARED_LOCK);
        if (!dl) { fail(); return FALSE; }
        ok = ReadLink(((struct FileLock *)BADDR(dl))->fl_Task, dl, (STRPTR)name, (STRPTR)buf, (ULONG)size) != 0;
        if (!ok) fail();
        UnLock(dl);
    } else {
        BPTR lock = Lock((STRPTR)path, SHARED_LOCK);      /* resolves to the target */
        if (!lock) { fail(); return FALSE; }
        ok = NameFromLock(lock, (STRPTR)buf, size) != 0;
        UnLock(lock);
    }
    return ok;
}

BOOL plat_fullpath(const char *path, char *buf, LONG size)
{
    BPTR lock = Lock((STRPTR)path, SHARED_LOCK);
    BOOL ok;
    if (!lock) { fail(); return FALSE; }
    ok = NameFromLock(lock, (STRPTR)buf, size) != 0;
    UnLock(lock);
    return ok;
}

BOOL plat_sysvolume(char *buf, LONG size)
{
    char *p;
    if (!plat_fullpath("SYS:", buf, size)) return FALSE;
    p = ab_strchr(buf, ':');
    if (p) p[1] = 0;
    return p != NULL;
}

BOOL plat_exists(const char *path)
{
    BPTR lock = Lock((STRPTR)path, SHARED_LOCK);
    if (!lock) return FALSE;
    UnLock(lock);
    return TRUE;
}

BOOL plat_mkdir(const char *path)
{
    BPTR lock = Lock((STRPTR)path, SHARED_LOCK);
    if (lock) { UnLock(lock); return TRUE; }
    lock = CreateDir((STRPTR)path);
    if (!lock) { fail(); return FALSE; }
    UnLock(lock);
    return TRUE;
}

BOOL plat_delete(const char *path)
{
    if (DeleteFile((STRPTR)path)) return TRUE;
    if (IoErr() == ERROR_DELETE_PROTECTED) {
        SetProtection((STRPTR)path, 0);
        if (DeleteFile((STRPTR)path)) return TRUE;
    }
    fail();
    return FALSE;
}

BOOL plat_rename(const char *from, const char *to)
{
    if (Rename((STRPTR)from, (STRPTR)to)) return TRUE;
    fail();
    return FALSE;
}

BOOL plat_setprot(const char *path, ULONG prot) { return SetProtection((STRPTR)path, (LONG)prot) != 0; }

BOOL plat_setmeta(const char *path, ULONG prot, const char *comment, const ABDate *date, UWORD uid, UWORD gid)
{
    BOOL ok = TRUE;
    if (!SetComment((STRPTR)path, (STRPTR)(comment ? comment : ""))) ok = FALSE;
    if (!SetFileDate((STRPTR)path, (struct DateStamp *)date)) ok = FALSE;
    if ((uid || gid) && DOSBase->dl_lib.lib_Version >= 39)
        SetOwner((STRPTR)path, ((LONG)uid << 16) | gid);
    if (!SetProtection((STRPTR)path, (LONG)prot)) ok = FALSE;
    if (!ok) fail();
    return ok;
}

BOOL plat_makelink(const char *path, const char *target, BOOL soft)
{
    BOOL ok;
    if (soft) ok = MakeLink((STRPTR)path, (LONG)target, TRUE) != 0;
    else {
        BPTR lock = Lock((STRPTR)target, SHARED_LOCK);
        if (!lock) { fail(); return FALSE; }
        ok = MakeLink((STRPTR)path, (LONG)lock, FALSE) != 0;
        UnLock(lock);
    }
    if (!ok) fail();
    return ok;
}

/* The DOS type of the partition behind a handler port, from its mount
 * entry (FileSysStartupMsg -> DosEnvec), or 0. */
static ULONG env_dostype(struct MsgPort *port)
{
    struct DosList *dl;
    ULONG t = 0;
    dl = LockDosList(LDF_DEVICES | LDF_READ);
    while ((dl = NextDosEntry(dl, LDF_DEVICES)) != NULL) {
        struct FileSysStartupMsg *fssm;
        struct DosEnvec *de;
        if (dl->dol_Task != port) continue;
        fssm = (struct FileSysStartupMsg *)BADDR(dl->dol_misc.dol_handler.dol_Startup);
        if ((ULONG)fssm < 0x400 || !TypeOfMem(fssm)) break;
        de = (struct DosEnvec *)BADDR(fssm->fssm_Environ);
        if ((ULONG)de < 0x400 || !TypeOfMem(de)) break;
        if (de->de_TableSize >= DE_DOSTYPE) t = de->de_DosType;
        break;
    }
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return t;
}

BOOL plat_volinfo(const char *path, char *volname, LONG size, ULONG *dostype, ULONG *blocksize)
{
    struct InfoData *id;
    BPTR lock = Lock((STRPTR)path, SHARED_LOCK);
    char *p;
    BOOL ok = FALSE;
    *dostype = *blocksize = 0;
    volname[0] = 0;
    if (!lock) { fail(); return FALSE; }
    id = (struct InfoData *)AllocVec(sizeof(*id), MEMF_ANY | MEMF_CLEAR);
    if (id && Info(lock, id)) {
        *blocksize = (ULONG)id->id_BytesPerBlock;
        *dostype = env_dostype(((struct FileLock *)BADDR(lock))->fl_Task);
        if (!*dostype) *dostype = (ULONG)id->id_DiskType;
        ok = TRUE;
    }
    if (NameFromLock(lock, (STRPTR)volname, size)) {
        p = ab_strchr(volname, ':');
        if (p) *p = 0;
    }
    if (id) FreeVec(id);
    UnLock(lock);
    return ok;
}

PFile *plat_lockfile(const char *path)
{
    BPTR fh = Open((STRPTR)path, MODE_NEWFILE);        /* exclusive while open */
    return (PFile *)fh;
}

void plat_unlockfile(PFile *f, const char *path)
{
    if (!f) return;
    Close((BPTR)f);
    DeleteFile((STRPTR)path);
}

const char *plat_jobdir(void) { return "ENVARC:AmiBackup"; }

static APTR saved_winptr;
static BOOL quiet_on;
void plat_quiet(BOOL on)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    if (on && !quiet_on) { saved_winptr = me->pr_WindowPtr; me->pr_WindowPtr = (APTR)-1; quiet_on = TRUE; }
    else if (!on && quiet_on) { me->pr_WindowPtr = saved_winptr; quiet_on = FALSE; }
}

/* ---- the scheduler's public port -------------------------------- */
#define PORTNAME "AmiBackup.scheduler"
static struct MsgPort *dport;

BOOL plat_daemon_begin(void)
{
    struct MsgPort *p = CreateMsgPort();
    if (!p) return FALSE;
    Forbid();
    if (FindPort((STRPTR)PORTNAME)) { Permit(); DeleteMsgPort(p); return FALSE; }
    p->mp_Node.ln_Name = (char *)PORTNAME;
    p->mp_Node.ln_Pri = 0;
    AddPort(p);
    Permit();
    dport = p;
    return TRUE;
}

BOOL plat_daemon_quit(void) { return FALSE; }       /* a stop request arrives as Ctrl-C */

void plat_daemon_end(void)
{
    if (!dport) return;
    RemPort(dport);
    DeleteMsgPort(dport);
    dport = NULL;
}

BOOL plat_daemon_running(void)
{
    BOOL r;
    Forbid();
    r = FindPort((STRPTR)PORTNAME) != NULL;
    Permit();
    return r;
}

BOOL plat_daemon_stop(void)
{
    struct MsgPort *p;
    BOOL r = FALSE;
    Forbid();
    p = FindPort((STRPTR)PORTNAME);
    if (p && p->mp_SigTask) { Signal((struct Task *)p->mp_SigTask, SIGBREAKF_CTRL_C); r = TRUE; }
    Permit();
    return r;
}

/* ---- XPK (own bindings: no XPK SDK needed) -------------------------- */
#define XPK_TagBase      (TAG_USER + ('X' << 8) + 'P')
#define XPK_InBuf        (XPK_TagBase + 0x03)
#define XPK_OutBuf       (XPK_TagBase + 0x12)
#define XPK_InLen        (XPK_TagBase + 0x20)
#define XPK_OutBufLen    (XPK_TagBase + 0x21)
#define XPK_GetOutLen    (XPK_TagBase + 0x22)
#define XPK_PackMethod   (XPK_TagBase + 0x2a)
#define XPK_PackersQuery (XPK_TagBase + 0x32)

#define XpkPack(tags)   LP1(42, LONG, XpkPack, struct TagItem *, (tags), a0, , XpkBase)
#define XpkUnpack(tags) LP1(48, LONG, XpkUnpack, struct TagItem *, (tags), a0, , XpkBase)
#define XpkQuery(tags)  LP1(84, LONG, XpkQuery, struct TagItem *, (tags), a0, , XpkBase)
#define XpkFault(code, header, buffer, size) \
    LP4(108, ULONG, XpkFault, LONG, (code), d0, STRPTR, (header), a0, STRPTR, (buffer), a1, ULONG, (size), d1, , XpkBase)

struct XpkPackerList { ULONG xpl_NumPackers; UBYTE xpl_Packer[100][6]; };

BOOL xpk_available(void)
{
    if (!xpk_tried) { xpk_tried = TRUE; XpkBase = OpenLibrary("xpkmaster.library", 2); }
    return XpkBase != NULL;
}

void xpk_close(void)
{
    if (XpkBase) CloseLibrary(XpkBase);
    XpkBase = NULL;
    xpk_tried = FALSE;
}

LONG xpk_pack(const char *method, const UBYTE *in, ULONG inlen, UBYTE *out, ULONG outsize, ULONG *outlen)
{
    struct TagItem t[7];
    ULONG len = 0;
    LONG rc;
    if (!xpk_available()) return -15;
    t[0].ti_Tag = XPK_InBuf;      t[0].ti_Data = (ULONG)in;
    t[1].ti_Tag = XPK_InLen;      t[1].ti_Data = inlen;
    t[2].ti_Tag = XPK_OutBuf;     t[2].ti_Data = (ULONG)out;
    t[3].ti_Tag = XPK_OutBufLen;  t[3].ti_Data = outsize;
    t[4].ti_Tag = XPK_GetOutLen;  t[4].ti_Data = (ULONG)&len;
    t[5].ti_Tag = XPK_PackMethod; t[5].ti_Data = (ULONG)method;
    t[6].ti_Tag = TAG_DONE;       t[6].ti_Data = 0;
    rc = XpkPack(t);
    *outlen = len;
    return rc;
}

LONG xpk_unpack(const UBYTE *in, ULONG inlen, UBYTE *out, ULONG outsize, ULONG *outlen)
{
    struct TagItem t[6];
    ULONG len = 0;
    LONG rc;
    if (!xpk_available()) return -15;
    t[0].ti_Tag = XPK_InBuf;      t[0].ti_Data = (ULONG)in;
    t[1].ti_Tag = XPK_InLen;      t[1].ti_Data = inlen;
    t[2].ti_Tag = XPK_OutBuf;     t[2].ti_Data = (ULONG)out;
    t[3].ti_Tag = XPK_OutBufLen;  t[3].ti_Data = outsize;
    t[4].ti_Tag = XPK_GetOutLen;  t[4].ti_Data = (ULONG)&len;
    t[5].ti_Tag = TAG_DONE;       t[5].ti_Data = 0;
    rc = XpkUnpack(t);
    *outlen = len;
    return rc;
}

void xpk_errtext(LONG code, char *buf, LONG size)
{
    buf[0] = 0;
    if (xpk_available()) XpkFault(code, NULL, (STRPTR)buf, (ULONG)size);
    if (!buf[0]) snprintf(buf, (size_t)size, "XPK error %ld", code);
}

LONG xpk_methods(char names[][6], LONG max)
{
    struct XpkPackerList *pl;
    struct TagItem t[2];
    LONG i, n = 0;
    if (!xpk_available()) return 0;
    pl = (struct XpkPackerList *)AllocVec(sizeof(*pl), MEMF_ANY | MEMF_CLEAR);
    if (!pl) return 0;
    t[0].ti_Tag = XPK_PackersQuery; t[0].ti_Data = (ULONG)pl;
    t[1].ti_Tag = TAG_DONE;         t[1].ti_Data = 0;
    if (XpkQuery(t) == 0)
        for (i = 0; i < (LONG)pl->xpl_NumPackers && i < 100 && n < max; i++) {
            memcpy(names[n], pl->xpl_Packer[i], 5);
            names[n][5] = 0;
            n++;
        }
    FreeVec(pl);
    return n;
}

/* ---- starting the scheduler ------------------------------------------ */
char AmiBackup_Path[AB_PATHLEN];      /* set by main.c */

BOOL plat_start_daemon(void)
{
    char cmd[AB_PATHLEN + 40];
    struct TagItem t[3];
    BPTR in, out;
    LONG rc;
    if (!AmiBackup_Path[0]) return FALSE;
    snprintf(cmd, sizeof(cmd), "Run >NIL: \"%s\" SCHEDULER QUIET", AmiBackup_Path);
    in = Open((STRPTR)"NIL:", MODE_OLDFILE);
    out = Open((STRPTR)"NIL:", MODE_NEWFILE);
    t[0].ti_Tag = SYS_Input;  t[0].ti_Data = (ULONG)in;
    t[1].ti_Tag = SYS_Output; t[1].ti_Data = (ULONG)out;
    t[2].ti_Tag = TAG_DONE;   t[2].ti_Data = 0;
    rc = SystemTagList((STRPTR)cmd, t);
    if (in) Close(in);
    if (out) Close(out);
    return rc == 0;
}

/* ---- job scripts ----------------------------------------------------- */
LONG plat_run_command(const char *cmd, const char *outpath)
{
    struct TagItem t[3];
    BPTR in, out;
    LONG rc;
    in = Open((STRPTR)"NIL:", MODE_OLDFILE);
    out = Open((STRPTR)outpath, MODE_NEWFILE);
    if (!out) out = Open((STRPTR)"NIL:", MODE_NEWFILE);
    if (!in || !out) { if (in) Close(in); if (out) Close(out); return -1; }
    t[0].ti_Tag = SYS_Input;  t[0].ti_Data = (ULONG)in;
    t[1].ti_Tag = SYS_Output; t[1].ti_Data = (ULONG)out;
    t[2].ti_Tag = TAG_DONE;   t[2].ti_Data = 0;
    rc = SystemTagList((STRPTR)cmd, t);       /* synchronous: the handles stay ours */
    Close(in);
    Close(out);
    return rc;
}

const char *plat_script_out(void)
{
    static char p[40];
    BPTR l;
    if (!p[0]) {
        l = Lock((STRPTR)"T:", SHARED_LOCK);          /* T: is not always assigned */
        snprintf(p, sizeof(p), "%sAmiBackup.script.%lx", l ? "T:" : "RAM:", (ULONG)FindTask(NULL));
        if (l) UnLock(l);
    }
    return p;
}

/* ---- the mounted volumes --------------------------------------------- */
static void bstr_copy(BPTR b, char *out, ULONG size, const char *suffix)
{
    const UBYTE *s = (const UBYTE *)BADDR(b);
    ULONG n = s ? s[0] : 0;
    if (n + strlen(suffix) + 1 > size) n = size - strlen(suffix) - 1;
    if (s) memcpy(out, s + 1, n);
    out[n] = 0;
    ab_strlcat(out, suffix, size);
}

LONG plat_volumes(char name[][64], char dev[][32], LONG max)
{
    struct DosList *dl;
    struct MsgPort *task[64];
    LONG n = 0, i;
    if (max > 64) max = 64;
    /* copy while the list is locked; no DOS calls in between */
    dl = LockDosList(LDF_VOLUMES | LDF_READ);
    while (n < max && (dl = NextDosEntry(dl, LDF_VOLUMES)) != NULL) {
        BOOL dup = FALSE;
        if (!dl->dol_Task) continue;                   /* not inserted */
        bstr_copy(dl->dol_Name, name[n], 64, ":");
        for (i = 0; i < n; i++) if (!ab_stricmp(name[i], name[n])) dup = TRUE;
        if (dup) continue;
        task[n] = dl->dol_Task;
        dev[n][0] = 0;
        n++;
    }
    UnLockDosList(LDF_VOLUMES | LDF_READ);
    dl = LockDosList(LDF_DEVICES | LDF_READ);
    while ((dl = NextDosEntry(dl, LDF_DEVICES)) != NULL) {
        if (!dl->dol_Task) continue;
        for (i = 0; i < n; i++)
            if (task[i] == dl->dol_Task && !dev[i][0]) bstr_copy(dl->dol_Name, dev[i], 32, ":");
    }
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return n;
}

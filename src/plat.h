/*
 * plat.h - everything AmiBackup's engine needs from the operating system.
 *
 * The engine (backup, restore, catalogs, archives, scheduling) only talks
 * to the system through these calls.  src/plat_amiga.c implements them
 * with dos.library; host/plat_host.c with POSIX, so the same engine runs
 * and is tested on Linux (protection bits and comments live in extended
 * attributes there).
 */
#ifndef PLAT_H
#define PLAT_H

#include "abtypes.h"

/* ---- memory (always cleared) ------------------------------------------ */
void *mem_alloc(ULONG size);
void  mem_free(void *p);

/* ---- console output and break ---------------------------------------- */
void  plat_puts(const char *s);        /* to the Shell / stdout            */
BOOL  plat_break(void);                /* Ctrl-C pressed (and clears it)   */

/* ---- time -------------------------------------------------------------- */
void  plat_now(ABDate *d);             /* local time                        */
void  plat_delay(ULONG ticks);         /* 50 ticks = 1 second               */

/* ---- files ------------------------------------------------------------- */
typedef struct PFile PFile;
#define PF_READ   0                    /* existing file, shared             */
#define PF_WRITE  1                    /* create or truncate                */
#define PF_APPEND 2                    /* create or append at the end       */
PFile *pf_open(const char *path, int mode);
LONG   pf_read(PFile *f, void *buf, LONG len);         /* -1 = error */
LONG   pf_write(PFile *f, const void *buf, LONG len);  /* -1 = error */
BOOL   pf_seek(PFile *f, LONG pos);                    /* from the start */
LONG   pf_size(PFile *f);                              /* -1 = error */
void   pf_close(PFile *f);

/* Error code of the last failed call (AmigaDOS IoErr() numbers; the host
 * maps errno onto the common ones) and its text. */
LONG  plat_ioerr(void);
void  plat_errtext(LONG code, char *buf, LONG size);
#define ABERR_NOT_FOUND   205      /* ERROR_OBJECT_NOT_FOUND */
#define ABERR_IN_USE      202      /* ERROR_OBJECT_IN_USE    */
#define ABERR_EXISTS      203      /* ERROR_OBJECT_EXISTS    */
#define ABERR_DISK_FULL   221      /* ERROR_DISK_FULL        */
#define ABERR_NAME_LONG   210      /* ERROR_INVALID_COMPONENT_NAME */

/* ---- objects ----------------------------------------------------------- */
typedef struct {
    UBYTE  type;                       /* REC_FILE, REC_DIR, REC_SOFTLINK, REC_HARDFILE, REC_HARDDIR */
    ULONG  size;
    ULONG  prot;
    ABDate date;
    UWORD  uid, gid;
    char   name[AB_NAMELEN];
    char   comment[AB_COMMENTLEN];
} PInfo;

/* Information about one object, links are not followed. */
BOOL  plat_examine(const char *path, PInfo *pi);

/* Every entry of a directory, in no particular order.  The callback
 * returns FALSE to stop.  Returns 0 or an error code. */
typedef BOOL (*PDirFn)(void *ud, const PInfo *pi);
LONG  plat_scandir(const char *dir, PDirFn fn, void *ud);

/* The mounted volumes: name[i] like "Work:", dev[i] the device ("DH1:")
 * or "".  Linux: the directories in AMIBACKUP_ROOTS (';'-separated), or
 * "/".  Returns the count. */
LONG  plat_volumes(char name[][64], char dev[][32], LONG max);

/* Soft link: the text stored in it.  Hard link: the full path of the
 * object it points to.  FALSE if it cannot be read. */
BOOL  plat_readlink(const char *path, UBYTE type, char *buf, LONG size);

/* Canonical full path of an existing object ("Workbench:Devs"). */
BOOL  plat_fullpath(const char *path, char *buf, LONG size);

/* The volume the system runs from ("Workbench:").  FALSE if not known. */
BOOL  plat_sysvolume(char *buf, LONG size);

BOOL  plat_exists(const char *path);
BOOL  plat_mkdir(const char *path);              /* TRUE if it exists afterwards */
BOOL  plat_delete(const char *path);
BOOL  plat_rename(const char *from, const char *to);
BOOL  plat_setmeta(const char *path, ULONG prot, const char *comment,
                   const ABDate *date, UWORD uid, UWORD gid);
BOOL  plat_setprot(const char *path, ULONG prot);
BOOL  plat_makelink(const char *path, const char *target, BOOL soft);

/* The filesystem an object is on: volume name, DOS type, block size. */
BOOL  plat_volinfo(const char *path, char *volname, LONG size,
                   ULONG *dostype, ULONG *blocksize);

/* An exclusive marker file: held open until plat_unlockfile.  NULL if
 * someone else holds it. */
PFile *plat_lockfile(const char *path);
void   plat_unlockfile(PFile *f, const char *path);


/* Where the job files are ("ENVARC:AmiBackup" on the Amiga). */
const char *plat_jobdir(void);

/* No "Please insert volume" requesters for this process (TRUE) or the
 * normal behaviour again (FALSE). */
void  plat_quiet(BOOL on);

/* The scheduler: one per machine.  begin = FALSE if one runs already.
 * quit = another AmiBackup asked it to stop. */
BOOL  plat_daemon_begin(void);
BOOL  plat_daemon_quit(void);
void  plat_daemon_end(void);
BOOL  plat_daemon_running(void);
BOOL  plat_daemon_stop(void);      /* ask a running scheduler to stop */
BOOL  plat_start_daemon(void);     /* start "AmiBackup SCHEDULER" in the background */

/* ---- the note in the Workbench title bar (src/barnote.c) -------------- */
void  plat_bar_begin(void);
void  plat_bar_show(LONG permille);    /* how far, -1 = not known */
void  plat_bar_end(void);

/* ---- job scripts ------------------------------------------------------- */
/* Run a command line (a Shell command, e.g. "Execute S:Mount-Backup"),
 * its output into the file out; returns its return code, -1 if it could
 * not be started. */
LONG  plat_run_command(const char *cmd, const char *out);
/* Where a script's output goes for a moment (T: on the Amiga). */
const char *plat_script_out(void);

/* ---- XPK ------------------------------------------------------------- */
BOOL  xpk_available(void);
/* Pack/unpack one buffer.  Return 0 and the output length, or an XPK
 * error code (negative). */
LONG  xpk_pack(const char *method, const UBYTE *in, ULONG inlen,
               UBYTE *out, ULONG outsize, ULONG *outlen);
LONG  xpk_unpack(const UBYTE *in, ULONG inlen, UBYTE *out, ULONG outsize,
                 ULONG *outlen);
void  xpk_errtext(LONG code, char *buf, LONG size);
/* Names of the installed packers, for the GUI.  Returns the count. */
LONG  xpk_methods(char names[][6], LONG max);
void  xpk_close(void);

#endif

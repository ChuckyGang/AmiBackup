/*
 * plat_host.c - plat.h on Linux, for the host build and the tests.
 *
 * Amiga protection bits and file comments are kept in extended attributes
 * (user.amiga.prot as 8 hex digits, user.amiga.comment), so a backup and
 * restore on Linux can be checked for everything AmiBackup stores.
 * Without the attribute, protection bits come from the mode (rwed).
 * "Volumes" do not exist: volume name "host", DOS type 0.
 * Compression: the host has no XPK; the method "TEST" is a simple RLE
 * packer so that the packed-chunk paths get tested.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/xattr.h>
#include <sys/wait.h>
#include <limits.h>
#include "ab.h"

static LONG lasterr;

static LONG map_errno(int e)
{
    switch (e) {
    case ENOENT: case ENOTDIR: return ABERR_NOT_FOUND;
    case EEXIST: return ABERR_EXISTS;
    case ENOSPC: return ABERR_DISK_FULL;
    case EBUSY: case ETXTBSY: return ABERR_IN_USE;
    case ENAMETOOLONG: return ABERR_NAME_LONG;
    case EACCES: case EPERM: return 222;            /* delete protected / no access */
    default: return 1000 + e;
    }
}
static void fail(void) { lasterr = map_errno(errno); }

void *mem_alloc(ULONG size) { return calloc(1, size ? size : 1); }
void  mem_free(void *p) { free(p); }

void plat_puts(const char *s) { fputs(s, stdout); fflush(stdout); }

static volatile int ctrlc;
static void on_int(int s) { (void)s; ctrlc = 1; }
BOOL plat_break(void)
{
    static int armed;
    if (!armed) { signal(SIGINT, on_int); armed = 1; }
    if (getenv("AMIBACKUP_BREAK_AFTER")) {          /* test knob: "break" after n checks */
        static long n = -1;
        if (n < 0) n = atol(getenv("AMIBACKUP_BREAK_AFTER"));
        if (n-- == 0) return TRUE;
    }
    if (ctrlc) { ctrlc = 0; return TRUE; }
    return FALSE;
}

/* time_t <-> DateStamp in local time; AMIBACKUP_NOW=<stamp> fixes "now" */
static void tm_to_date(const struct tm *t, ABDate *d)
{
    LONG days = ab_days_from_ymd(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday);
    d->days = days < 0 ? 0 : (ULONG)days;
    d->mins = (ULONG)(t->tm_hour * 60 + t->tm_min);
    d->ticks = (ULONG)t->tm_sec * 50;
}

static void time_to_date(time_t tt, long nsec, ABDate *d)
{
    struct tm t;
    localtime_r(&tt, &t);
    tm_to_date(&t, d);
    d->ticks += (ULONG)(nsec / 20000000L);
}

static time_t date_to_time(const ABDate *d, long *nsec)
{
    struct tm t;
    LONG y, m, dd;
    memset(&t, 0, sizeof(t));
    ab_date_ymd(d, &y, &m, &dd);
    t.tm_year = (int)y - 1900; t.tm_mon = (int)m - 1; t.tm_mday = (int)dd;
    t.tm_hour = (int)(d->mins / 60); t.tm_min = (int)(d->mins % 60); t.tm_sec = (int)(d->ticks / 50);
    t.tm_isdst = -1;
    *nsec = (long)(d->ticks % 50) * 20000000L;
    return mktime(&t);
}

void plat_now(ABDate *d)
{
    const char *e = getenv("AMIBACKUP_NOW");
    struct timespec ts;
    if (e && ab_parse_date(e, d, FALSE)) return;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_to_date(ts.tv_sec, 0, d);
}

void plat_delay(ULONG ticks) { usleep((useconds_t)ticks * 20000); }

/* ---- files -------------------------------------------------------- */
struct PFile { int fd; };

PFile *pf_open(const char *path, int mode)
{
    int fl = mode == PF_READ ? O_RDONLY : mode == PF_WRITE ? (O_RDWR | O_CREAT | O_TRUNC) : (O_RDWR | O_CREAT | O_APPEND);
    int fd = open(path, fl, 0644);
    PFile *f;
    if (fd < 0) { fail(); return NULL; }
    if (mode == PF_READ) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) { close(fd); lasterr = 212; return NULL; }
    }
    f = (PFile *)malloc(sizeof(*f));
    f->fd = fd;
    return f;
}

LONG pf_read(PFile *f, void *buf, LONG len)
{
    ssize_t n = read(f->fd, buf, (size_t)len);
    if (n < 0) { fail(); return -1; }
    if (getenv("AMIBACKUP_READ_FAIL")) {             /* test knob: files named *readfail* */
        char p[64], l[AB_PATHLEN];
        ssize_t k;
        snprintf(p, sizeof(p), "/proc/self/fd/%d", f->fd);
        k = readlink(p, l, sizeof(l) - 1);
        if (k > 0) { l[k] = 0; if (strstr(l, "readfail") && lseek(f->fd, 0, SEEK_CUR) > 70000) { lasterr = 1005; return -1; } }
    }
    return (LONG)n;
}

LONG pf_write(PFile *f, const void *buf, LONG len)
{
    ssize_t n = write(f->fd, buf, (size_t)len);
    if (n != len) { fail(); return -1; }
    return (LONG)n;
}

BOOL pf_seek(PFile *f, LONG pos) { if (lseek(f->fd, pos, SEEK_SET) < 0) { fail(); return FALSE; } return TRUE; }
LONG pf_size(PFile *f) { struct stat st; if (fstat(f->fd, &st)) { fail(); return -1; } return (LONG)st.st_size; }
void pf_close(PFile *f) { if (f) { close(f->fd); free(f); } }

LONG plat_ioerr(void) { return lasterr; }

void plat_errtext(LONG code, char *buf, LONG size)
{
    const char *t;
    switch (code) {
    case ABERR_NOT_FOUND: t = "object not found"; break;
    case ABERR_EXISTS:    t = "object already exists"; break;
    case ABERR_DISK_FULL: t = "disk is full"; break;
    case ABERR_IN_USE:    t = "object in use"; break;
    case ABERR_NAME_LONG: t = "invalid component name"; break;
    case 212:             t = "object is not of required type"; break;
    case 222:             t = "file is protected from deletion"; break;
    default:
        if (code > 1000) { snprintf(buf, (size_t)size, "%s", strerror((int)(code - 1000))); return; }
        snprintf(buf, (size_t)size, "error %ld", (LONG)code); return;
    }
    snprintf(buf, (size_t)size, "%s", t);
}

/* ---- objects ------------------------------------------------------ */
static ULONG mode_prot(mode_t m)
{
    ULONG p = 0;                                 /* rwed bits set = NOT allowed */
    if (!(m & S_IRUSR)) p |= 8;
    if (!(m & S_IWUSR)) p |= 4 | 1;
    if (!(m & S_IXUSR) && !S_ISDIR(m)) p |= 2;
    return p;
}

static BOOL stat_info(const char *path, const char *name, PInfo *pi)
{
    struct stat st;
    char v[100];
    ssize_t n;
    if (lstat(path, &st)) { fail(); return FALSE; }
    memset(pi, 0, sizeof(*pi));
    ab_strlcpy(pi->name, name, sizeof(pi->name));
    pi->type = S_ISDIR(st.st_mode) ? REC_DIR : S_ISLNK(st.st_mode) ? REC_SOFTLINK : REC_FILE;
    pi->size = pi->type == REC_FILE ? (ULONG)st.st_size : 0;
    time_to_date(st.st_mtim.tv_sec, st.st_mtim.tv_nsec, &pi->date);
    if (pi->type == REC_SOFTLINK) return TRUE;
    n = getxattr(path, "user.amiga.prot", v, sizeof(v) - 1);
    if (n > 0) { v[n] = 0; pi->prot = (ULONG)strtoul(v, NULL, 16); }
    else pi->prot = mode_prot(st.st_mode);
    n = getxattr(path, "user.amiga.comment", pi->comment, sizeof(pi->comment) - 1);
    pi->comment[n > 0 ? n : 0] = 0;
    return TRUE;
}

BOOL plat_examine(const char *path, PInfo *pi)
{
    char real[PATH_MAX];
    const char *p = path;
    struct stat st;
    if (stat(path, &st)) { fail(); return FALSE; }       /* follows links, like Lock() */
    if (realpath(path, real)) p = real;
    return stat_info(p, ab_basename(path), pi);
}

LONG plat_scandir(const char *dir, PDirFn fn, void *ud)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    PInfo pi;
    char path[AB_PATHLEN];
    if (!d) { fail(); return lasterr; }
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ab_join(path, sizeof(path), dir, e->d_name);
        if (!stat_info(path, e->d_name, &pi)) continue;
        if (!fn(ud, &pi)) break;
    }
    closedir(d);
    return 0;
}

BOOL plat_readlink(const char *path, UBYTE type, char *buf, LONG size)
{
    ssize_t n;
    if (type != REC_SOFTLINK) {
        char r[PATH_MAX];
        if (!realpath(path, r)) { fail(); return FALSE; }
        ab_strlcpy(buf, r, (ULONG)size);
        return TRUE;
    }
    n = readlink(path, buf, (size_t)size - 1);
    if (n < 0) { fail(); return FALSE; }
    buf[n] = 0;
    return TRUE;
}

BOOL plat_fullpath(const char *path, char *buf, LONG size)
{
    char r[PATH_MAX];
    if (!realpath(path, r)) { fail(); return FALSE; }
    ab_strlcpy(buf, r, (ULONG)size);
    return TRUE;
}

static void bar_log(const char *what, long v)     /* no title bar here: a file for the tests */
{
    const char *p = getenv("AMIBACKUP_BARLOG");
    FILE *f = p ? fopen(p, "a") : NULL;
    if (f) { fprintf(f, "%s %ld\n", what, v); fclose(f); }
}
void plat_bar_begin(void) { bar_log("begin", 0); }
void plat_bar_show(LONG permille) { bar_log("show", (long)permille); }
void plat_bar_end(void) { bar_log("end", 0); }

BOOL plat_sysvolume(char *buf, LONG size)         /* for the tests */
{
    const char *s = getenv("AMIBACKUP_SYS");
    return s && plat_fullpath(s, buf, size);
}

BOOL plat_exists(const char *path) { struct stat st; return stat(path, &st) == 0; }

BOOL plat_mkdir(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode);
    if (mkdir(path, 0755)) { fail(); return FALSE; }
    return TRUE;
}

BOOL plat_delete(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) { fail(); return FALSE; }
    if (S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path)) { fail(); return FALSE; }
    return TRUE;
}

BOOL plat_rename(const char *from, const char *to)
{
    if (plat_exists(to)) { lasterr = ABERR_EXISTS; return FALSE; }   /* like AmigaDOS */
    if (rename(from, to)) { fail(); return FALSE; }
    return TRUE;
}

BOOL plat_setprot(const char *path, ULONG prot)
{
    char v[16];
    snprintf(v, sizeof(v), "%08lx", (ULONG)prot);
    return setxattr(path, "user.amiga.prot", v, 8, 0) == 0;
}

BOOL plat_setmeta(const char *path, ULONG prot, const char *comment, const ABDate *date, UWORD uid, UWORD gid)
{
    struct timespec ts[2];
    long ns;
    BOOL ok = TRUE;
    (void)uid; (void)gid;
    if (comment && comment[0]) { if (setxattr(path, "user.amiga.comment", comment, strlen(comment), 0)) ok = FALSE; }
    else removexattr(path, "user.amiga.comment");
    if (!plat_setprot(path, prot)) ok = FALSE;
    ts[0].tv_sec = ts[1].tv_sec = date_to_time(date, &ns);
    ts[0].tv_nsec = ts[1].tv_nsec = ns;
    if (utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW)) ok = FALSE;
    if (!ok) fail();
    return ok;
}

BOOL plat_makelink(const char *path, const char *target, BOOL soft)
{
    if ((soft ? symlink(target, path) : link(target, path)) == 0) return TRUE;
    fail();
    return FALSE;
}

BOOL plat_volinfo(const char *path, char *volname, LONG size, ULONG *dostype, ULONG *blocksize)
{
    const char *e = getenv("AMIBACKUP_DOSTYPE");          /* test knob */
    if (!plat_exists(path)) return FALSE;
    ab_strlcpy(volname, "host", (ULONG)size);
    *dostype = e ? (ULONG)strtoul(e, NULL, 16) : 0;
    *blocksize = 512;
    return TRUE;
}

PFile *plat_lockfile(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    PFile *f;
    if (fd < 0) return NULL;
    if (flock(fd, LOCK_EX | LOCK_NB)) { close(fd); return NULL; }
    f = (PFile *)malloc(sizeof(*f));
    f->fd = fd;
    return f;
}

void plat_unlockfile(PFile *f, const char *path)
{
    if (!f) return;
    unlink(path);
    close(f->fd);
    free(f);
}

LONG plat_run_command(const char *cmd, const char *outpath)
{
    char *full = malloc(strlen(cmd) + strlen(outpath) + 32);
    int st;
    if (!full) return -1;
    sprintf(full, "( %s ) </dev/null >'%s' 2>&1", cmd, outpath);
    fflush(stdout);
    st = system(full);
    free(full);
    if (st == -1 || !WIFEXITED(st)) return -1;
    if (WEXITSTATUS(st) == 127) return -1;          /* the shell found no such command */
    return WEXITSTATUS(st);
}

const char *plat_script_out(void)
{
    static char p[64];
    if (!p[0]) snprintf(p, sizeof(p), "/tmp/amibackup-script.%ld", (long)getpid());
    return p;
}

const char *plat_jobdir(void)
{
    static char d[AB_PATHLEN];
    const char *e = getenv("AMIBACKUP_JOBS");
    if (e) return e;
    snprintf(d, sizeof(d), "%s/.amibackup", getenv("HOME") ? getenv("HOME") : ".");
    return d;
}

void plat_quiet(BOOL on) { (void)on; }

static char pidfile[AB_PATHLEN];
static int  pidfd = -1;
static void pidpath(void) { snprintf(pidfile, sizeof(pidfile), "%s/scheduler.lock", plat_jobdir()); }

BOOL plat_daemon_begin(void)
{
    plat_mkdir(plat_jobdir());
    pidpath();
    pidfd = open(pidfile, O_RDWR | O_CREAT, 0644);
    if (pidfd < 0 || flock(pidfd, LOCK_EX | LOCK_NB)) { if (pidfd >= 0) close(pidfd); pidfd = -1; return FALSE; }
    return TRUE;
}
BOOL plat_daemon_quit(void) { return FALSE; }
void plat_daemon_end(void) { if (pidfd >= 0) { close(pidfd); pidfd = -1; } }
BOOL plat_daemon_running(void)
{
    int fd, busy;
    pidpath();
    fd = open(pidfile, O_RDWR);
    if (fd < 0) return FALSE;
    busy = flock(fd, LOCK_EX | LOCK_NB) != 0;
    close(fd);
    return busy;
}
BOOL plat_daemon_stop(void) { return FALSE; }

/* ---- "XPK": RLE method TEST ---------------------------------------- */
BOOL xpk_available(void) { return !getenv("AMIBACKUP_NOXPK"); }        /* test knob: as if not installed */
void xpk_close(void) {}

LONG xpk_pack(const char *method, const UBYTE *in, ULONG inlen, UBYTE *out, ULONG outsize, ULONG *outlen)
{
    ULONG i = 0, o = 4;
    if (strcmp(method, "TEST")) return -18;            /* XPKERR_NOMETHOD */
    memcpy(out, "RLE1", 4);
    while (i < inlen) {
        ULONG run = 1;
        while (i + run < inlen && in[i + run] == in[i] && run < 255) run++;
        if (o + 2 > outsize) return -10;                 /* XPKERR_SMALLBUF */
        out[o++] = (UBYTE)run;
        out[o++] = in[i];
        i += run;
    }
    *outlen = o;
    return 0;
}

LONG xpk_unpack(const UBYTE *in, ULONG inlen, UBYTE *out, ULONG outsize, ULONG *outlen)
{
    ULONG i = 4, o = 0;
    if (inlen < 4 || memcmp(in, "RLE1", 4)) return -9;  /* XPKERR_WRONGFORM */
    while (i + 1 < inlen) {
        ULONG run = in[i++];
        if (o + run > outsize) return -10;
        memset(out + o, in[i++], run);
        o += run;
    }
    *outlen = o;
    return 0;
}

void xpk_errtext(LONG code, char *buf, LONG size) { snprintf(buf, (size_t)size, "XPK error %ld", (LONG)code); }

LONG xpk_methods(char names[][6], LONG max)
{
    if (max < 1 || !xpk_available()) return 0;
    strcpy(names[0], "TEST");
    return 1;
}

BOOL plat_start_daemon(void)
{
    pid_t p = fork();
    if (p < 0) return FALSE;
    if (p == 0) {
        setsid();
        if (!freopen("/dev/null", "r", stdin) || !freopen("/dev/null", "w", stdout)) _exit(20);
        execl("/proc/self/exe", "amibackup", "SCHEDULER", (char *)NULL);
        _exit(20);
    }
    return TRUE;
}

LONG plat_volumes(char name[][64], char dev[][32], LONG max)
{
    const char *e = getenv("AMIBACKUP_ROOTS");
    LONG n = 0;
    if (!e || !*e) e = "/";
    while (*e && n < max) {
        const char *end = strchr(e, ';');
        size_t l = end ? (size_t)(end - e) : strlen(e);
        if (l && l < 64) { memcpy(name[n], e, l); name[n][l] = 0; dev[n][0] = 0; n++; }
        e += l;
        if (*e == ';') e++;
    }
    return n;
}

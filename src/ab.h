/*
 * ab.h - the AmiBackup engine: jobs, selection, catalogs, archive volumes,
 * backup, restore, pruning and scheduling.  Portable: only plat.h touches
 * the operating system.  The storage format is described in docs/FORMAT.md.
 */
#ifndef AB_H
#define AB_H

#include "abtypes.h"
#include "plat.h"

/* ======================================================================
 * util.c
 * ==================================================================== */
ULONG ab_crc32(ULONG crc, const void *buf, ULONG len);   /* start with 0 */
UBYTE ab_upper(UBYTE c);                                 /* Latin-1 */
int   ab_stricmp(const char *a, const char *b);
int   ab_strnicmp(const char *a, const char *b, ULONG n);
void  ab_strlcpy(char *dst, const char *src, ULONG size);
void  ab_strlcat(char *dst, const char *src, ULONG size);
char *ab_strchr(const char *s, int c);
char *ab_strdup(const char *s);
const char *ab_skipws(const char *s);
void  ab_trim(char *s);

/* Join "DH0:" + "Devs" -> "DH0:Devs", "Work:A" + "b" -> "Work:A/b". */
void  ab_join(char *buf, ULONG size, const char *base, const char *name);
const char *ab_basename(const char *path);

/* Order of records (FORMAT.md 4.3). */
int   ab_pathcmp(const char *a, const char *b);
int   ab_reccmp(UWORD srca, const char *a, UWORD srcb, const char *b);

/* Dates. */
void  ab_date_ymd(const ABDate *d, LONG *y, LONG *m, LONG *day);
LONG  ab_days_from_ymd(LONG y, LONG m, LONG d);
LONG  ab_weekday(const ABDate *d);                 /* 0 = Sunday */
LONG  ab_datecmp(const ABDate *a, const ABDate *b);
void  ab_stamp(const ABDate *d, char *stamp);      /* "YYYYMMDD-HHMMSS" */
BOOL  ab_parse_stamp(const char *s, ABDate *d);
void  ab_datestr(const ABDate *d, char *buf, LONG size);   /* "2026-12-18 03:00:12" */
BOOL  ab_parse_date(const char *s, ABDate *d, BOOL end_of_day);
ULONG ab_ticks(void);                               /* a 50 Hz clock that wraps, for differences */
ULONG ab_secs(const ABDate *d);                    /* seconds since 1978 */
void  ab_from_secs(ULONG secs, ABDate *d);
void  ab_sizestr(ABQ bytes, char *buf, LONG size); /* "12.3 MB" */

/* ======================================================================
 * report.c - messages and progress, to the Shell, the window and the log
 * ==================================================================== */
#define RL_INFO  0
#define RL_WARN  1
#define RL_ERROR 2
#define RL_DEBUG 3

/* How far a run is.  The engine keeps it up to date with the rep_ calls
 * below; the windows get it a few times a second. */
#define PRG_COUNT   0           /* counting what a full backup will save */
#define PRG_BACKUP  1
#define PRG_RESTORE 2
#define PRG_VERIFY  3
typedef struct {
    LONG   phase;
    const char *what;           /* the present file (only valid in the callback) */
    LONG   permille;            /* for the bar, -1 = not known        */
    ULONG  files, skipped;      /* files written / restored / checked, and left alone */
    ABQ    bytes, skipbytes;
    ULONG  speed;               /* bytes per second lately, 0 = not known */
    /* private to report.c */
    ULONG  tobj, objs;          /* objects: in all, dealt with        */
    ABQ    tbytes, base;        /* bytes of these                     */
    ULONG  cur, cursize;        /* place in the present file          */
    BOOL   byobj;               /* only the number of objects is known */
    ULONG  t0, tshow, twin;     /* ticks: start, last call, speed measured since */
    ABQ    bwin;
} Progress;

typedef struct Report Report;
struct Report {
    void (*msg)(Report *r, LONG level, const char *text);
    void (*progress)(Report *r, const Progress *p);
    BOOL (*aborted)(Report *r);
    void  *ud;
    PFile *log;                 /* job log, also gets every message */
    ULONG  warnings, errors;
    BOOL   quiet;               /* no RL_INFO on the console        */
    BOOL   verbose;             /* also RL_DEBUG                    */
    BOOL   bar;                 /* also show it in the Workbench title bar */
    BOOL   divided;             /* the divider for this run is written */
    BOOL   stopped;             /* rep_aborted() said yes (job_run resets it) */
    Progress prog;
};
void rep_msg(Report *r, LONG level, const char *fmt, ...);
void rep_divider(Report *r);   /* the line between two runs in the log */
/* Progress, in this order: rep_begin; rep_count for everything that will be
 * dealt with, or rep_total when only the number of objects is known; rep_run.
 * Then for every object rep_end, for a file with contents rep_file and
 * rep_data (per chunk) before it.  rep_finish: complete, logs time and speed. */
void rep_begin(Report *r);
void rep_count(Report *r, const char *what, BOOL file, ULONG size);
void rep_total(Report *r, ULONG objects);
void rep_run(Report *r, LONG phase);
void rep_file(Report *r, const char *what, ULONG size);
void rep_data(Report *r, ULONG n);
#define RP_DONE  0              /* a file written, restored, checked   */
#define RP_SKIP  1              /* a file left alone                   */
#define RP_OTHER 2              /* a directory, a link, a failed file  */
void rep_end(Report *r, LONG how, ULONG size);
void rep_filtered(Report *r, ULONG size);   /* skipped, and not in the total */
void rep_finish(Report *r);
void rep_paused(Report *r, ULONG ticks);    /* time that does not count */
BOOL rep_aborted(Report *r);
void rep_console(Report *r);   /* a Report that prints to the Shell */

/* ======================================================================
 * pattern.c - AmigaDOS wildcards (subset), case-insensitive
 * ==================================================================== */
BOOL pat_match(const char *pattern, const char *name);
BOOL pat_is_wild(const char *s);
/* A comma separated skip list (".lha, .jpg, #?.bak"): does it take name? */
BOOL skip_match(const char *list, const char *name);

/* ======================================================================
 * job.c
 * ==================================================================== */
typedef struct {
    char  *path;
    BOOL   include;
} Rule;

typedef struct {
    char   name[32];
    char   dest[256];
    char   dir[AB_NAMELEN];       /* Directory: at dest, "" = as name   */
    UWORD  nsrc;
    char   src[AB_MAXSRC][256];
    Rule  *rules;  UWORD nrules, maxrules;
    char   skip[256];             /* SkipFiles: ".lha, .jpg, #?.bak"    */
    ULONG  maxkb;                 /* MaxFileSize                        */
    char   xpk[6];                /* Compression, "" = none             */
    ULONG  splitmb;               /* SplitSize                          */
    BOOL   check;                 /* CheckContents                      */
    UWORD  fullevery;             /* FullEvery (days)                   */
    WORD   fullday;               /* FullDay, -1 = not set, 0 = Sunday  */
    UWORD  keepfull;              /* KeepFull                           */
    BOOL   sched;                 /* Schedule                           */
    UBYTE  days;                  /* Days: bit 0 = Sunday               */
    UWORD  time;                  /* Time: minutes after midnight       */
    BOOL   catchup;               /* CatchUp                            */
    char   before[256];           /* ScriptBefore: command line         */
    char   after[256];            /* ScriptAfter                        */
    BOOL   titlebar;              /* TitleBar: a note in the Workbench title bar while it runs */
    BOOL   afteralways;           /* ScriptAfterAlways: also after a stopped or failed job */
} Job;

void  job_init(Job *j);                       /* defaults */
void  job_free(Job *j);                       /* the rule strings */
BOOL  job_copy(Job *dst, const Job *src);
BOOL  job_load(Job *j, const char *path);
BOOL  job_save(const Job *j, const char *path);
BOOL  job_load_named(Job *j, const char *name);   /* from plat_jobdir() */
BOOL  job_save_named(const Job *j);
BOOL  job_delete_named(const char *name);
void  job_path(const char *name, char *buf, ULONG size);
void  job_dir(const Job *j, char *buf, ULONG size);     /* <dest>/<name>, or <dest>/<dir> */
BOOL  job_add_rule(Job *j, const char *path, BOOL include);
BOOL  job_remove_rule(Job *j, const char *path);
LONG  job_find_rule(const Job *j, const char *path);
BOOL  job_valid_name(const char *name);
/* The job names in plat_jobdir(), sorted.  Returns the count. */
LONG  job_list(char names[][32], LONG max);
/* Make a job of this installation from the backups in a job directory
 * (made elsewhere): the settings saved with them, or what the newest
 * catalog tells.  The schedule is off; a name in use gets a number.
 * name (32 bytes): the job, new or (IMP_EXISTS) already using them. */
#define IMP_OK      0
#define IMP_EXISTS  1
#define IMP_NONE    2      /* no backups there                    */
#define IMP_ROOT    3      /* they are in the root of the disk    */
#define IMP_SAVE    4      /* the job settings cannot be written  */
LONG  job_import(const char *jobdir, char *name);

/* ======================================================================
 * select.c - what a job backs up
 * ==================================================================== */
typedef struct {
    const Job *job;
    BOOL  def_include;            /* what no rule covers                */
    char  skipdir[AB_PATHLEN];    /* the job directory itself           */
} Select;

#define SEL_EXCLUDE    0
#define SEL_INCLUDE    1
void  sel_init(Select *s, const Job *j, BOOL def_include);
/* Decision for a full path from the path rules alone; *below gets TRUE
 * when an Include rule lies inside it (so an excluded directory still
 * has to be entered). */
LONG  sel_path(const Select *s, const char *full, BOOL *below);
/* Skip list and size filters for one object; an Include rule on exactly
 * this path overrides them. */
BOOL  sel_filtered(const Select *s, const char *full, const PInfo *pi);
/* Which filter would skip it, ignoring rules: SKIP_NONE, SKIP_PATTERN
 * (the skip list) or SKIP_SIZE. */
#define SKIP_NONE    0
#define SKIP_PATTERN 1
#define SKIP_SIZE    2
LONG  sel_filter_reason(const Select *s, const char *full, const PInfo *pi);
/* Does a rule or source path cover this path (itself or below)? */
BOOL  sel_covers(const char *rule, const char *path);

/* ======================================================================
 * bio.c - buffered big-endian file I/O with a running CRC
 * ==================================================================== */
typedef struct {
    PFile *f;
    UBYTE *buf;
    ULONG  size, pos, len;
    ULONG  offset;                /* file position of buf[0]            */
    ULONG  crc;
    BOOL   err, eof;
    BOOL   wr;                    /* opened for writing                 */
    BOOL   nocrc;                 /* do not keep the running CRC        */
} BFile;

BOOL  bf_open(BFile *b, const char *path, int mode, ULONG bufsize);
BOOL  bf_close(BFile *b);                      /* FALSE if anything failed */
ULONG bf_tell(const BFile *b);
BOOL  bf_flush(BFile *b);
void  bf_put(BFile *b, const void *p, ULONG n);
void  bf_u8(BFile *b, ULONG v);
void  bf_u16(BFile *b, ULONG v);
void  bf_u32(BFile *b, ULONG v);
void  bf_str(BFile *b, const char *s);
void  bf_date(BFile *b, const ABDate *d);
BOOL  bf_get(BFile *b, void *p, ULONG n);
ULONG bf_g8(BFile *b);
ULONG bf_g16(BFile *b);
ULONG bf_g32(BFile *b);
BOOL  bf_gstr(BFile *b, char *s, ULONG size);  /* truncates, never overflows */
void  bf_gdate(BFile *b, ABDate *d);
BOOL  bf_seek(BFile *b, ULONG pos);            /* read mode only */

/* ======================================================================
 * catalog.c
 * ==================================================================== */
typedef struct {
    char  stamp[AB_STAMPLEN];
    UBYTE type;                   /* 'F' or 'I' */
} BakRef;

typedef struct {
    char   spec[256];
    char   volname[AB_NAMELEN];
    ULONG  dostype, blocksize;
} SrcRef;

typedef struct {
    char   stamp[AB_STAMPLEN];
    char   setstamp[AB_STAMPLEN];
    UBYTE  type;
    ABDate start;
    char   job[32];
    char   xpk[6];
    UWORD  nbak;
    BakRef bak[AB_MAXBAK];
    UWORD  nsrc;
    SrcRef src[AB_MAXSRC];
} CatHdr;

typedef struct {
    UBYTE  type, flags;
    UWORD  src;
    char   path[AB_PATHLEN];
    ULONG  size, prot;
    ABDate date;
    ULONG  crc;
    UWORD  uid, gid;
    char   comment[AB_COMMENTLEN];
    char   link[AB_PATHLEN];
    UWORD  bref, vol;
    ULONG  off;
} CatRec;

#define RECF_INCOMPLETE 1
#define BREF_NONE       0xFFFF

typedef struct {
    BFile  bf;
    ULONG  count;
    BOOL   writing;
    BOOL   done;                  /* reader: trailer reached and good   */
} Catalog;

BOOL  cat_create(Catalog *c, const char *path, const CatHdr *h);
BOOL  cat_put(Catalog *c, const CatRec *r);
BOOL  cat_finish(Catalog *c);                   /* trailer + close   */
void  cat_abort(Catalog *c);
BOOL  cat_open(Catalog *c, const char *path, CatHdr *h);
/* 1 = a record, 0 = clean end (trailer checked), -1 = damaged */
LONG  cat_next(Catalog *c, CatRec *r);
void  cat_close(Catalog *c);
/* Only the header and the record count from the trailer (cheap). */
BOOL  cat_peek(const char *path, CatHdr *h, ULONG *count);

/* ======================================================================
 * archive.c - archive volumes
 * ==================================================================== */
typedef struct {
    char   jobdir[AB_PATHLEN];
    char   base[AB_STAMPLEN + 2];     /* "<stamp>-F"                  */
    char   setstamp[AB_STAMPLEN];
    UBYTE  type;
    char   xpk[6];
    ULONG  split;
    BFile  bf;
    BOOL   open;
    UWORD  vol;
    UBYTE *in, *out;
    ULONG  outsize;
    ABQ    stored;                    /* bytes in the volumes          */
    ABQ    raw;                       /* bytes read from sources       */
    BOOL   xpk_failed;                /* reported once                  */
} VolWriter;

/* results of vw_add */
#define VW_OK        0
#define VW_PARTIAL   1      /* a read error ended the file early      */
#define VW_NOSOURCE  2      /* the file could not be opened           */
#define VW_FAIL     -1      /* writing the archive failed: stop       */

BOOL  vw_init(VolWriter *w, const char *jobdir, const char *stamp, UBYTE type,
              const char *setstamp, const char *xpk, ULONG splitmb);
LONG  vw_add(VolWriter *w, UWORD src, const char *relpath, const char *fullpath,
             const PInfo *pi, CatRec *r, Report *rep);
BOOL  vw_finish(VolWriter *w);
void  vw_free(VolWriter *w);

typedef struct {
    char   jobdir[AB_PATHLEN];
    BFile  bf;
    BOOL   open;
    char   cur[AB_STAMPLEN + 2];
    UWORD  curvol;
    UBYTE *in, *out;
} VolReader;

BOOL  vr_init(VolReader *v, const char *jobdir);
void  vr_free(VolReader *v);
/* Stream the data of one record into a file (or only check it when
 * dest is NULL).  Returns 0, or an error text id below. */
#define VR_OK        0
#define VR_NOVOL     1      /* volume missing                          */
#define VR_BADENTRY  2      /* entry header wrong                      */
#define VR_DATA      3      /* corrupt data / unpack failed            */
#define VR_CRC       4      /* CRC mismatch                            */
#define VR_WRITE     5      /* writing the restored file failed        */
#define VR_NOXPK     6      /* data is packed, no xpkmaster.library    */
#define VR_STOPPED   7      /* Stop / Ctrl-C during the file           */
/* Is the volume there? */
BOOL  vr_havevol(const VolReader *v, const CatHdr *h, UWORD bref, UWORD vol);
LONG  vr_extract(VolReader *v, const CatHdr *h, const CatRec *r, PFile *dest, Report *rep);
const char *vr_errtext(LONG code);

/* ======================================================================
 * repo.c - the backups of a job at its destination
 * ==================================================================== */
typedef struct {
    char   stamp[AB_STAMPLEN];
    char   setstamp[AB_STAMPLEN];
    UBYTE  type;
    ABDate start;
    ULONG  files;
    ULONG  kb;                   /* size of its volumes                */
    UWORD  vols;
    char   xpk[6];               /* packed with, empty = not packed    */
} BakInfo;

typedef struct {
    BakInfo *b;
    LONG     n, max;
} BakList;

/* Every complete backup in the job directory, oldest first. */
BOOL  repo_list(const char *jobdir, BakList *l, BOOL sizes);
void  repo_free(BakList *l);
void  repo_catpath(const char *jobdir, const BakInfo *b, char *buf, ULONG size);
/* Look for job directories (they hold *.cat files) in `dir` and up to
 * `depth` levels below it, for a machine without the job settings.  Fills
 * path[], sorted; returns the count (at most max).  Links are not followed. */
#define FOUND_PATHLEN 256
LONG  repo_search(const char *dir, LONG depth, char (*path)[FOUND_PATHLEN], LONG max);
/* Delete what interrupted backups left.  Returns the number of files. */
LONG  repo_cleanup(const char *jobdir, Report *rep);
/* Keep the newest `keep` sets.  Returns the number of sets deleted. */
LONG  repo_prune(const char *jobdir, LONG keep, Report *rep);

/* The job log, <jobdir>/AmiBackup.log.  joblog_trim keeps the newest
 * JOBLOG_KEEP bytes once it passes JOBLOG_MAX.  joblog_begin opens it for
 * a run and writes "=== what, date ==="; it does nothing (FALSE) when a
 * log is already open, e.g. the prune inside a backup. */
#define JOBLOG_MAX  (256L * 1024)
#define JOBLOG_KEEP (128L * 1024)
void  joblog_trim(const char *path);
BOOL  joblog_begin(const char *jobdir, Report *rep, const char *what);
void  joblog_end(Report *rep, BOOL opened);
/* Delete one set (the full backup with this stamp and its incrementals). */
BOOL  repo_delete_set(const char *jobdir, const char *setstamp, Report *rep);
/* Choosing backups to delete: mark[] has a byte for each backup of l.
 * Marking one also marks those built on it (the later ones of its set);
 * unmarking one also unmarks those it needs (the earlier ones).
 * repo_mark_old marks the sets repo_prune would delete. */
void  repo_mark(const BakList *l, UBYTE *mark, LONG i, BOOL on);
void  repo_mark_old(const BakList *l, UBYTE *mark, LONG keep);
/* Delete the marked ones.  Returns how many, -1 if a backup is running. */
LONG  repo_delete_marked(const char *jobdir, const BakList *l, UBYTE *mark, Report *rep);
/* Is the clock plausible?  CLK_UNSET: before CLK_MINYEAR, when this program
 * did not exist (no clock, dead battery: 1978).  CLK_BEHIND: more than two
 * hours before the newest backup (summer time is not worth a warning). */
#define CLK_OK      0
#define CLK_UNSET   1
#define CLK_BEHIND  2
#define CLK_MINYEAR 2026
LONG  repo_clock(const BakList *l, const ABDate *now);
/* The newest backup made at or before `when` (NULL = newest at all). */
LONG  repo_find(const BakList *l, const ABDate *when);
LONG  repo_find_stamp(const BakList *l, const char *stamp);

/* ======================================================================
 * backup.c
 * ==================================================================== */
#define BK_FULL  1
#define BK_INCR  2
#define BK_AUTO  3          /* what the schedule rules say */

typedef struct {
    ULONG files, dirs, links;       /* in the snapshot              */
    ULONG written, unchanged;       /* files                        */
    ULONG skipped, failed;
    ULONG gonefiles, gonedirs;      /* incremental: deleted since the last backup */
    ULONG dropped;                  /* still there, but no longer selected */
    ABQ   raw;                      /* bytes read                   */
    ABQ   stored;                   /* bytes in the archive         */
    ABQ   saved;                    /* by compression, 0 = nothing  */
    ULONG savedpct;
    char  stamp[AB_STAMPLEN];
    UBYTE type;
} BackupStats;

/* One directory's entries: dlist_fn is a plat_scandir() callback (ud = a
 * cleared DList), dlist_sort puts them in catalog order. */
typedef struct PBlock { struct PBlock *next; ULONG used; } PBlock;
#define PBLOCK_SIZE 8192

typedef struct {
    char  *name, *comment;
    ULONG  size, prot;
    ABDate date;
    UWORD  uid, gid;
    UBYTE  type;
} DEnt;

typedef struct {
    DEnt   *e;
    LONG    n, max;
    PBlock *pool;
    BOOL    nomem;
} DList;

BOOL  dlist_fn(void *ud, const PInfo *pi);
void  dlist_free(DList *d);
void  dlist_sort(DList *d);

/* A backup with the job's scripts around it: ScriptBefore (a return code
 * of 10 or more cancels the backup), backup_run(), then ScriptAfter if the
 * backup completed, or always with ScriptAfterAlways.  Every caller (window,
 * Shell, scheduler) uses this one. */
LONG  job_run(const Job *j, LONG mode, Report *rep, BackupStats *st);
/* Returns RETURN_OK / RETURN_WARN / RETURN_ERROR / RETURN_FAIL. */
LONG  backup_run(const Job *j, LONG mode, Report *rep, BackupStats *st);
/* Would BK_AUTO make a full backup now? */
BOOL  backup_full_due(const Job *j, const BakList *l, const ABDate *now);

/* ======================================================================
 * restore.c - restore, list contents, verify
 * ==================================================================== */
#define OW_NEVER  0
#define OW_OLDER  1
#define OW_ALWAYS 2
#define OW_EXACT  3              /* and delete what the backup does not have */

/* OW_EXACT makes the target the same as the backup.  Before anything is
 * changed the whole catalog is read and every archive volume looked for.
 * Objects that are not in the backup are deleted, except those the job
 * leaves out (its Exclude rules, skip list and size limit), those not
 * selected for this restore, the backups themselves and the job settings.
 * A file with the right contents is left alone; another one is replaced
 * only when its new version is completely written.  With check_only it
 * lists what it would delete. */
typedef struct {
    ULONG delfiles, deldirs;     /* deleted, or with check_only: to be deleted */
    BOOL  system;                /* the target is (on) the volume of SYS:      */
} RestoreStats;

typedef struct {
    const char *jobdir;
    const char *stamp;           /* which backup                       */
    const Job  *sel;             /* rules for what to restore (paths are
                                    "<source><relpath>"), NULL = all   */
    BOOL        sel_default;     /* what no rule covers                */
    const char *to;              /* NULL = original places             */
    LONG        overwrite;
    BOOL        check_only;      /* pre-flight only                    */
    RestoreStats *st;            /* filled in, may be NULL             */
} RestoreOpts;

LONG  restore_run(const RestoreOpts *o, Report *rep);
/* List the records (CONTENTS).  pattern may be NULL. */
LONG  restore_list(const char *jobdir, const char *stamp, const char *pattern, Report *rep);
/* Read and check all data a backup's snapshot needs. */
LONG  restore_verify(const char *jobdir, const char *stamp, Report *rep);
/* Full path of a record's original place. */
void  restore_srcpath(const CatHdr *h, const CatRec *r, char *buf, ULONG size);

/* ======================================================================
 * sched.c
 * ==================================================================== */
/* The latest scheduled moment at or before now; FALSE if none in the
 * last 8 days. */
BOOL  sched_last_moment(const Job *j, const ABDate *now, ABDate *moment);
BOOL  sched_next_moment(const Job *j, const ABDate *now, ABDate *moment);
/* Should the scheduler start the job now? */
BOOL  sched_due(const Job *j, const ABDate *now, const ABDate *lastrun);
/* The scheduler: runs until Ctrl-C, AmiBackup STOP or Exchange's Kill.
 * popkey: the hotkey that shows its window (NULL = none), popup: show it
 * at once. */
LONG  sched_daemon(Report *rep, const char *popkey, BOOL popup);
#define SCHED_POPKEY "ctrl alt b"

/* ======================================================================
 * schedui.c - the scheduler as a commodity, with a status window
 * (Exchange: Show/Hide, Enable/Disable, Kill).  On the host a stand-in
 * reads commands from the file $AMIBACKUP_SCHED_CTL, for the tests.
 * ==================================================================== */
#define SUI_NONE   0
#define SUI_QUIT   1        /* Kill, Ctrl-C, AmiBackup STOP */
#define SUI_CANCEL 2        /* stop the running job          */
#define SUI_WAKE   3        /* resumed or enabled: look at the jobs again */
typedef struct SchedUI SchedUI;
SchedUI *sui_open(const char *popkey, BOOL popup);     /* NULL: none (then the rest do nothing) */
void  sui_close(SchedUI *u);
/* Serve the commodity and the window; with ticks, wait at most that long
 * (50 = 1 s) for something to happen.  Returns a SUI_ code. */
LONG  sui_poll(SchedUI *u, ULONG ticks);
BOOL  sui_paused(SchedUI *u);                          /* Pause pressed     */
BOOL  sui_disabled(SchedUI *u);                        /* Exchange: Disable */
void  sui_job(SchedUI *u, const char *job, LONG mode); /* job NULL: none running */
void  sui_progress(SchedUI *u, const Progress *p);
void  sui_next(SchedUI *u, const char *job, const ABDate *when);   /* job NULL: nothing scheduled */

#endif

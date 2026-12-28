/*
 * cli.c - the Shell interface.
 *
 *   AmiBackup <job> FULL | INCREMENTAL | AUTO        make a backup
 *   AmiBackup <job> LIST                             the backups
 *   AmiBackup <job> CONTENTS [BACKUP=|DATE=] [<path or pattern>]
 *   AmiBackup <job> RESTORE  [BACKUP=|DATE=] [<path>...] TO=<dir>|ORIGINAL [OVERWRITE=NEVER|OLDER|ALWAYS] [CHECK]
 *   AmiBackup <job> RESTORE  ... EXACT [FORCE]        also delete what is not in the backup
 *   AmiBackup <job> VERIFY   [BACKUP=|DATE=]
 *   AmiBackup <job> PRUNE    [BACKUP=<stamp>]         old sets, or this backup and those built on it
 *   AmiBackup JOBS                                   the jobs on this machine
 *   AmiBackup SCHEDULER                              run the scheduler (Ctrl-C stops it)
 *   AmiBackup STOP                                   stop a running scheduler
 *
 * FROM=<job directory> instead of a job name works without the job
 * settings: for restoring onto a machine whose settings are lost.
 */
#ifdef AMIBACKUP_HOST
#include "amiga_compat.h"
#include <dos/rdargs.h>
#else
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/dos.h>
#endif

#include "ab.h"
#include "cli.h"
#include "version.h"

#define TEMPLATE "JOB,FULL/S,INCREMENTAL=INCR/S,AUTO/S,LIST/S,CONTENTS/S,RESTORE/S,VERIFY/S,PRUNE/S," \
                 "BACKUP/K,DATE/K,TO/K,ORIGINAL/S,OVERWRITE/K,CHECK/S,FROM/K,JOBS/S,SCHEDULER/S,STOP/S," \
                 "QUIET/S,VERBOSE/S,CX_POPKEY/K,CX_POPUP/S,IMPORT/S,EXACT/S,FORCE/S,FILES/M"
enum { A_JOB, A_FULL, A_INCR, A_AUTO, A_LIST, A_CONTENTS, A_RESTORE, A_VERIFY, A_PRUNE,
       A_BACKUP, A_DATE, A_TO, A_ORIGINAL, A_OVERWRITE, A_CHECK, A_FROM, A_JOBS, A_SCHEDULER, A_STOP,
       A_QUIET, A_VERBOSE, A_POPKEY, A_POPUP, A_IMPORT, A_EXACT, A_FORCE, A_FILES, A_COUNT };

static void outf(const char *fmt, ...)
{
    char buf[AB_PATHLEN + 200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    plat_puts(buf);
}

static void usage(void)
{
    outf("%s - %s\n", AMIBACKUP_VERTITLE, "full and incremental backups");
    outf("Usage: AmiBackup <job> FULL | INCREMENTAL | AUTO\n"
         "       AmiBackup <job> LIST\n"
         "       AmiBackup <job> CONTENTS [BACKUP=<stamp>|DATE=<date>] [<path or pattern>]\n"
         "       AmiBackup <job> RESTORE [BACKUP=<stamp>|DATE=<date>] [<path>...]\n"
         "                 TO=<dir> | ORIGINAL  [OVERWRITE=NEVER|OLDER|ALWAYS] [CHECK]\n"
         "                 EXACT: an exact copy, DELETES what is not in the backup.\n"
         "                 Only lists it unless FORCE is given too\n"
         "       AmiBackup <job> VERIFY [BACKUP=<stamp>|DATE=<date>]\n"
         "       AmiBackup <job> PRUNE [BACKUP=<stamp>]   (that backup and those built on it)\n"
         "       AmiBackup JOBS | STOP\n"
         "       AmiBackup SCHEDULER [CX_POPKEY=<hotkey>] [CX_POPUP]   (a commodity: see Exchange)\n"
         "Instead of <job>: FROM=<destination>/<job name> (works without the job settings).\n"
         "       AmiBackup FROM=<destination>/<job name> IMPORT   (make it a job here)\n"
         "Dates: 2026-12-18 or \"2026-12-18 14:30\".  Without arguments AmiBackup opens its window.\n");
}

/* The backup a BACKUP= or DATE= argument names, newest without. */
static BOOL pick(const char *jobdir, const char *bk, const char *date, char *stamp, Report *rep)
{
    BakList l;
    LONG i;
    if (!repo_list(jobdir, &l, FALSE)) { rep_msg(rep, RL_ERROR, "Cannot read %s", jobdir); return FALSE; }
    if (bk) i = repo_find_stamp(&l, bk);
    else if (date) {
        ABDate d;
        if (!ab_parse_date(date, &d, TRUE)) { rep_msg(rep, RL_ERROR, "Bad date \"%s\" (use 2026-12-18 or \"2026-12-18 14:30\")", date); repo_free(&l); return FALSE; }
        i = repo_find(&l, &d);
    } else i = l.n - 1;
    if (i < 0) {
        rep_msg(rep, RL_ERROR, "No matching backup in %s", jobdir);
        repo_free(&l);
        return FALSE;
    }
    ab_strlcpy(stamp, l.b[i].stamp, AB_STAMPLEN);
    repo_free(&l);
    return TRUE;
}

static LONG list_backups(const char *jobdir, Report *rep)
{
    BakList l;
    LONG i;
    if (!repo_list(jobdir, &l, TRUE)) { rep_msg(rep, RL_ERROR, "Cannot read %s", jobdir); return RETURN_ERROR; }
    if (!l.n) { outf("No backups in %s\n", jobdir); repo_free(&l); return RETURN_OK; }
    outf("Backup           Type          Files       Size  Volumes  Packed  Set\n");
    for (i = 0; i < l.n; i++) {
        char s[32];
        ab_sizestr((ABQ)l.b[i].kb * 1024, s, sizeof(s));
        outf("%s  %-11s %8lu %10s  %7ld  %-6s  %s\n", l.b[i].stamp, l.b[i].type == 'F' ? "Full" : "Incremental",
             l.b[i].files, s, (LONG)l.b[i].vols, l.b[i].xpk[0] ? l.b[i].xpk : "no", l.b[i].setstamp);
    }
    repo_free(&l);
    return RETURN_OK;
}

static LONG list_jobs(void)
{
    char (*names)[32] = mem_alloc(32 * 64);
    Job *j = (Job *)mem_alloc(sizeof(Job));
    LONG n, i;
    ABDate now;
    if (!names || !j) return RETURN_FAIL;
    n = job_list(names, 64);
    if (!n) outf("No jobs in %s\n", plat_jobdir());
    plat_now(&now);
    for (i = 0; i < n; i++) {
        ABDate m;
        char when[40];
        if (!job_load_named(j, names[i])) { outf("%-20s (cannot be read)\n", names[i]); continue; }
        if (sched_next_moment(j, &now, &m)) ab_datestr(&m, when, sizeof(when));
        else ab_strlcpy(when, "manual only", sizeof(when));
        outf("%-20s -> %-30s next: %s\n", j->name, j->dest, when);
        job_free(j);
    }
    outf("Scheduler: %s\n", plat_daemon_running() ? "running" : "not running");
    mem_free(names); mem_free(j);
    return RETURN_OK;
}

LONG cli_run(void)
{
    SIPTR args[A_COUNT];
    struct RDArgs *rda;
    Report rep;
    Job *job = NULL;
    char *jobdir = NULL;
    char stamp[AB_STAMPLEN];
    LONG rc = RETURN_OK;
    const char *const *files;

    memset(args, 0, sizeof(args));
    rda = ReadArgs((CONST_STRPTR)TEMPLATE, args, NULL);
    if (!rda) { usage(); return RETURN_ERROR; }
    files = (const char *const *)args[A_FILES];

    {
        LONG k, any = 0;
        for (k = 0; k < A_COUNT; k++) if (args[k]) any = 1;
        if (!any) { FreeArgs(rda); return CLI_NO_ARGS; }
    }

    rep_console(&rep);
    rep.quiet = args[A_QUIET] != 0;
    rep.verbose = args[A_VERBOSE] != 0;

    if (args[A_JOBS]) { rc = list_jobs(); goto done; }
    if (args[A_STOP]) {
        if (plat_daemon_stop()) outf("The scheduler was asked to stop.\n");
        else { outf("No scheduler is running.\n"); rc = RETURN_WARN; }
        goto done;
    }
    if (args[A_SCHEDULER]) {
        plat_quiet(TRUE);
        rc = sched_daemon(&rep, args[A_POPKEY] ? (const char *)args[A_POPKEY] : SCHED_POPKEY, args[A_POPUP] != 0);
        plat_quiet(FALSE);
        goto done;
    }

    job = (Job *)mem_alloc(sizeof(Job));
    jobdir = (char *)mem_alloc(AB_PATHLEN);
    if (!job || !jobdir) { rc = RETURN_FAIL; goto done; }
    job_init(job);
    if (args[A_FROM]) {
        char p[AB_PATHLEN];
        ab_strlcpy(jobdir, (const char *)args[A_FROM], AB_PATHLEN);
        ab_join(p, sizeof(p), jobdir, "Job");
        if (!job_load(job, p)) { job_init(job); ab_strlcpy(job->name, ab_basename(jobdir), sizeof(job->name)); }
    } else if (args[A_JOB]) {
        if (!job_load_named(job, (const char *)args[A_JOB])) {
            char p[AB_PATHLEN];
            job_path((const char *)args[A_JOB], p, sizeof(p));
            outf("Cannot read the job %s (%s)\n", (const char *)args[A_JOB], p);
            rc = RETURN_ERROR;
            goto done;
        }
        job_dir(job, jobdir, AB_PATHLEN);
    } else {
        usage();
        rc = RETURN_ERROR;
        goto done;
    }

    if (args[A_IMPORT]) {
        char name[32], full[AB_PATHLEN];
        if (!args[A_FROM]) { outf("Say which backups: FROM=<destination>/<job name> IMPORT\n"); rc = RETURN_ERROR; goto done; }
        if (plat_fullpath(jobdir, full, sizeof(full))) ab_strlcpy(jobdir, full, AB_PATHLEN);
        rc = RETURN_ERROR;
        switch (job_import(jobdir, name)) {
        case IMP_OK:     outf("Imported as the job %s. Its schedule is off.\n", name); rc = RETURN_OK; break;
        case IMP_EXISTS: outf("The job %s already uses these backups.\n", name); rc = RETURN_WARN; break;
        case IMP_NONE:   outf("No backups in %s\n", jobdir); break;
        case IMP_ROOT:   outf("These backups are in the root of a disk: move them into a directory to import them.\n"); break;
        default:         outf("The job settings cannot be written.\n"); break;
        }
        goto done;
    }

    if (args[A_FULL] || args[A_INCR] || args[A_AUTO]) {
        if (args[A_FROM]) { outf("Backups need the job settings: give the job name, not FROM=.\n"); rc = RETURN_ERROR; goto done; }
        rc = job_run(job, args[A_FULL] ? BK_FULL : args[A_INCR] ? BK_INCR : BK_AUTO, &rep, NULL);
    } else if (args[A_LIST]) {
        rc = list_backups(jobdir, &rep);
    } else if (args[A_CONTENTS]) {
        if (!pick(jobdir, (const char *)args[A_BACKUP], (const char *)args[A_DATE], stamp, &rep)) rc = RETURN_ERROR;
        else rc = restore_list(jobdir, stamp, files && files[0] ? files[0] : NULL, &rep);
    } else if (args[A_VERIFY]) {
        if (!pick(jobdir, (const char *)args[A_BACKUP], (const char *)args[A_DATE], stamp, &rep)) rc = RETURN_ERROR;
        else rc = restore_verify(jobdir, stamp, &rep);
    } else if (args[A_PRUNE] && args[A_DATE]) {
        outf("PRUNE takes BACKUP=<stamp>, not DATE=.\n");
        rc = RETURN_ERROR;
    } else if (args[A_PRUNE] && args[A_BACKUP]) {
        const char *bk = (const char *)args[A_BACKUP];
        BakList l;
        UBYTE *mark;
        LONG i, n = -1;
        if (!repo_list(jobdir, &l, FALSE)) { rep_msg(&rep, RL_ERROR, "Cannot read %s", jobdir); rc = RETURN_ERROR; goto done; }
        i = repo_find_stamp(&l, bk);
        mark = (UBYTE *)mem_alloc((ULONG)l.n + 1);
        if (i < 0 || strcmp(l.b[i].stamp, bk)) outf("There is no backup %s: give the whole name that LIST shows.\n", bk);
        else if (mark) { repo_mark(&l, mark, i, TRUE); n = repo_delete_marked(jobdir, &l, mark, &rep); }
        if (n <= 0 || rep.errors) rc = RETURN_ERROR;
        if (mark) mem_free(mark);
        repo_free(&l);
    } else if (args[A_PRUNE]) {
        if (!job->keepfull) outf("KeepFull is 0 for this job: everything is kept.\n");
        else outf("%ld set(s) deleted.\n", repo_prune(jobdir, job->keepfull, &rep));
    } else if (args[A_RESTORE]) {
        RestoreOpts o;
        RestoreStats rst;
        Job sel;
        const char *ow = (const char *)args[A_OVERWRITE];
        memset(&o, 0, sizeof(o));
        if (!args[A_TO] && !args[A_ORIGINAL] && !args[A_CHECK]) {
            outf("Say where to: TO=<directory>, or ORIGINAL for the places the files came from.\n");
            rc = RETURN_ERROR;
            goto done;
        }
        if (!pick(jobdir, (const char *)args[A_BACKUP], (const char *)args[A_DATE], stamp, &rep)) { rc = RETURN_ERROR; goto done; }
        o.jobdir = jobdir;
        o.stamp = stamp;
        o.to = (const char *)args[A_TO];
        o.check_only = args[A_CHECK] != 0;
        o.overwrite = OW_NEVER;
        if (ow) {
            if (!ab_stricmp(ow, "OLDER")) o.overwrite = OW_OLDER;
            else if (!ab_stricmp(ow, "ALWAYS")) o.overwrite = OW_ALWAYS;
            else if (ab_stricmp(ow, "NEVER")) { outf("OVERWRITE= takes NEVER, OLDER or ALWAYS.\n"); rc = RETURN_ERROR; goto done; }
        }
        if (args[A_EXACT]) {
            if (ow) { outf("EXACT replaces what differs: do not give OVERWRITE= with it.\n"); rc = RETURN_ERROR; goto done; }
            o.overwrite = OW_EXACT;
            if (!args[A_FORCE]) o.check_only = TRUE;
        }
        o.st = &rst;
        job_init(&sel);
        if (files && files[0]) {
            LONG k;
            for (k = 0; files[k]; k++) {
                char p[AB_PATHLEN];
                if (!ab_strchr(files[k], ':') && files[k][0] != '/' && job->nsrc == 1) ab_join(p, sizeof(p), job->src[0], files[k]);
                else ab_strlcpy(p, files[k], sizeof(p));
                job_add_rule(&sel, p, TRUE);
            }
            o.sel = &sel;
            o.sel_default = FALSE;
        }
        rc = restore_run(&o, &rep);
        job_free(&sel);
        if (args[A_EXACT] && o.check_only && rc < RETURN_ERROR) {
            outf("\nNothing was changed. WARNING: with FORCE, %lu files and %lu directories that are\n"
                 "not in the backup are DELETED, and files that differ are replaced.\n", rst.delfiles, rst.deldirs);
            if (rst.system) outf("This is the disk the system runs from: close ALL programs and open files first,\n"
                                 "and reset the machine afterwards.\n");
        } else if (args[A_EXACT] && rst.system && !o.check_only) {
            outf("The disk the system runs from was restored: reset the machine now.\n");
        }
    } else {
        usage();
        rc = RETURN_WARN;
    }

done:
    if (job) { job_free(job); mem_free(job); }
    if (jobdir) mem_free(jobdir);
    xpk_close();
    FreeArgs(rda);
    return rc;
}

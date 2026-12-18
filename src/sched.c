/*
 * sched.c - when jobs run, and the scheduler that runs them.
 *
 * A job is due when its latest scheduled moment (a day in Days at Time)
 * lies after its last backup.  With CatchUp a moment that passed while
 * the machine was off is still due at the next check; without it, only
 * within 10 minutes.  Whether a run is full or incremental is decided by
 * backup_full_due() (FullEvery / FullDay).
 */
#include "ab.h"

BOOL sched_last_moment(const Job *j, const ABDate *now, ABDate *m)
{
    LONG d;
    if (!j->sched || !(j->days & 0x7F)) return FALSE;
    for (d = 0; d <= 7; d++) {
        if ((LONG)now->days - d < 0) break;
        m->days = now->days - (ULONG)d;
        m->mins = j->time;
        m->ticks = 0;
        if ((j->days & (1 << ab_weekday(m))) && ab_datecmp(m, now) <= 0) return TRUE;
    }
    return FALSE;
}

BOOL sched_next_moment(const Job *j, const ABDate *now, ABDate *m)
{
    LONG d;
    if (!j->sched || !(j->days & 0x7F)) return FALSE;
    for (d = 0; d <= 7; d++) {
        m->days = now->days + (ULONG)d;
        m->mins = j->time;
        m->ticks = 0;
        if ((j->days & (1 << ab_weekday(m))) && ab_datecmp(m, now) > 0) return TRUE;
    }
    return FALSE;
}

BOOL sched_due(const Job *j, const ABDate *now, const ABDate *lastrun)
{
    ABDate m;
    if (!sched_last_moment(j, now, &m)) return FALSE;
    if (lastrun && ab_datecmp(&m, lastrun) <= 0) return FALSE;
    if (!j->catchup && ab_secs(now) - ab_secs(&m) > 10 * 60) return FALSE;
    return TRUE;
}

#define MAXJOBS 64

typedef struct { char name[32]; ABDate tried; } Attempt;

static void daemon_check(Report *rep, Attempt *att, LONG *natt)
{
    char (*names)[32] = mem_alloc(32 * MAXJOBS);
    Job *j = (Job *)mem_alloc(sizeof(Job));
    LONG n, i, a;
    if (!names || !j) goto out;
    n = job_list(names, MAXJOBS);
    for (i = 0; i < n; i++) {
        char jobdir[AB_PATHLEN];
        BakList l;
        ABDate now, last, *lastp = NULL;
        if (!job_load_named(j, names[i])) continue;
        if (!j->sched) { job_free(j); continue; }
        plat_now(&now);
        for (a = 0; a < *natt; a++) if (!ab_stricmp(att[a].name, j->name)) break;
        if (a < *natt) { last = att[a].tried; lastp = &last; }
        if (!sched_due(j, &now, lastp)) { job_free(j); continue; }   /* cheap test first */
        job_dir(j, jobdir, sizeof(jobdir));
        if (!plat_exists(j->dest)) { job_free(j); continue; }         /* not mounted now */
        if (repo_list(jobdir, &l, FALSE)) {
            if (l.n && (!lastp || ab_datecmp(&l.b[l.n - 1].start, lastp) > 0)) { last = l.b[l.n - 1].start; lastp = &last; }
            repo_free(&l);
        }
        if (sched_due(j, &now, lastp)) {
            if (a == *natt && *natt < MAXJOBS) { ab_strlcpy(att[a].name, j->name, 32); (*natt)++; }
            if (a < MAXJOBS) att[a].tried = now;
            backup_run(j, BK_AUTO, rep, NULL);
        }
        job_free(j);
        if (rep_aborted(rep)) break;
    }
out:
    if (names) mem_free(names);
    if (j) mem_free(j);
}

LONG sched_daemon(Report *rep)
{
    Attempt *att = (Attempt *)mem_alloc(sizeof(Attempt) * MAXJOBS);
    LONG natt = 0;
    if (!att) return RETURN_FAIL;
    if (!plat_daemon_begin()) {
        rep_msg(rep, RL_ERROR, "The AmiBackup scheduler is already running");
        mem_free(att);
        return RETURN_WARN;
    }
    rep_msg(rep, RL_INFO, "AmiBackup scheduler started (Ctrl-C stops it)");
    for (;;) {
        LONG s;
        daemon_check(rep, att, &natt);
        for (s = 0; s < 60; s++) {
            if (plat_break() || plat_daemon_quit()) goto done;
            plat_delay(50);
        }
    }
done:
    rep_msg(rep, RL_INFO, "AmiBackup scheduler stopped");
    plat_daemon_end();
    mem_free(att);
    return RETURN_OK;
}

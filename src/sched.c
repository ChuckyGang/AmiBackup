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

/* The scheduler's Report: messages go on to the caller's, progress to the
 * status window, and every check for Stop also serves the window, waiting
 * there while the job is paused. */
typedef struct {
    Report   r;
    Report  *out;
    SchedUI *u;
    BOOL     quit, cancel;
} SRep;

static void s_msg(Report *r, LONG level, const char *text)
{
    SRep *s = (SRep *)r->ud;
    if (s->out && s->out->msg) s->out->msg(s->out, level, text);
}

static void s_progress(Report *r, const Progress *p)
{
    sui_progress(((SRep *)r->ud)->u, p);
}

static void s_event(SRep *s, LONG e)
{
    if (e == SUI_QUIT) s->quit = TRUE;
    else if (e == SUI_CANCEL) s->cancel = TRUE;
}

static BOOL s_aborted(Report *r)
{
    SRep *s = (SRep *)r->ud;
    if (plat_break()) s->quit = TRUE;
    s_event(s, sui_poll(s->u, 0));
    if (!s->quit && !s->cancel && sui_paused(s->u)) {
        ULONG t = ab_ticks();
        while (!s->quit && !s->cancel && sui_paused(s->u)) {
            s_event(s, sui_poll(s->u, 25));
            if (plat_break()) s->quit = TRUE;
        }
        rep_paused(r, ab_ticks() - t);
    }
    return s->quit || s->cancel;
}

/* Run the jobs that are due; tell the window which one comes next. */
static void daemon_check(SRep *s, Attempt *att, LONG *natt)
{
    char (*names)[32] = mem_alloc(32 * MAXJOBS);
    Job *j = (Job *)mem_alloc(sizeof(Job));
    LONG n, i, a;
    if (!names || !j) goto out;
    n = job_list(names, MAXJOBS);
    for (i = 0; i < n && !s->quit; i++) {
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
        if (!j->before[0] && !plat_exists(j->dest)) { job_free(j); continue; }   /* not mounted now (a script may mount it) */
        if (plat_exists(jobdir) && repo_list(jobdir, &l, FALSE)) {
            if (l.n && (!lastp || ab_datecmp(&l.b[l.n - 1].start, lastp) > 0)) { last = l.b[l.n - 1].start; lastp = &last; }
            repo_free(&l);
        }
        if (sched_due(j, &now, lastp)) {
            if (a == *natt && *natt < MAXJOBS) { ab_strlcpy(att[a].name, j->name, 32); (*natt)++; }
            if (a < MAXJOBS) att[a].tried = now;
            s->cancel = FALSE;
            sui_job(s->u, j->name, BK_AUTO);
            job_run(j, BK_AUTO, &s->r, NULL);
            sui_job(s->u, NULL, 0);
            if (s->cancel) rep_msg(&s->r, RL_INFO, "The backup of %s was stopped from the scheduler window", j->name);
        }
        job_free(j);
    }
    /* the next scheduled moment of any job, for the window */
    {
        ABDate now, m, best;
        char bestname[32];
        bestname[0] = 0;
        plat_now(&now);
        for (i = 0; i < n; i++) {
            if (!job_load_named(j, names[i])) continue;
            if (sched_next_moment(j, &now, &m) && (!bestname[0] || ab_datecmp(&m, &best) < 0)) {
                best = m;
                ab_strlcpy(bestname, j->name, sizeof(bestname));
            }
            job_free(j);
        }
        sui_next(s->u, bestname[0] ? bestname : NULL, &best);
    }
out:
    if (names) mem_free(names);
    if (j) mem_free(j);
}

LONG sched_daemon(Report *rep, const char *popkey, BOOL popup)
{
    Attempt *att = (Attempt *)mem_alloc(sizeof(Attempt) * MAXJOBS);
    SRep *s = (SRep *)mem_alloc(sizeof(SRep));
    LONG natt = 0;
    if (!att || !s) { if (att) mem_free(att); if (s) mem_free(s); return RETURN_FAIL; }
    if (!plat_daemon_begin()) {
        rep_msg(rep, RL_ERROR, "The AmiBackup scheduler is already running");
        mem_free(att); mem_free(s);
        return RETURN_WARN;
    }
    s->out = rep;
    s->r.msg = s_msg;
    s->r.progress = s_progress;
    s->r.aborted = s_aborted;
    s->r.ud = s;
    s->r.quiet = rep ? rep->quiet : FALSE;
    s->r.verbose = rep ? rep->verbose : FALSE;
    s->u = sui_open(popkey, popup);
    rep_msg(rep, RL_INFO, "AmiBackup scheduler started (Ctrl-C stops it)");
    while (!s->quit) {
        ABDate start, now;
        if (!sui_paused(s->u) && !sui_disabled(s->u)) daemon_check(s, att, &natt);
        /* wait for the next minute, serving the window meanwhile */
        plat_now(&start);
        while (!s->quit) {
            LONG e = sui_poll(s->u, 25);
            if (plat_break()) s->quit = TRUE;
            s_event(s, e);
            if (e == SUI_WAKE) break;
            plat_now(&now);
            if (now.days != start.days || now.mins != start.mins) break;
        }
    }
    rep_msg(rep, RL_INFO, "AmiBackup scheduler stopped");
    sui_close(s->u);
    plat_daemon_end();
    mem_free(att);
    mem_free(s);
    return RETURN_OK;
}

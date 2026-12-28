/*
 * repo.c - the backups in a job directory: listing, cleaning up after
 * interrupted runs, deleting sets (pruning).
 */
#include "ab.h"

/* "YYYYMMDD-HHMMSS-X" followed by ext; returns the type letter or 0. */
static UBYTE stamp_name(const char *name, const char *ext, char *stamp)
{
    ULONG i, el = ext[0] == '#' ? 4 : strlen(ext);
    if (strlen(name) != 17 + el) return 0;
    for (i = 0; i < 15; i++) {
        if (i == 8) { if (name[i] != '-') return 0; }
        else if (name[i] < '0' || name[i] > '9') return 0;
    }
    if (name[15] != '-' || (name[16] != 'F' && name[16] != 'I')) return 0;
    if (ext[0] == '#') {                          /* ".NNN" */
        if (name[17] != '.') return 0;
        for (i = 18; i < 21; i++) if (name[i] < '0' || name[i] > '9') return 0;
    } else if (ab_stricmp(name + 17, ext)) {
        return 0;
    }
    if (stamp) { memcpy(stamp, name, 15); stamp[15] = 0; }
    return (UBYTE)name[16];
}

/* ---- a growing list of names ------------------------------------------ */
typedef struct { char (*n)[32]; ULONG *size; LONG count, max; } Names;

static BOOL names_add(Names *l, const char *name, ULONG size)
{
    if (l->count == l->max) {
        LONG nm = l->max ? l->max * 2 : 64;
        char (*nn)[32] = mem_alloc(32 * (ULONG)nm);
        ULONG *ns = (ULONG *)mem_alloc(sizeof(ULONG) * (ULONG)nm);
        if (!nn || !ns) { if (nn) mem_free(nn); if (ns) mem_free(ns); return FALSE; }
        if (l->n) { memcpy(nn, l->n, 32 * (ULONG)l->count); memcpy(ns, l->size, sizeof(ULONG) * (ULONG)l->count); mem_free(l->n); mem_free(l->size); }
        l->n = nn; l->size = ns; l->max = nm;
    }
    ab_strlcpy(l->n[l->count], name, 32);
    l->size[l->count] = size;
    l->count++;
    return TRUE;
}

static void names_free(Names *l)
{
    if (l->n) mem_free(l->n);
    if (l->size) mem_free(l->size);
    memset(l, 0, sizeof(*l));
}

static BOOL names_fn(void *ud, const PInfo *pi)
{
    if (pi->type == REC_FILE && strlen(pi->name) < 32) names_add((Names *)ud, pi->name, pi->size);
    return TRUE;
}

static BOOL scan_names(const char *jobdir, Names *l)
{
    memset(l, 0, sizeof(*l));
    return plat_scandir(jobdir, names_fn, l) == 0;
}

/* ---- listing --------------------------------------------------------- */
void repo_free(BakList *l)
{
    if (l->b) mem_free(l->b);
    memset(l, 0, sizeof(*l));
}

void repo_catpath(const char *jobdir, const BakInfo *b, char *buf, ULONG size)
{
    char n[32];
    snprintf(n, sizeof(n), "%s-%c.cat", b->stamp, b->type);
    ab_join(buf, size, jobdir, n);
}

BOOL repo_list(const char *jobdir, BakList *l, BOOL sizes)
{
    Names names;
    LONG i, k;
    CatHdr *h;
    memset(l, 0, sizeof(*l));
    if (!scan_names(jobdir, &names)) return FALSE;
    h = (CatHdr *)mem_alloc(sizeof(CatHdr));
    if (!h) { names_free(&names); return FALSE; }
    for (i = 0; i < names.count; i++) {
        char stamp[AB_STAMPLEN], path[AB_PATHLEN];
        UBYTE t = stamp_name(names.n[i], ".cat", stamp);
        BakInfo *b;
        ULONG count;
        if (!t) continue;
        ab_join(path, sizeof(path), jobdir, names.n[i]);
        if (!cat_peek(path, h, &count) || strcmp(h->stamp, stamp) || h->type != t) continue;
        if (l->n == l->max) {
            LONG nm = l->max ? l->max * 2 : 32;
            BakInfo *nb = (BakInfo *)mem_alloc(sizeof(BakInfo) * (ULONG)nm);
            if (!nb) break;
            if (l->b) { memcpy(nb, l->b, sizeof(BakInfo) * (ULONG)l->n); mem_free(l->b); }
            l->b = nb; l->max = nm;
        }
        b = &l->b[l->n++];
        memset(b, 0, sizeof(*b));
        ab_strlcpy(b->stamp, stamp, sizeof(b->stamp));
        ab_strlcpy(b->setstamp, h->setstamp, sizeof(b->setstamp));
        b->type = t;
        b->start = h->start;
        b->files = count;
        ab_strlcpy(b->xpk, h->xpk, sizeof(b->xpk));
    }
    mem_free(h);
    for (i = 1; i < l->n; i++)                       /* oldest first */
        for (k = i; k > 0 && strcmp(l->b[k - 1].stamp, l->b[k].stamp) > 0; k--) {
            BakInfo t = l->b[k]; l->b[k] = l->b[k - 1]; l->b[k - 1] = t;
        }
    if (sizes)
        for (i = 0; i < names.count; i++) {
            char stamp[AB_STAMPLEN];
            UBYTE t = stamp_name(names.n[i], "#", stamp);
            if (!t) continue;
            for (k = 0; k < l->n; k++)
                if (l->b[k].type == t && !strcmp(l->b[k].stamp, stamp)) {
                    l->b[k].kb += (names.size[i] + 1023) / 1024;
                    l->b[k].vols++;
                }
        }
    names_free(&names);
    return TRUE;
}

/* ---- finding job directories ------------------------------------------ */
typedef struct DirName { struct DirName *next; char name[AB_NAMELEN]; } DirName;
typedef struct { DirName *dirs; BOOL isjob, wantdirs; } SearchDir;

static BOOL search_fn(void *ud, const PInfo *pi)
{
    SearchDir *s = (SearchDir *)ud;
    if (pi->type == REC_FILE && stamp_name(pi->name, ".cat", NULL)) { s->isjob = TRUE; return FALSE; }
    if (pi->type == REC_DIR && s->wantdirs) {
        DirName *d = (DirName *)mem_alloc(sizeof(DirName));
        if (!d) return FALSE;
        ab_strlcpy(d->name, pi->name, sizeof(d->name));
        d->next = s->dirs;
        s->dirs = d;
    }
    return TRUE;
}

static LONG search_dir(const char *dir, LONG depth, char (*path)[FOUND_PATHLEN], LONG n, LONG max)
{
    SearchDir s;
    DirName *d;
    if (n >= max) return n;
    s.dirs = NULL; s.isjob = FALSE; s.wantdirs = depth > 0;
    plat_scandir(dir, search_fn, &s);
    if (s.isjob && strlen(dir) < FOUND_PATHLEN) ab_strlcpy(path[n++], dir, FOUND_PATHLEN);
    while ((d = s.dirs) != NULL) {
        s.dirs = d->next;
        if (!s.isjob) {
            char *sub = (char *)mem_alloc(AB_PATHLEN);
            if (sub) {
                ab_join(sub, AB_PATHLEN, dir, d->name);
                n = search_dir(sub, depth - 1, path, n, max);
                mem_free(sub);
            }
        }
        mem_free(d);
    }
    return n;
}

LONG repo_search(const char *dir, LONG depth, char (*path)[FOUND_PATHLEN], LONG max)
{
    LONG n = search_dir(dir, depth, path, 0, max), i, k;
    for (i = 1; i < n; i++)
        for (k = i; k > 0 && ab_stricmp(path[k - 1], path[k]) > 0; k--) {
            char t[FOUND_PATHLEN];
            memcpy(t, path[k], sizeof(t)); memcpy(path[k], path[k - 1], sizeof(t)); memcpy(path[k - 1], t, sizeof(t));
        }
    return n;
}

LONG repo_clock(const BakList *l, const ABDate *now)
{
    LONG y, m, d;
    ab_date_ymd(now, &y, &m, &d);
    if (y < CLK_MINYEAR) return CLK_UNSET;
    if (l->n) {
        ULONG last = ab_secs(&l->b[l->n - 1].start), t = ab_secs(now);
        if (t < last && last - t > 2UL * 3600) return CLK_BEHIND;
    }
    return CLK_OK;
}

LONG repo_find(const BakList *l, const ABDate *when)
{
    LONG i;
    if (!when) return l->n - 1;
    for (i = l->n - 1; i >= 0; i--)
        if (ab_datecmp(&l->b[i].start, when) <= 0) return i;
    return -1;
}

LONG repo_find_stamp(const BakList *l, const char *stamp)
{
    LONG i;
    for (i = 0; i < l->n; i++)
        if (!strcmp(l->b[i].stamp, stamp) || !ab_strnicmp(l->b[i].stamp, stamp, strlen(stamp))) return i;
    return -1;
}

/* ---- cleaning up ---------------------------------------------------- */
static BOOL has_cat(const Names *n, const char *stamp, UBYTE t)
{
    char want[32];
    LONG i;
    snprintf(want, sizeof(want), "%s-%c.cat", stamp, t);
    for (i = 0; i < n->count; i++) if (!ab_stricmp(n->n[i], want)) return TRUE;
    return FALSE;
}

LONG repo_cleanup(const char *jobdir, Report *rep)
{
    Names n;
    LONG i, deleted = 0;
    if (!scan_names(jobdir, &n)) return 0;
    for (i = 0; i < n.count; i++) {
        char stamp[AB_STAMPLEN], path[AB_PATHLEN];
        UBYTE t = stamp_name(n.n[i], "#", stamp);
        BOOL kill = FALSE;
        if (t) kill = !has_cat(&n, stamp, t);
        else if (stamp_name(n.n[i], ".cat.tmp", stamp)) kill = TRUE;
        if (!kill) continue;
        ab_join(path, sizeof(path), jobdir, n.n[i]);
        if (plat_delete(path)) deleted++;
        else rep_msg(rep, RL_WARN, "Cannot delete %s", path);
    }
    if (deleted) rep_msg(rep, RL_INFO, "Deleted %ld file(s) of an interrupted backup", deleted);
    names_free(&n);
    return deleted;
}

/* ---- deleting sets --------------------------------------------------- */
/* One backup.  *gone: its catalog is deleted, so it does not exist any more. */
static BOOL delete_backup(const char *jobdir, const BakInfo *b, const Names *n, BOOL *gone, Report *rep)
{
    char path[AB_PATHLEN], stamp[AB_STAMPLEN];
    LONG k;
    BOOL ok = TRUE;
    repo_catpath(jobdir, b, path, sizeof(path));
    *gone = plat_delete(path);                        /* catalog first: then it is gone */
    if (!*gone) { rep_msg(rep, RL_ERROR, "Cannot delete %s", path); return FALSE; }
    for (k = 0; k < n->count; k++) {
        UBYTE t = stamp_name(n->n[k], "#", stamp);
        if (t != b->type || strcmp(stamp, b->stamp)) continue;
        ab_join(path, sizeof(path), jobdir, n->n[k]);
        if (!plat_delete(path)) { rep_msg(rep, RL_WARN, "Cannot delete %s", path); ok = FALSE; }
    }
    return ok;
}

BOOL repo_delete_set(const char *jobdir, const char *setstamp, Report *rep)
{
    BakList l;
    Names n;
    LONG i;
    BOOL ok = TRUE, gone = TRUE;
    if (!repo_list(jobdir, &l, FALSE)) return FALSE;
    if (!scan_names(jobdir, &n)) { repo_free(&l); return FALSE; }
    for (i = l.n - 1; i >= 0 && gone; i--)           /* newest first; one that stays needs the older ones */
        if (!strcmp(l.b[i].setstamp, setstamp) && !delete_backup(jobdir, &l.b[i], &n, &gone, rep)) ok = FALSE;
    names_free(&n);
    repo_free(&l);
    return ok;
}

void repo_mark(const BakList *l, UBYTE *mark, LONG i, BOOL on)
{
    LONG k;
    for (k = 0; k < l->n; k++)                        /* the list is sorted by stamp */
        if (!strcmp(l->b[k].setstamp, l->b[i].setstamp) && (on ? k >= i : k <= i)) mark[k] = on ? 1 : 0;
}

void repo_mark_old(const BakList *l, UBYTE *mark, LONG keep)
{
    LONG i, k, newer;
    if (keep <= 0) return;
    for (i = 0; i < l->n; i++) {
        newer = 0;                                    /* sets newer than this one's */
        for (k = 0; k < l->n; k++) {
            LONG m;
            if (strcmp(l->b[k].setstamp, l->b[i].setstamp) <= 0) continue;
            for (m = 0; m < k; m++) if (!strcmp(l->b[m].setstamp, l->b[k].setstamp)) break;
            if (m == k) newer++;
        }
        if (newer >= keep) mark[i] = 1;
    }
}

LONG repo_delete_marked(const char *jobdir, const BakList *l, UBYTE *mark, Report *rep)
{
    char what[80], path[AB_PATHLEN];
    char stuck[AB_STAMPLEN];
    PFile *lock;
    Names n;
    LONG i, deleted = 0;
    BOOL opened, gone;
    ab_join(path, sizeof(path), jobdir, "Running");
    lock = plat_lockfile(path);
    if (!lock) {
        rep_msg(rep, RL_ERROR, "Nothing was deleted: a backup is running, or the destination cannot be written");
        return -1;
    }
    snprintf(what, sizeof(what), "Deleting chosen backups of %s", ab_basename(jobdir));
    opened = joblog_begin(jobdir, rep, what);
    for (i = 0; i < l->n; i++) if (mark[i]) repo_mark(l, mark, i, TRUE);
    stuck[0] = 0;
    if (scan_names(jobdir, &n)) {
        for (i = l->n - 1; i >= 0; i--) {             /* newest first */
            if (!mark[i] || !strcmp(l->b[i].setstamp, stuck)) continue;
            if (rep_aborted(rep)) { rep_msg(rep, RL_ERROR, "Stopped"); break; }
            rep_msg(rep, RL_INFO, "Deleting the %s backup %s", l->b[i].type == 'F' ? "full" : "incremental", l->b[i].stamp);
            delete_backup(jobdir, &l->b[i], &n, &gone, rep);
            if (gone) deleted++;
            else ab_strlcpy(stuck, l->b[i].setstamp, sizeof(stuck));   /* it still needs the older ones */
        }
        names_free(&n);
    } else {
        rep_msg(rep, RL_ERROR, "Cannot read %s", jobdir);
    }
    rep_msg(rep, RL_INFO, "%ld backup(s) deleted", deleted);
    joblog_end(rep, opened);
    plat_unlockfile(lock, path);
    return deleted;
}

static LONG do_prune(const char *jobdir, LONG keep, Report *rep)
{
    BakList l;
    char (*sets)[AB_STAMPLEN];
    LONG i, k, nsets = 0, deleted = 0;
    if (keep <= 0 || !repo_list(jobdir, &l, FALSE)) return 0;
    sets = mem_alloc(AB_STAMPLEN * (ULONG)(l.n + 1));
    if (!sets) { repo_free(&l); return 0; }
    for (i = 0; i < l.n; i++) {                       /* distinct sets, oldest first */
        for (k = 0; k < nsets; k++) if (!strcmp(sets[k], l.b[i].setstamp)) break;
        if (k == nsets) ab_strlcpy(sets[nsets++], l.b[i].setstamp, AB_STAMPLEN);
    }
    for (k = 1; k < nsets; k++) {                     /* by set stamp */
        LONG j;
        for (j = k; j > 0 && strcmp(sets[j - 1], sets[j]) > 0; j--) {
            char t[AB_STAMPLEN];
            memcpy(t, sets[j], AB_STAMPLEN); memcpy(sets[j], sets[j - 1], AB_STAMPLEN); memcpy(sets[j - 1], t, AB_STAMPLEN);
        }
    }
    for (k = 0; k < nsets - keep; k++) {
        rep_msg(rep, RL_INFO, "Pruning the backup set of %s", sets[k]);
        if (repo_delete_set(jobdir, sets[k], rep)) deleted++;
    }
    mem_free(sets);
    repo_free(&l);
    return deleted;
}

LONG repo_prune(const char *jobdir, LONG keep, Report *rep)
{
    char what[64];
    BOOL opened;
    LONG n;
    snprintf(what, sizeof(what), "Prune of %s, keeping %ld full set(s)", ab_basename(jobdir), keep);
    opened = joblog_begin(jobdir, rep, what);
    n = do_prune(jobdir, keep, rep);
    if (opened) rep_msg(rep, RL_INFO, "%ld set(s) deleted", n);
    joblog_end(rep, opened);
    return n;
}

/* ------------------------------------------------------------------ */
/* the job log                                                         */
/* ------------------------------------------------------------------ */
void joblog_trim(const char *path)
{
    char tmp[AB_PATHLEN];
    PFile *f, *o;
    char *buf;
    LONG size, got, i = 0;
    plat_quiet(TRUE);
    f = pf_open(path, PF_READ);
    plat_quiet(FALSE);
    if (!f) return;
    size = pf_size(f);
    if (size <= JOBLOG_MAX || !(buf = (char *)mem_alloc(JOBLOG_KEEP))) { pf_close(f); return; }
    got = pf_seek(f, size - JOBLOG_KEEP) ? pf_read(f, buf, JOBLOG_KEEP) : -1;
    pf_close(f);
    if (got > 0) {
        while (i < got && buf[i] != '\n') i++;          /* start at a whole line */
        i++;
        ab_strlcpy(tmp, path, sizeof(tmp));
        ab_strlcat(tmp, ".tmp", sizeof(tmp));
        o = pf_open(tmp, PF_WRITE);
        if (o) {
            BOOL ok = i >= got || pf_write(o, buf + i, got - i) == got - i;
            pf_close(o);
            if (ok && plat_delete(path) && plat_rename(tmp, path)) { mem_free(buf); return; }
            plat_delete(tmp);
        }
    }
    mem_free(buf);
}

BOOL joblog_begin(const char *jobdir, Report *rep, const char *what)
{
    char path[AB_PATHLEN], dt[40];
    ABDate now;
    if (!rep || rep->log) return FALSE;
    ab_join(path, sizeof(path), jobdir, "AmiBackup.log");
    joblog_trim(path);
    plat_quiet(TRUE);
    rep->log = pf_open(path, PF_APPEND);
    plat_quiet(FALSE);
    if (!rep->log) return FALSE;
    plat_now(&now);
    ab_datestr(&now, dt, sizeof(dt));
    rep_msg(rep, RL_INFO, "");
    rep_msg(rep, RL_INFO, "=== %s, %s ===", what, dt);
    return TRUE;
}

void joblog_end(Report *rep, BOOL opened)
{
    if (opened && rep && rep->log) { pf_close(rep->log); rep->log = NULL; }
}

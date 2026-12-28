/*
 * backup.c - full and incremental backups.
 *
 * The sources are walked depth first with every directory's entries
 * sorted in catalog order (FORMAT.md 4.3).  An incremental backup reads
 * the previous catalog alongside, in the same order, so each object on
 * disk meets its previous record without either list being held in
 * memory.  An object whose size, date, protection bits (except A) and
 * comment are the same as in the previous record keeps the previous
 * record's data; everything else is written to the archive.
 */
#include "ab.h"

/* ---- one directory's entries --------------------------------------- */
static char *pool_str(DList *d, const char *s)
{
    ULONG l = strlen(s) + 1;
    PBlock *b = d->pool;
    if (l > PBLOCK_SIZE - sizeof(PBlock)) return NULL;
    if (!b || b->used + l > PBLOCK_SIZE - sizeof(PBlock)) {
        b = (PBlock *)mem_alloc(PBLOCK_SIZE);
        if (!b) return NULL;
        b->next = d->pool;
        b->used = 0;
        d->pool = b;
    }
    {
        char *p = (char *)(b + 1) + b->used;
        memcpy(p, s, l);
        b->used += l;
        return p;
    }
}

BOOL dlist_fn(void *ud, const PInfo *pi)
{
    DList *d = (DList *)ud;
    DEnt *e;
    if (d->n == d->max) {
        LONG nm = d->max ? d->max * 2 : 64;
        DEnt *ne = (DEnt *)mem_alloc(sizeof(DEnt) * (ULONG)nm);
        if (!ne) { d->nomem = TRUE; return FALSE; }
        if (d->e) { memcpy(ne, d->e, sizeof(DEnt) * (ULONG)d->n); mem_free(d->e); }
        d->e = ne; d->max = nm;
    }
    e = &d->e[d->n];
    e->name = pool_str(d, pi->name);
    e->comment = pi->comment[0] ? pool_str(d, pi->comment) : NULL;
    if (!e->name || (pi->comment[0] && !e->comment)) { d->nomem = TRUE; return FALSE; }
    e->size = pi->size; e->prot = pi->prot; e->date = pi->date;
    e->uid = pi->uid; e->gid = pi->gid; e->type = pi->type;
    d->n++;
    return TRUE;
}

void dlist_free(DList *d)
{
    while (d->pool) { PBlock *n = d->pool->next; mem_free(d->pool); d->pool = n; }
    if (d->e) mem_free(d->e);
    memset(d, 0, sizeof(*d));
}

void dlist_sort(DList *d)                 /* Shell sort, gaps 3h+1 */
{
    LONG gap = 1, i, k;
    while (gap < d->n / 3) gap = gap * 3 + 1;
    for (; gap > 0; gap /= 3)
        for (i = gap; i < d->n; i++) {
            DEnt t = d->e[i];
            for (k = i; k >= gap && ab_pathcmp(d->e[k - gap].name, t.name) > 0; k -= gap)
                d->e[k] = d->e[k - gap];
            d->e[k] = t;
        }
}

/* ---- the backup state -------------------------------------------- */
typedef struct {
    const Job   *j;
    Report      *rep;
    BackupStats *st;
    Select       sel;
    VolWriter    vw;
    Catalog      cat;
    CatHdr      *hdr;
    Catalog      prev;
    CatHdr      *phdr;
    BOOL         have_prev, prev_ok;
    CatRec      *pr;                       /* previous catalog: current record */
    CatRec      *r;                        /* the record being made            */
    BOOL         full, fatal;
    UWORD        self;                     /* own index in the backup table    */
    UWORD        src;
    char         root[AB_PATHLEN];         /* source as given                   */
    char         canon[AB_PATHLEN];        /* canonical source                  */
    char         jobcanon[AB_PATHLEN];     /* canonical job directory           */
    ULONG        tick;
    BOOL         pr_valid, pr_used;        /* pr holds a record / met on disk */
    char         gone[AB_PATHLEN];         /* the deleted directory we are in */
    UWORD        gonesrc;
    ULONG        gonein;                   /* files in it                     */
    ULONG        gonelines;
} BK;

#define GONE_LINES 100                     /* of deleted objects, in the log  */

static void gone_line(BK *b, const char *path, BOOL dir)
{
    char full[AB_PATHLEN];
    b->gonelines++;
    if (b->gonelines > GONE_LINES) return;
    ab_join(full, sizeof(full), b->hdr->src[b->gonesrc].spec, path);
    if (dir) rep_msg(b->rep, RL_INFO, "Deleted since the last backup: %s (directory, %lu files)", full, b->gonein);
    else rep_msg(b->rep, RL_INFO, "Deleted since the last backup: %s", full);
}

static void gone_flush(BK *b)
{
    if (b->gone[0]) gone_line(b, b->gone, TRUE);
    b->gone[0] = 0;
    b->gonein = 0;
}

/* A record of the previous catalog that was not met on disk: deleted, or
 * no longer selected.  The records of a directory follow it. */
static void gone_rec(BK *b, const CatRec *p)
{
    ULONG l = strlen(b->gone);
    BOOL dir = p->type == REC_DIR;
    if (p->src >= b->hdr->nsrc) return;
    if (l && p->src == b->gonesrc && !ab_strnicmp(p->path, b->gone, l) && p->path[l] == '/') {
        if (dir) b->st->gonedirs++;
        else { b->st->gonefiles++; b->gonein++; }
        return;
    }
    gone_flush(b);
    {
        char full[AB_PATHLEN];
        ab_join(full, sizeof(full), b->hdr->src[p->src].spec, p->path);
        if (plat_exists(full)) { if (!dir) b->st->dropped++; return; }
    }
    b->gonesrc = p->src;
    if (dir) { b->st->gonedirs++; ab_strlcpy(b->gone, p->path, sizeof(b->gone)); }
    else { b->st->gonefiles++; gone_line(b, p->path, FALSE); }
}

static void prev_next(BK *b)
{
    LONG rc;
    if (!b->prev_ok) return;
    if (b->pr_valid && !b->pr_used) gone_rec(b, b->pr);
    b->pr_used = FALSE;
    rc = cat_next(&b->prev, b->pr);
    b->pr_valid = rc > 0;
    if (rc < 0) {
        rep_msg(b->rep, RL_WARN, "The previous catalog is damaged; files after this point are backed up again");
        b->prev_ok = FALSE;
    } else if (rc == 0) {
        b->prev_ok = FALSE;
    }
}

/* Move the previous catalog up to (src, path); TRUE if it is there. */
static BOOL prev_seek(BK *b, UWORD src, const char *path)
{
    while (b->prev_ok) {
        LONG c = ab_reccmp(b->pr->src, b->pr->path, src, path);
        if (c == 0) { b->pr_used = TRUE; return TRUE; }
        if (c > 0) return FALSE;
        prev_next(b);
    }
    return FALSE;
}

/* Copy the previous records of everything below rel (rel itself
 * excluded) unchanged: for sources or directories that cannot be read
 * now, which does not mean their files are gone. */
static void carry_prev(BK *b, const char *rel)
{
    ULONG l = strlen(rel);
    while (b->prev_ok && !b->fatal) {
        CatRec *p = b->pr;
        if (p->src < b->src) { prev_next(b); continue; }
        if (p->src > b->src) break;
        if (l) {
            if (ab_pathcmp(p->path, rel) <= 0) { prev_next(b); continue; }
            if (ab_strnicmp(p->path, rel, l) || p->path[l] != '/') break;
        }
        if (!cat_put(&b->cat, p)) { b->fatal = TRUE; rep_msg(b->rep, RL_ERROR, "Cannot write the catalog"); }
        if (p->type == REC_FILE) b->st->files++;
        rep_end(b->rep, RP_OTHER, 0);
        b->pr_used = TRUE;
        prev_next(b);
    }
}

static BOOL same_meta(const CatRec *p, const DEnt *e)
{
    return p->type == REC_FILE && p->size == e->size &&
           p->date.days == e->date.days && p->date.mins == e->date.mins && p->date.ticks == e->date.ticks &&
           (p->prot & ~(ULONG)FIBF_ARCHIVE_BIT) == (e->prot & ~(ULONG)FIBF_ARCHIVE_BIT) &&
           !strcmp(p->comment, e->comment ? e->comment : "") &&
           !(p->flags & RECF_INCOMPLETE) && (p->bref != BREF_NONE || p->size == 0);
}

static BOOL file_crc(BK *b, const char *full, ULONG *crc)
{
    PFile *f = pf_open(full, PF_READ);
    LONG n;
    *crc = 0;
    if (!f) return FALSE;
    while ((n = pf_read(f, b->vw.in, (LONG)AB_CHUNK)) > 0) *crc = ab_crc32(*crc, b->vw.in, (ULONG)n);
    pf_close(f);
    return n == 0;
}

/* Convert a hard link's target (full path) to a path relative to the
 * source; FALSE if it is outside. */
static BOOL target_rel(BK *b, const char *target, char *rel, ULONG size)
{
    ULONG l = strlen(b->canon);
    if (ab_strnicmp(target, b->canon, l)) return FALSE;
    target += l;
    if (b->canon[l - 1] != ':' && b->canon[l - 1] != '/') {
        if (*target != '/') return FALSE;
        target++;
    }
    ab_strlcpy(rel, target, size);
    return rel[0] != 0;
}

static BOOL put_rec(BK *b)
{
    if (!cat_put(&b->cat, b->r)) {
        rep_msg(b->rep, RL_ERROR, "Cannot write the catalog: %s", "destination full or not writable");
        b->fatal = TRUE;
        return FALSE;
    }
    return TRUE;
}

/* Is this directory entry to be backed up?  Also fills in pi for it. */
#define W_NO       0
#define W_YES      1
#define W_FILTERED 2
static LONG wanted(BK *b, const char *full, const char *canonchild, const DEnt *e, PInfo *pi)
{
    BOOL below = FALSE;
    LONG dec;
    if (b->jobcanon[0] && !ab_stricmp(canonchild, b->jobcanon)) return W_NO;   /* our own backups */
    dec = sel_path(&b->sel, full, &below);
    if (dec == SEL_EXCLUDE && !(e->type == REC_DIR && below)) return W_NO;
    memset(pi, 0, sizeof(*pi));
    ab_strlcpy(pi->name, e->name, sizeof(pi->name));
    pi->type = e->type; pi->size = e->size; pi->prot = e->prot; pi->date = e->date;
    return sel_filtered(&b->sel, full, pi) ? W_FILTERED : W_YES;
}

/* Count what walk() will meet below rel, for the progress.  Errors are
 * left for walk() to report.  FALSE: stopped. */
static BOOL count_dir(BK *b, const char *rel)
{
    DList d;
    char *relchild = (char *)mem_alloc(AB_PATHLEN * 3 + sizeof(PInfo)), *full, *canonchild;
    PInfo *pi;
    LONG i;
    BOOL ok = TRUE;
    if (!relchild) return TRUE;
    full = relchild + AB_PATHLEN;
    canonchild = full + AB_PATHLEN;
    pi = (PInfo *)(canonchild + AB_PATHLEN);
    memset(&d, 0, sizeof(d));
    ab_join(full, AB_PATHLEN, b->root, rel);
    if (!plat_scandir(full, dlist_fn, &d) && !d.nomem) {
        for (i = 0; ok && i < d.n; i++) {
            const DEnt *e = &d.e[i];
            if (rep_aborted(b->rep)) { ok = FALSE; break; }
            ab_join(relchild, AB_PATHLEN, rel, e->name);
            if (!rel[0]) ab_strlcpy(relchild, e->name, AB_PATHLEN);
            ab_join(full, AB_PATHLEN, b->root, relchild);
            ab_join(canonchild, AB_PATHLEN, b->canon, relchild);
            if (wanted(b, full, canonchild, e, pi) != W_YES) continue;
            rep_count(b->rep, full, e->type == REC_FILE, e->type == REC_FILE ? e->size : 0);
            if (e->type == REC_DIR) ok = count_dir(b, relchild);
        }
    }
    dlist_free(&d);
    mem_free(relchild);
    return ok;
}

static void walk(BK *b, const char *rel);

static void do_entry(BK *b, const char *rel, const DEnt *e)
{
    char *relchild, *full, *canonchild;
    CatRec *r = b->r;
    BOOL match;
    LONG how = RP_OTHER, dec;
    BOOL counted = TRUE;                    /* rep_end() still to be called */
    PInfo pi;

    relchild = (char *)mem_alloc(AB_PATHLEN * 3);
    if (!relchild) { rep_msg(b->rep, RL_ERROR, "Out of memory"); b->fatal = TRUE; return; }
    full = relchild + AB_PATHLEN;
    canonchild = full + AB_PATHLEN;
    ab_join(relchild, AB_PATHLEN, rel, e->name);
    if (!rel[0]) ab_strlcpy(relchild, e->name, AB_PATHLEN);
    ab_join(full, AB_PATHLEN, b->root, relchild);
    ab_join(canonchild, AB_PATHLEN, b->canon, relchild);

    dec = wanted(b, full, canonchild, e, &pi);
    if (dec != W_YES) {
        counted = FALSE;
        if (dec == W_FILTERED) {
            rep_msg(b->rep, RL_DEBUG, "Filtered: %s", full);
            if (e->type == REC_FILE) rep_filtered(b->rep, e->size);
        }
        goto done;
    }

    memset(r, 0, sizeof(*r));
    r->type = e->type;
    r->src = b->src;
    ab_strlcpy(r->path, relchild, sizeof(r->path));
    r->size = (e->type == REC_FILE) ? e->size : 0;
    r->prot = e->prot;
    r->date = e->date;
    r->uid = e->uid; r->gid = e->gid;
    ab_strlcpy(r->comment, e->comment ? e->comment : "", sizeof(r->comment));
    r->bref = BREF_NONE;

    if (e->type == REC_SOFTLINK || e->type == REC_HARDFILE || e->type == REC_HARDDIR) {
        char *t = canonchild;                      /* reuse as buffer */
        if (!plat_readlink(full, e->type, t, AB_PATHLEN)) {
            rep_msg(b->rep, RL_WARN, "Cannot read the link %s - skipped", full);
            prev_seek(b, b->src, relchild);                /* not deleted */
            b->st->failed++;
            goto done;
        }
        if (e->type == REC_SOFTLINK) {
            ab_strlcpy(r->link, t, sizeof(r->link));
        } else if (!target_rel(b, t, r->link, sizeof(r->link))) {
            if (e->type == REC_HARDDIR) {
                rep_msg(b->rep, RL_WARN, "%s links to %s outside the source - only the link is recorded", full, t);
                ab_strlcpy(r->link, t, sizeof(r->link));
            } else {
                PInfo ti;                          /* outside: back up its contents */
                if (!plat_examine(t, &ti)) {
                    rep_msg(b->rep, RL_WARN, "Cannot read %s (linked from %s) - skipped", t, full);
                    b->st->failed++;
                    goto done;
                }
                r->type = REC_FILE;
                r->size = pi.size = ti.size;
            }
        }
        if (r->type != REC_FILE) {
            prev_seek(b, b->src, relchild);
            b->st->links++;
            put_rec(b);
            goto done;
        }
    }

    match = prev_seek(b, b->src, relchild);

    if (r->type == REC_DIR) {
        b->st->dirs++;
        rep_end(b->rep, RP_OTHER, 0);
        counted = FALSE;
        if (put_rec(b)) walk(b, relchild);
        goto done;
    }

    /* a file */
    rep_file(b->rep, full, e->size);
    if (!b->full && match && same_meta(b->pr, e) && b->pr->size == pi.size) {
        BOOL keep = TRUE;
        if (b->j->check && e->size) {
            ULONG crc;
            if (file_crc(b, full, &crc) && crc != b->pr->crc) {
                rep_msg(b->rep, RL_INFO, "Changed contents, same date: %s", full);
                keep = FALSE;
            }
        }
        if (keep) {
            r->size = b->pr->size; r->crc = b->pr->crc; r->flags = b->pr->flags;
            r->bref = b->pr->bref; r->vol = b->pr->vol; r->off = b->pr->off;
            b->st->unchanged++;
            how = RP_SKIP;
            b->st->files++;
            put_rec(b);
            goto done;
        }
    }
    if (pi.size == 0) {
        PFile *f = pf_open(full, PF_READ);         /* still empty?  then no data */
        UBYTE c;
        BOOL empty = f && pf_read(f, &c, 1) == 0;
        if (f) pf_close(f);
        if (empty) {
            b->st->written++; b->st->files++;
            how = RP_DONE;
            put_rec(b);
            goto done;
        }
    }
    {
        LONG rc = vw_add(&b->vw, b->src, relchild, full, (PInfo *)&pi, r, b->rep);
        if (rc == VW_FAIL) {
            if (!rep_aborted(b->rep)) {
                char t[100];
                plat_errtext(plat_ioerr(), t, sizeof(t));
                rep_msg(b->rep, RL_ERROR, "Cannot write the archive volume (%s)", t);
            }
            b->fatal = TRUE;
            goto done;
        }
        if (rc == VW_NOSOURCE) {
            char t[100];
            plat_errtext(plat_ioerr(), t, sizeof(t));
            b->st->failed++;
            if (match && b->pr->type == REC_FILE && (b->pr->bref != BREF_NONE || b->pr->size == 0)) {
                rep_msg(b->rep, RL_WARN, "Cannot read %s (%s) - the previous backup of it is kept", full, t);
                *r = *b->pr;
                b->st->files++;
                put_rec(b);
            } else {
                rep_msg(b->rep, RL_WARN, "Cannot read %s (%s) - not backed up", full, t);
            }
            goto done;
        }
        r->bref = b->self;
        b->st->written++;
        b->st->files++;
        how = RP_DONE;
        put_rec(b);
    }
done:
    if (counted) rep_end(b->rep, how, e->type == REC_FILE ? e->size : 0);
    mem_free(relchild);
}

static void walk(BK *b, const char *rel)
{
    DList d;
    char *dir;
    LONG i, err;
    dir = (char *)mem_alloc(AB_PATHLEN);
    if (!dir) { b->fatal = TRUE; return; }
    ab_join(dir, AB_PATHLEN, b->root, rel);
    memset(&d, 0, sizeof(d));
    err = plat_scandir(dir, dlist_fn, &d);
    if (d.nomem) {
        rep_msg(b->rep, RL_ERROR, "Out of memory reading the directory %s", dir);
        b->fatal = TRUE;
    } else if (err) {
        char t[100];
        plat_errtext(err, t, sizeof(t));
        rep_msg(b->rep, RL_WARN, "Cannot read the directory %s (%s)%s", dir, t,
                b->have_prev ? " - its previous backup is kept" : "");
        b->st->failed++;
        carry_prev(b, rel);
    } else {
        dlist_sort(&d);
        for (i = 0; i < d.n && !b->fatal; i++) {
            if (rep_aborted(b->rep)) { b->fatal = TRUE; rep_msg(b->rep, RL_ERROR, "Stopped"); break; }
            do_entry(b, rel, &d.e[i]);
        }
    }
    dlist_free(&d);
    mem_free(dir);
}

/* ---- deciding the kind of backup ---------------------------------- */
BOOL backup_full_due(const Job *j, const BakList *l, const ABDate *now)
{
    LONG i;
    for (i = l->n - 1; i >= 0; i--)
        if (l->b[i].type == 'F') break;
    if (i < 0) return TRUE;
    if (j->fullday >= 0 && ab_weekday(now) == j->fullday && l->b[i].start.days != now->days) return TRUE;
    if (j->fullevery && now->days >= l->b[i].start.days + j->fullevery) return TRUE;
    return FALSE;
}

/* Why an automatic backup is full or incremental, for the log. */
static void say_why(const Job *j, const BakList *l, const ABDate *now, BOOL full, Report *rep)
{
    static const char *const day[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    const ABDate *last = NULL;
    char dt[40];
    BOOL today;
    LONG i;
    for (i = l->n - 1; i >= 0 && !last; i--) if (l->b[i].type == 'F') last = &l->b[i].start;
    if (full) {
        if (!last) rep_msg(rep, RL_INFO, "Full, because there is no full backup yet");
        else if (j->fullday >= 0 && ab_weekday(now) == j->fullday)
            rep_msg(rep, RL_INFO, "Full, because it is %s", day[j->fullday]);
        else rep_msg(rep, RL_INFO, "Full, because the last full backup is %ld days old", (LONG)(now->days - last->days));
        return;
    }
    if (!last) return;
    today = j->fullday >= 0 && ab_weekday(now) == j->fullday && last->days == now->days;
    for (i = 1; i <= 7 + (LONG)j->fullevery; i++) {
        ABDate d = *now;
        d.days += (ULONG)i;
        if (!backup_full_due(j, l, &d)) continue;
        ab_datestr(&d, dt, sizeof(dt));
        dt[10] = 0;
        rep_msg(rep, RL_INFO, "Incremental, because %s; the next full one is due %s",
                today ? "today's full backup is already made" : "no full backup is due today", dt);
        return;
    }
    rep_msg(rep, RL_INFO, "Incremental, because this job makes full backups only by hand");
}

/* ---- the run ------------------------------------------------------- */
LONG backup_run(const Job *j, LONG mode, Report *rep, BackupStats *st)
{
    BK *b;
    BakList list;
    char *jobdir, *path, *tmp;
    PFile *lock = NULL, *log = NULL, *oldlog = rep ? rep->log : NULL;
    ABDate now, clock;
    LONG rc = RETURN_ERROR, i;
    BackupStats dummy;
    BOOL listed = FALSE;
    ULONG nprev = 0;
    ULONG err0 = rep ? rep->errors : 0, warn0 = rep ? rep->warnings : 0;

    if (!st) st = &dummy;
    memset(st, 0, sizeof(*st));
    if (!j->nsrc) { rep_msg(rep, RL_ERROR, "The job %s has no source", j->name); return RETURN_ERROR; }
    if (!j->dest[0]) { rep_msg(rep, RL_ERROR, "The job %s has no destination", j->name); return RETURN_ERROR; }

    b = (BK *)mem_alloc(sizeof(BK));
    jobdir = (char *)mem_alloc(AB_PATHLEN * 3);
    if (!b || !jobdir) { if (b) mem_free(b); if (jobdir) mem_free(jobdir); rep_msg(rep, RL_ERROR, "Out of memory"); return RETURN_FAIL; }
    path = jobdir + AB_PATHLEN;
    tmp = path + AB_PATHLEN;
    b->j = j; b->rep = rep; b->st = st;
    b->hdr = (CatHdr *)mem_alloc(sizeof(CatHdr));
    b->phdr = (CatHdr *)mem_alloc(sizeof(CatHdr));
    b->pr = (CatRec *)mem_alloc(sizeof(CatRec));
    b->r = (CatRec *)mem_alloc(sizeof(CatRec));
    if (!b->hdr || !b->phdr || !b->pr || !b->r) { rep_msg(rep, RL_ERROR, "Out of memory"); rc = RETURN_FAIL; goto out; }

    /* the job directory */
    job_dir(j, jobdir, AB_PATHLEN);
    if (!plat_mkdir(j->dest) || !plat_mkdir(jobdir)) {
        rep_msg(rep, RL_ERROR, "The destination %s is not available", jobdir);
        goto out;
    }
    ab_join(path, AB_PATHLEN, jobdir, "Running");
    lock = plat_lockfile(path);
    if (!lock) { rep_msg(rep, RL_ERROR, "Another backup of %s is running", j->name); goto out; }
    ab_join(path, AB_PATHLEN, jobdir, "AmiBackup.log");
    joblog_trim(path);
    log = pf_open(path, PF_APPEND);
    if (rep) rep->log = log;

    plat_now(&now);
    repo_cleanup(jobdir, rep);
    if (!repo_list(jobdir, &list, FALSE)) { rep_msg(rep, RL_ERROR, "Cannot read %s", jobdir); goto out; }
    listed = TRUE;

    /* full or incremental */
    b->full = (mode == BK_FULL) || list.n == 0 || (mode == BK_AUTO && backup_full_due(j, &list, &now));
    if (!b->full) {
        BakInfo *last = &list.b[list.n - 1];
        repo_catpath(jobdir, last, path, AB_PATHLEN);
        if (!cat_peek(path, b->hdr, &nprev)) nprev = 0;      /* hdr: filled in below */
        if (!cat_open(&b->prev, path, b->phdr)) {
            rep_msg(rep, RL_WARN, "The last catalog (%s) cannot be read - making a full backup", path);
            b->full = TRUE;
        } else if (b->phdr->nbak >= AB_MAXBAK) {
            rep_msg(rep, RL_INFO, "%ld backups in this set - making a full backup", (LONG)AB_MAXBAK);
            cat_close(&b->prev);
            b->full = TRUE;
        } else {
            BOOL same = b->phdr->nsrc == j->nsrc;
            for (i = 0; same && i < j->nsrc; i++)
                if (ab_stricmp(b->phdr->src[i].spec, j->src[i])) same = FALSE;
            if (!same) {
                rep_msg(rep, RL_INFO, "The sources of the job have changed - making a full backup");
                cat_close(&b->prev);
                b->full = TRUE;
            } else {
                b->have_prev = b->prev_ok = TRUE;
                prev_next(b);
            }
        }
    }

    /* stamp: unique and later than every backup there is */
    clock = now;
    if (list.n) {
        ABDate last;
        if (ab_parse_stamp(list.b[list.n - 1].stamp, &last) && ab_secs(&now) <= ab_secs(&last))
            ab_from_secs(ab_secs(&last) + 1, &now);
    }
    st->type = b->full ? 'F' : 'I';
    ab_stamp(&now, st->stamp);

    /* catalog header */
    {
        CatHdr *h = b->hdr;
        memset(h, 0, sizeof(*h));
        ab_strlcpy(h->stamp, st->stamp, sizeof(h->stamp));
        h->type = st->type;
        h->start = now;
        ab_strlcpy(h->job, j->name, sizeof(h->job));
        if (j->xpk[0] && xpk_available()) ab_strlcpy(h->xpk, j->xpk, sizeof(h->xpk));   /* else it is stored plain */
        if (b->full) {
            ab_strlcpy(h->setstamp, st->stamp, sizeof(h->setstamp));
            h->nbak = 1;
        } else {
            ab_strlcpy(h->setstamp, b->phdr->setstamp, sizeof(h->setstamp));
            memcpy(h->bak, b->phdr->bak, sizeof(BakRef) * b->phdr->nbak);
            h->nbak = (UWORD)(b->phdr->nbak + 1);
        }
        b->self = (UWORD)(h->nbak - 1);
        ab_strlcpy(h->bak[b->self].stamp, st->stamp, AB_STAMPLEN);
        h->bak[b->self].type = st->type;
        h->nsrc = j->nsrc;
        for (i = 0; i < j->nsrc; i++) {
            SrcRef *s = &h->src[i];
            ab_strlcpy(s->spec, j->src[i], sizeof(s->spec));
            if (!plat_volinfo(j->src[i], s->volname, sizeof(s->volname), &s->dostype, &s->blocksize)) {
                s->volname[0] = 0; s->dostype = s->blocksize = 0;
            }
        }
    }

    {
        char dt[40];
        ab_datestr(&now, dt, sizeof(dt));
        rep_divider(rep);
        rep_msg(rep, RL_INFO, "=== %s backup of %s, %s ===", b->full ? "Full" : "Incremental", j->name, dt);
        if (mode == BK_AUTO && b->full == backup_full_due(j, &list, &clock)) say_why(j, &list, &clock, b->full, rep);
        else if (mode == BK_INCR && !list.n) rep_msg(rep, RL_INFO, "Full, because there is no backup yet");
        i = repo_clock(&list, &clock);
        if (i != CLK_OK) {
            char lt[40];
            ab_datestr(&clock, dt, sizeof(dt));
            if (i == CLK_UNSET) {
                rep_msg(rep, RL_WARN, "The clock is not set (it says %s): the date of this backup is wrong", dt);
            } else {
                ab_datestr(&list.b[list.n - 1].start, lt, sizeof(lt));
                rep_msg(rep, RL_WARN, "The clock says %s, but the last backup is from %s: check the clock", dt, lt);
            }
        }
    }

    if (!vw_init(&b->vw, jobdir, st->stamp, st->type, b->hdr->setstamp, j->xpk, j->splitmb)) {
        rep_msg(rep, RL_ERROR, "Out of memory");
        rc = RETURN_FAIL;
        goto out;
    }
    if (j->xpk[0] && !xpk_available())
        rep_msg(rep, RL_WARN, "xpkmaster.library is not available - backing up without compression");
    snprintf(tmp, AB_PATHLEN, "%s-%c.cat.tmp", st->stamp, st->type);
    ab_join(path, AB_PATHLEN, jobdir, tmp);
    if (!cat_create(&b->cat, path, b->hdr)) {
        rep_msg(rep, RL_ERROR, "Cannot create %s", path);
        goto out_vw;
    }
    sel_init(&b->sel, j, TRUE);
    if (!plat_fullpath(jobdir, b->jobcanon, sizeof(b->jobcanon))) b->jobcanon[0] = 0;

    /* How much there is to do.  A full backup counts it first.  For an
     * incremental one that would take nearly as long as the backup, so it
     * goes by the number of objects in the previous catalog. */
    rep_begin(rep);
    if (!b->full) {
        rep_total(rep, nprev);
    } else if (rep && (rep->progress || rep->bar)) {
        for (i = 0; i < j->nsrc && !b->fatal; i++) {
            BOOL below;
            ab_strlcpy(b->root, j->src[i], sizeof(b->root));
            if (!plat_fullpath(b->root, b->canon, sizeof(b->canon))) continue;
            if (sel_path(&b->sel, b->root, &below) == SEL_EXCLUDE && !below) continue;
            if (!count_dir(b, "")) { b->fatal = TRUE; rep_msg(rep, RL_ERROR, "Stopped"); }
        }
    }
    rep_run(rep, PRG_BACKUP);

    for (i = 0; i < j->nsrc && !b->fatal; i++) {
        PInfo pi;
        b->src = (UWORD)i;
        ab_strlcpy(b->root, j->src[i], sizeof(b->root));
        if (!plat_examine(b->root, &pi) || pi.type != REC_DIR || !plat_fullpath(b->root, b->canon, sizeof(b->canon))) {
            rep_msg(rep, RL_WARN, "The source %s is not available%s", b->root,
                    b->have_prev ? " - its previous backup is kept" : "");
            st->failed++;
            carry_prev(b, "");
            continue;
        }
        if (sel_path(&b->sel, b->root, NULL) == SEL_EXCLUDE) {
            BOOL below;
            sel_path(&b->sel, b->root, &below);
            if (!below) continue;
        }
        rep_msg(rep, RL_INFO, "Source %s", b->root);
        walk(b, "");
    }

    if (!b->fatal) {
        while (b->prev_ok) prev_next(b);           /* what was after the last object */
        gone_flush(b);
        if (b->gonelines > GONE_LINES)
            rep_msg(rep, RL_INFO, "Deleted since the last backup: %lu more, not listed", b->gonelines - GONE_LINES);
    }
    if (b->fatal) {
        cat_abort(&b->cat);
        plat_delete(path);
        vw_finish(&b->vw);
        rep_msg(rep, RL_ERROR, "The backup was not completed");
        goto out_vw;
    }
    if (!vw_finish(&b->vw) || !cat_finish(&b->cat)) {
        char t[100];
        plat_errtext(plat_ioerr(), t, sizeof(t));
        rep_msg(rep, RL_ERROR, "Writing to the destination failed (%s)", t);
        goto out_vw;
    }
    snprintf(tmp, AB_PATHLEN, "%s-%c.cat", st->stamp, st->type);
    {
        char *final = (char *)mem_alloc(AB_PATHLEN);
        BOOL ok = final != NULL;
        if (ok) { ab_join(final, AB_PATHLEN, jobdir, tmp); ok = plat_rename(path, final); mem_free(final); }
        if (!ok) { rep_msg(rep, RL_ERROR, "Cannot rename %s", path); goto out_vw; }
    }
    st->raw = b->vw.raw;
    st->stored = b->vw.stored;
    if (j->xpk[0] && xpk_available() && st->raw > st->stored) {
        ABQ a = st->raw, s;
        st->saved = s = st->raw - st->stored;
        while (a > 40000000UL) { a >>= 1; s >>= 1; }      /* no 64-bit division */
        st->savedpct = (ULONG)s * 100UL / (ULONG)a;
    }

    ab_join(path, AB_PATHLEN, jobdir, "Job");
    if (!job_save(j, path)) rep_msg(rep, RL_WARN, "Cannot save a copy of the job settings in %s", path);

    {
        char s1[32], s2[32];
        ab_sizestr(st->raw, s1, sizeof(s1));
        ab_sizestr(st->stored, s2, sizeof(s2));
        rep_msg(rep, RL_INFO, "Done: %lu files (%lu written, %lu unchanged), %lu directories, %lu links",
                st->files, st->written, st->unchanged, st->dirs, st->links);
        if (!b->full)
            rep_msg(rep, RL_INFO, "Since the last backup: %lu files and %lu directories deleted", st->gonefiles, st->gonedirs);
        if (st->dropped)
            rep_msg(rep, RL_INFO, "%lu files are still there but no longer selected for the backup", st->dropped);
        rep_msg(rep, RL_INFO, "Read %s, stored %s in %ld volume(s) as %s-%c", s1, s2, (LONG)b->vw.vol, st->stamp, st->type);
        if (st->saved) {
            ab_sizestr(st->saved, s1, sizeof(s1));
            rep_msg(rep, RL_INFO, "Compression (%s) saved %s, %lu%%", j->xpk, s1, st->savedpct);
        } else if (j->xpk[0] && st->raw && xpk_available()) {
            rep_msg(rep, RL_INFO, "Compression (%s) saved nothing", j->xpk);
        }
        if (st->failed) rep_msg(rep, RL_INFO, "%lu object(s) could not be read (see above)", st->failed);
        rep_finish(rep);
    }
    if (b->full && j->keepfull) repo_prune(jobdir, j->keepfull, rep);
    rc = (rep && rep->errors > err0) ? RETURN_ERROR : (st->failed || (rep && rep->warnings > warn0)) ? RETURN_WARN : RETURN_OK;

out_vw:
    vw_free(&b->vw);
out:
    if (b->have_prev) cat_close(&b->prev);
    if (listed) repo_free(&list);
    if (lock) { ab_join(path, AB_PATHLEN, jobdir, "Running"); plat_unlockfile(lock, path); }
    if (log) pf_close(log);
    if (rep) rep->log = oldlog;
    if (b->hdr) mem_free(b->hdr);
    if (b->phdr) mem_free(b->phdr);
    if (b->pr) mem_free(b->pr);
    if (b->r) mem_free(b->r);
    mem_free(b);
    mem_free(jobdir);
    return rc;
}

/* ---- the job's scripts ---------------------------------------------- */

/* The command line with %j (the job's name, in quotes), %t (Full,
 * Incremental or Auto) and %r (OK, WARN, ERROR, STOPPED; empty before the
 * backup) filled in; %% is a percent sign. */
static void script_line(const char *cmd, const Job *j, const char *type, const char *result, char *out, ULONG size)
{
    ULONG k = 0;
    for (; *cmd && k + 1 < size; cmd++) {
        const char *put = NULL;
        char one[2];
        if (*cmd == '%' && cmd[1]) {
            char q[40];
            cmd++;
            switch (*cmd) {
            case 'j': case 'J': snprintf(q, sizeof(q), "\"%s\"", j->name); put = q; break;
            case 't': case 'T': put = type; break;
            case 'r': case 'R': put = result; break;
            case '%': put = "%"; break;
            default: one[0] = '%'; one[1] = 0; put = one; cmd--; break;
            }
            for (; *put && k + 1 < size; put++) out[k++] = *put;
            continue;
        }
        out[k++] = *cmd;
    }
    out[k] = 0;
}

#define SCRIPT_LINES 40     /* of a script's output, into the log */

/* Run one script; its output and return code go to the report and the job log. */
static LONG run_script(const Job *j, const char *what, const char *cmd, const char *type, const char *result, Report *rep)
{
    char *line = (char *)mem_alloc(AB_PATHLEN * 2);
    const char *outp = plat_script_out();
    LONG rc;
    if (!line) { rep_msg(rep, RL_ERROR, "Out of memory"); return RETURN_FAIL; }
    script_line(cmd, j, type, result, line, AB_PATHLEN * 2);
    rep_msg(rep, RL_INFO, "Script %s the job: %s", what, line);
    rc = plat_run_command(line, outp);
    {
        PFile *f = pf_open(outp, PF_READ);
        if (f) {
            char buf[512], text[160];
            LONG n, k = 0, lines = 0, i;
            BOOL more = FALSE;
            while ((n = pf_read(f, buf, sizeof(buf))) > 0) {
                for (i = 0; i < n; i++) {
                    char c = buf[i];
                    if (c == '\n' || k + 1 >= (LONG)sizeof(text)) {
                        text[k] = 0;
                        if (lines < SCRIPT_LINES) rep_msg(rep, RL_INFO, "  %s", text);
                        else more = TRUE;
                        lines++;
                        k = 0;
                        if (c == '\n') continue;
                    }
                    if (c != '\r') text[k++] = c;
                }
            }
            if (k) { text[k] = 0; if (lines < SCRIPT_LINES) rep_msg(rep, RL_INFO, "  %s", text); else more = TRUE; }
            if (more) rep_msg(rep, RL_INFO, "  (%ld more lines)", lines - SCRIPT_LINES + (k ? 1 : 0));
            pf_close(f);
        }
        plat_delete(outp);
    }
    if (rc < 0) rep_msg(rep, RL_ERROR, "The script %s the job could not be started", what);
    else if (rc >= RETURN_ERROR) rep_msg(rep, RL_ERROR, "The script %s the job failed (return code %ld)", what, rc);
    else if (rc >= RETURN_WARN) rep_msg(rep, RL_WARN, "The script %s the job returned %ld", what, rc);
    mem_free(line);
    return rc < 0 ? RETURN_FAIL : rc;
}

/* The job log for the scripts, if the destination is there. */
static PFile *script_log(const Job *j, Report *rep, PFile **old)
{
    char *p = (char *)mem_alloc(AB_PATHLEN * 2);
    PFile *log = NULL;
    *old = rep ? rep->log : NULL;
    if (!p || !rep) { if (p) mem_free(p); return NULL; }
    job_dir(j, p, AB_PATHLEN);
    if (plat_exists(j->dest)) plat_mkdir(p);         /* the first backup's scripts get logged too */
    if (plat_exists(p)) {
        ab_join(p + AB_PATHLEN, AB_PATHLEN, p, "AmiBackup.log");
        log = pf_open(p + AB_PATHLEN, PF_APPEND);
        if (log) rep->log = log;
    }
    mem_free(p);
    return log;
}

static void script_log_end(Report *rep, PFile *log, PFile *old)
{
    if (log) pf_close(log);
    if (rep) rep->log = old;
}

LONG job_run(const Job *j, LONG mode, Report *rep, BackupStats *st)
{
    BackupStats dummy;
    LONG rc = RETURN_OK;
    PFile *log, *old;
    const char *type = mode == BK_FULL ? "Full" : mode == BK_INCR ? "Incremental" : "Auto";
    BOOL ran = FALSE, warned = FALSE;
    if (!st) st = &dummy;
    memset(st, 0, sizeof(*st));
    if (rep) rep->stopped = FALSE;
    if (rep && j->titlebar) { rep->bar = TRUE; plat_bar_begin(); }
    if (j->before[0]) {
        LONG src;
        log = script_log(j, rep, &old);
        rep_divider(rep);
        if (rep) rep->divided = TRUE;                 /* the backup below belongs to it */
        src = run_script(j, "before", j->before, type, "", rep);
        if (src >= RETURN_ERROR) rep_msg(rep, RL_ERROR, "The backup of %s was not made", j->name);
        script_log_end(rep, log, old);
        if (src >= RETURN_ERROR) rc = RETURN_ERROR;
        else if (src >= RETURN_WARN) warned = TRUE;
    }
    if (rc == RETURN_OK && !(rep && rep->stopped)) {
        rc = backup_run(j, mode, rep, st);
        ran = TRUE;
        if (warned && rc == RETURN_OK) rc = RETURN_WARN;
    }
    if (j->after[0] && ((ran && !(rep && rep->stopped) && rc <= RETURN_WARN) || j->afteralways)) {
        const char *result = rep && rep->stopped ? "STOPPED" : rc == RETURN_OK ? "OK" : rc == RETURN_WARN ? "WARN" : "ERROR";
        LONG arc;
        if (ran && st->type) type = st->type == 'F' ? "Full" : "Incremental";
        log = script_log(j, rep, &old);
        arc = run_script(j, "after", j->after, type, result, rep);
        script_log_end(rep, log, old);
        if (arc >= RETURN_ERROR && rc < RETURN_ERROR) rc = RETURN_ERROR;
        else if (arc >= RETURN_WARN && rc < RETURN_WARN) rc = RETURN_WARN;
    }
    if (rep) rep->divided = FALSE;
    if (rep && rep->bar) { plat_bar_end(); rep->bar = FALSE; }
    return rc;
}

/*
 * restore.c - restoring a snapshot, listing its contents, verifying it.
 */
#include "ab.h"

static BOOL open_snapshot(const char *jobdir, const char *stamp, Catalog *c, CatHdr *h, Report *rep)
{
    BakList l;
    LONG i;
    char path[AB_PATHLEN];
    if (!repo_list(jobdir, &l, FALSE)) { rep_msg(rep, RL_ERROR, "Cannot read %s", jobdir); return FALSE; }
    i = stamp ? repo_find_stamp(&l, stamp) : l.n - 1;
    if (i < 0) {
        rep_msg(rep, RL_ERROR, stamp ? "There is no backup %s in %s" : "There is no backup in %s%s",
                stamp ? stamp : jobdir, stamp ? jobdir : "");
        repo_free(&l);
        return FALSE;
    }
    repo_catpath(jobdir, &l.b[i], path, sizeof(path));
    repo_free(&l);
    if (!cat_open(c, path, h)) { rep_msg(rep, RL_ERROR, "Cannot read the catalog %s", path); return FALSE; }
    return TRUE;
}

void restore_srcpath(const CatHdr *h, const CatRec *r, char *buf, ULONG size)
{
    ab_join(buf, size, r->src < h->nsrc ? h->src[r->src].spec : "", r->path);
}

/* Where a record goes. */
static void dest_path(const RestoreOpts *o, const CatHdr *h, const CatRec *r, char *buf, ULONG size)
{
    if (!o->to) { restore_srcpath(h, r, buf, size); return; }
    ab_strlcpy(buf, o->to, size);
    if (h->nsrc > 1) {
        char label[256], *p;
        ab_strlcpy(label, r->src < h->nsrc ? h->src[r->src].spec : "", sizeof(label));
        for (p = label; *p; p++) if (*p == '/') *p = '_';
        p = label + strlen(label);
        while (p > label && p[-1] == ':') *--p = 0;
        for (p = label; *p; p++) if (*p == ':') *p = '_';
        if (!label[0]) snprintf(label, sizeof(label), "Source%ld", (LONG)r->src + 1);
        ab_join(buf, size, buf, label);
    }
    ab_join(buf, size, buf, r->path);
}

static BOOL selected(const Select *s, const CatHdr *h, const CatRec *r)
{
    char full[AB_PATHLEN];
    BOOL below;
    restore_srcpath(h, r, full, sizeof(full));
    return sel_path(s, full, &below) == SEL_INCLUDE;
}

static BOOL old_ffs(ULONG dostype) { return (dostype & 0xFFFFFF00UL) == 0x444F5300UL && (dostype & 0xFF) <= 5; }

/* Create every directory of path's parent chain. */
static BOOL make_parents(const char *path)
{
    char p[AB_PATHLEN];
    ULONG i, l;
    ab_strlcpy(p, path, sizeof(p));
    l = strlen(p);
    while (l && p[l - 1] != '/' && p[l - 1] != ':') l--;
    if (!l || p[l - 1] == ':') return TRUE;
    p[l - 1] = 0;
    if (plat_exists(p)) return TRUE;
    for (i = 0; p[i]; i++) {
        if (p[i] == '/' && i && p[i - 1] != ':') {
            p[i] = 0;
            plat_mkdir(p);
            p[i] = '/';
        }
    }
    return plat_mkdir(p);
}

typedef struct DirMeta {
    struct DirMeta *up;
    char   path[AB_PATHLEN];
    ULONG  prot;
    ABDate date;
    UWORD  uid, gid;
    char   comment[AB_COMMENTLEN];
} DirMeta;

typedef struct Link {
    struct Link *next;
    UBYTE type;
    UWORD src;
    ULONG prot;
    ABDate date;
    char *path, *target;
} Link;

static BOOL under(const char *path, const char *dir)
{
    ULONG l = strlen(dir);
    return !ab_strnicmp(path, dir, l) && (path[l] == '/' || (l && dir[l - 1] == ':'));
}

static void pop_dirs(DirMeta **top, const char *path)
{
    while (*top && (!path || !under(path, (*top)->path))) {
        DirMeta *d = *top;
        plat_setmeta(d->path, d->prot, d->comment, &d->date, d->uid, d->gid);
        *top = d->up;
        mem_free(d);
    }
}

static BOOL copy_file(const char *from, const char *to)
{
    PFile *a = pf_open(from, PF_READ), *b;
    UBYTE *buf;
    LONG n;
    BOOL ok = TRUE;
    if (!a) return FALSE;
    b = pf_open(to, PF_WRITE);
    buf = (UBYTE *)mem_alloc(16384);
    if (!b || !buf) { pf_close(a); if (b) pf_close(b); if (buf) mem_free(buf); return FALSE; }
    while ((n = pf_read(a, buf, 16384)) > 0)
        if (pf_write(b, buf, n) != n) { ok = FALSE; break; }
    if (n < 0) ok = FALSE;
    pf_close(a); pf_close(b); mem_free(buf);
    return ok;
}

/* ---- OW_EXACT: deleting what the backup does not have ------------------ */
typedef struct {
    const RestoreOpts *o;
    const CatHdr *h;
    Report  *rep;
    RestoreStats *st;
    Select   sel;                      /* selected for this restore        */
    Job      job;                      /* the settings saved with the backups */
    Select   jobsel;                   /* what the job backs up            */
    Catalog  c;                        /* read alongside, like in backup.c */
    CatRec  *r;
    BOOL     more, fatal;
    UWORD    src;
    char     root[AB_PATHLEN];         /* where the source goes            */
    char     canon[AB_PATHLEN];
    char     keep[2][AB_PATHLEN];      /* the backups, the job settings    */
    ULONG    failed, inuse;
} Exact;

static BOOL ex_seek(Exact *x, const char *path)
{
    while (x->more) {
        LONG c = ab_reccmp(x->r->src, x->r->path, x->src, path), n;
        if (c >= 0) return c == 0;
        n = cat_next(&x->c, x->r);
        x->more = n > 0;
        if (n < 0) { x->fatal = TRUE; rep_msg(x->rep, RL_ERROR, "The catalog is damaged"); }
    }
    return FALSE;
}

/* Delete one object; FALSE if it is still there. */
static BOOL ex_delete(Exact *x, const char *full, BOOL dir)
{
    if (x->o->check_only) {
        rep_msg(x->rep, RL_INFO, "Would delete: %s%s", full, dir ? " (directory)" : "");
    } else if (plat_delete(full)) {
        rep_msg(x->rep, RL_INFO, "Deleted: %s%s", full, dir ? " (directory)" : "");
    } else {
        char t[100];
        LONG e = plat_ioerr();
        plat_errtext(e, t, sizeof(t));
        rep_msg(x->rep, RL_ERROR, "Cannot delete %s (%s)", full, t);
        x->failed++;
        if (e == ABERR_IN_USE) x->inuse++;
        return FALSE;
    }
    if (dir) x->st->deldirs++; else x->st->delfiles++;
    return TRUE;
}

/* Go through the target directory rel.  Returns how many objects in it
 * stay.  Links are deleted, never followed. */
static ULONG ex_walk(Exact *x, const char *rel)
{
    DList d;
    ULONG kept = 0;
    LONG i, k, err;
    char *relchild = (char *)mem_alloc(AB_PATHLEN * 4 + sizeof(PInfo)), *full, *orig, *canon;
    PInfo *pi;
    if (!relchild) { x->fatal = TRUE; rep_msg(x->rep, RL_ERROR, "Out of memory"); return 1; }
    full = relchild + AB_PATHLEN;
    orig = full + AB_PATHLEN;
    canon = orig + AB_PATHLEN;
    pi = (PInfo *)(canon + AB_PATHLEN);
    memset(&d, 0, sizeof(d));
    ab_join(full, AB_PATHLEN, x->root, rel);
    err = plat_scandir(full, dlist_fn, &d);
    if (d.nomem) {
        x->fatal = TRUE;
        rep_msg(x->rep, RL_ERROR, "Out of memory reading the directory %s", full);
        kept = 1;
    } else if (err) {
        char t[100];
        plat_errtext(err, t, sizeof(t));
        rep_msg(x->rep, RL_WARN, "Cannot read the directory %s (%s) - nothing is deleted in it", full, t);
        kept = 1;
    } else {
        dlist_sort(&d);
        for (i = 0; i < d.n && !x->fatal; i++) {
            const DEnt *e = &d.e[i];
            BOOL there, below = FALSE, dir = e->type == REC_DIR, mine, holds = FALSE;
            if (rep_aborted(x->rep)) { x->fatal = TRUE; rep_msg(x->rep, RL_ERROR, "Stopped"); break; }
            ab_join(relchild, AB_PATHLEN, rel, e->name);
            if (!rel[0]) ab_strlcpy(relchild, e->name, AB_PATHLEN);
            ab_join(full, AB_PATHLEN, x->root, relchild);
            ab_join(orig, AB_PATHLEN, x->h->src[x->src].spec, relchild);
            ab_join(canon, AB_PATHLEN, x->canon, relchild);
            for (k = 0; k < 2; k++) {
                if (!x->keep[k][0]) continue;
                if (sel_covers(x->keep[k], canon)) break;
                if (dir && sel_covers(canon, x->keep[k])) holds = TRUE;
            }
            if (k < 2) { kept++; continue; }              /* the backups themselves */
            there = ex_seek(x, relchild);
            if (x->fatal) break;
            mine = sel_path(&x->sel, orig, &below) == SEL_INCLUDE;
            if (there) {
                UBYTE t = x->r->type;
                /* another kind of object in the place of this one? */
                BOOL clash = mine && (dir != (t == REC_DIR) || (t == REC_FILE && (e->type == REC_SOFTLINK || e->type == REC_HARDDIR)));
                if (!clash) {
                    if (dir) ex_walk(x, relchild);
                    kept++;
                    continue;
                }
            } else {
                /* not in the backup: because the job leaves it out? */
                BOOL jbelow = FALSE;
                memset(pi, 0, sizeof(*pi));
                ab_strlcpy(pi->name, e->name, sizeof(pi->name));
                pi->type = e->type; pi->size = e->size; pi->prot = e->prot; pi->date = e->date;
                if (sel_path(&x->jobsel, orig, &jbelow) == SEL_EXCLUDE) mine = FALSE;
                if (sel_filtered(&x->jobsel, orig, pi)) { kept++; continue; }
                if (!mine && !(dir && (below || jbelow))) { kept++; continue; }
            }
            if (dir && ex_walk(x, relchild)) { kept++; continue; }
            if (x->fatal) break;
            ab_join(full, AB_PATHLEN, x->root, relchild);
            if (!mine || holds || !ex_delete(x, full, dir)) kept++;
        }
    }
    dlist_free(&d);
    mem_free(relchild);
    return x->fatal ? 1 : kept;
}

/* The first part of an exact restore.  nrec: records of each source in the
 * catalog.  FALSE: it was stopped, or must not go on. */
static BOOL exact_delete(const RestoreOpts *o, const CatHdr *h, const ULONG *nrec, RestoreStats *st, ULONG *failed, ULONG *inuse, Report *rep)
{
    Exact *x = (Exact *)mem_alloc(sizeof(Exact));
    CatHdr *h2 = (CatHdr *)mem_alloc(sizeof(CatHdr));
    CatRec *r = (CatRec *)mem_alloc(sizeof(CatRec)), *top = (CatRec *)mem_alloc(sizeof(CatRec));
    char *p = (char *)mem_alloc(AB_PATHLEN);
    BOOL ok = FALSE;
    if (!x || !h2 || !r || !top || !p) { rep_msg(rep, RL_ERROR, "Out of memory"); goto out; }
    x->o = o; x->h = h; x->rep = rep; x->st = st; x->r = r;
    job_init(&x->job);
    ab_join(p, AB_PATHLEN, o->jobdir, "Job");
    if (!job_load(&x->job, p)) {
        rep_msg(rep, RL_ERROR, "Cannot read %s: without it there is no telling what the backup left out on purpose. Nothing was changed", p);
        goto out;
    }
    sel_init(&x->jobsel, &x->job, TRUE);
    sel_init(&x->sel, o->sel, o->sel ? o->sel_default : TRUE);
    if (!plat_fullpath(o->jobdir, x->keep[0], AB_PATHLEN)) x->keep[0][0] = 0;
    if (!plat_fullpath(plat_jobdir(), x->keep[1], AB_PATHLEN)) x->keep[1][0] = 0;
    if (!open_snapshot(o->jobdir, o->stamp, &x->c, h2, rep)) goto out;
    x->more = cat_next(&x->c, r) > 0;
    for (x->src = 0; x->src < h->nsrc && !x->fatal; x->src++) {
        top->src = x->src;                               /* the source itself */
        dest_path(o, h, top, x->root, sizeof(x->root));
        if (!plat_exists(x->root)) continue;             /* nothing there yet */
        if (!nrec[x->src]) {
            rep_msg(rep, RL_WARN, "The backup has nothing of %s (was it not available?) - nothing is deleted there", h->src[x->src].spec);
            continue;
        }
        if (!plat_fullpath(x->root, x->canon, sizeof(x->canon))) continue;
        if (x->keep[0][0] && sel_covers(x->keep[0], x->canon)) {
            rep_msg(rep, RL_ERROR, "%s is inside the directory of the backups", x->root);
            break;
        }
        ex_walk(x, "");
    }
    ok = x->src == h->nsrc && !x->fatal;
    cat_close(&x->c);
    *failed = x->failed;
    *inuse = x->inuse;
out:
    if (x) { job_free(&x->job); mem_free(x); }
    if (h2) mem_free(h2);
    if (r) mem_free(r);
    if (top) mem_free(top);
    if (p) mem_free(p);
    return ok;
}

/* Does the target touch the volume the system runs from? */
static BOOL on_system(const RestoreOpts *o, const CatHdr *h)
{
    char sys[AB_PATHLEN], p[AB_PATHLEN];
    CatRec *top;
    UWORD i;
    BOOL hit = FALSE;
    if (!plat_sysvolume(sys, sizeof(sys))) return FALSE;
    top = (CatRec *)mem_alloc(sizeof(CatRec));
    if (!top) return TRUE;
    for (i = 0; i < h->nsrc && !hit; i++) {
        top->src = i;
        if (o->to) ab_strlcpy(p, o->to, sizeof(p)); else dest_path(o, h, top, p, sizeof(p));
        if (plat_fullpath(p, p, sizeof(p))) hit = sel_covers(sys, p);
    }
    mem_free(top);
    return hit;
}

/* Has the file these contents already?  buf holds AB_CHUNK bytes. */
static BOOL same_contents(const char *path, const PInfo *ex, const CatRec *r, UBYTE *buf, Report *rep)
{
    PFile *f;
    ULONG crc = 0;
    LONG n;
    if (ex->type == REC_DIR || ex->size != r->size) return FALSE;
    if (!r->size) return TRUE;
    f = pf_open(path, PF_READ);
    if (!f) return FALSE;
    while ((n = pf_read(f, buf, (LONG)AB_CHUNK)) > 0) {
        crc = ab_crc32(crc, buf, (ULONG)n);
        if (rep_aborted(rep)) { n = -1; break; }         /* the caller's next check stops */
    }
    pf_close(f);
    return n == 0 && crc == r->crc;
}

static BOOL same_attrs(const PInfo *ex, const CatRec *r)
{
    return ex->prot == r->prot && !ab_datecmp(&ex->date, &r->date) && !strcmp(ex->comment, r->comment) &&
           ex->uid == r->uid && ex->gid == r->gid;
}

/* Beside path: the new version while it is being written. */
static void temp_beside(const char *path, char *buf, ULONG size)
{
    ULONG l = (ULONG)(ab_basename(path) - path);
    ab_strlcpy(buf, path, size);
    if (l < size) buf[l] = 0;
    if (l + 16 < size) strcpy(buf + l, "AmiBackup.new");
}

static LONG do_restore(const RestoreOpts *o, Report *rep)
{
    Catalog c;
    CatHdr *h;
    CatRec *r;
    VolReader vr;
    Select sel;
    DirMeta *dirs = NULL;
    Link *links = NULL, **ltail = &links;
    char *dest, *tmp;
    ULONG files = 0, ndirs = 0, nlinks = 0, skipped = 0, failed = 0, longnames = 0, total = 0;
    ABQ bytes = 0;
    ULONG maxname = 107, srcmax[AB_MAXSRC];
    LONG rc, pass;
    ULONG err0 = rep ? rep->errors : 0;
    BOOL exact = o->overwrite == OW_EXACT;
    ULONG same = 0, inuse = 0, nrec[AB_MAXSRC];
    UWORD *seenvol = NULL;                       /* exact: the last volume looked for, of each backup */
    RestoreStats dummy, *st = o->st ? o->st : &dummy;

    memset(st, 0, sizeof(*st));
    memset(nrec, 0, sizeof(nrec));
    h = (CatHdr *)mem_alloc(sizeof(CatHdr));
    r = (CatRec *)mem_alloc(sizeof(CatRec));
    dest = (char *)mem_alloc(AB_PATHLEN * 2);
    if (exact) seenvol = (UWORD *)mem_alloc(sizeof(UWORD) * AB_MAXBAK);
    if (!h || !r || !dest || (exact && !seenvol)) { rep_msg(rep, RL_ERROR, "Out of memory"); rc = RETURN_FAIL; goto out0; }
    tmp = dest + AB_PATHLEN;
    if (!vr_init(&vr, o->jobdir)) { rep_msg(rep, RL_ERROR, "Out of memory"); rc = RETURN_FAIL; goto out0; }
    sel_init(&sel, o->sel, o->sel ? o->sel_default : TRUE);

    rep_begin(rep);
    for (pass = 0; pass < 2; pass++) {
        LONG n;
        if (!open_snapshot(o->jobdir, o->stamp, &c, h, rep)) { rc = RETURN_ERROR; goto out; }
        if (pass == 0) {
            char dt[40], vn[AB_NAMELEN];
            ULONG dt2 = 0, bs;
            ab_datestr(&h->start, dt, sizeof(dt));
            rep_msg(rep, RL_INFO, "%s backup %s of %s (%s), %s%s", h->type == 'F' ? "Full" : "Incremental", h->stamp, h->job, dt,
                    h->xpk[0] ? "packed with XPK " : "not packed", h->xpk);
            for (n = 0; n < h->nsrc; n++)
                srcmax[n] = (!o->to && plat_volinfo(h->src[n].spec, vn, sizeof(vn), &dt2, &bs) && old_ffs(dt2)) ? 30 : 107;
            if (o->to) {
                if (!(exact && o->check_only) && !plat_mkdir(o->to)) { rep_msg(rep, RL_ERROR, "Cannot create %s", o->to); cat_close(&c); rc = RETURN_ERROR; goto out; }
                if (plat_volinfo(o->to, vn, sizeof(vn), &dt2, &bs) && old_ffs(dt2)) maxname = 30;
            }
        }
        while ((n = cat_next(&c, r)) > 0) {
            if (rep_aborted(rep)) { rep_msg(rep, RL_ERROR, "Stopped"); cat_close(&c); rc = RETURN_ERROR; goto out; }
            if (pass == 0 && r->src < h->nsrc) nrec[r->src]++;
            if (!selected(&sel, h, r)) continue;
            if (pass == 0) {
                if (exact && r->type == REC_FILE && r->bref != BREF_NONE &&
                    (r->bref >= h->nbak || seenvol[r->bref] != (UWORD)(r->vol + 1))) {
                    if (!vr_havevol(&vr, h, r->bref, r->vol)) {
                        rep_msg(rep, RL_ERROR, "An archive volume of this backup is missing (needed for %s). Nothing was changed", r->path);
                        cat_close(&c); rc = RETURN_ERROR; goto out;
                    }
                    seenvol[r->bref] = (UWORD)(r->vol + 1);
                }
                ULONG ml = (!o->to && r->src < h->nsrc) ? srcmax[r->src] : maxname;
                total++;
                rep_count(rep, r->path, r->type == REC_FILE, r->type == REC_FILE ? r->size : 0);
                if (strlen(ab_basename(r->path)) > ml) {
                    if (longnames < 20) rep_msg(rep, RL_WARN, "Name too long for the target filesystem: %s", r->path);
                    longnames++;
                }
                continue;
            }
            dest_path(o, h, r, dest, AB_PATHLEN);
            pop_dirs(&dirs, dest);
            if (strlen(ab_basename(dest)) > ((!o->to && r->src < h->nsrc) ? srcmax[r->src] : maxname)) {
                skipped++;
                rep_end(rep, RP_SKIP, r->type == REC_FILE ? r->size : 0);
                continue;
            }
            make_parents(dest);
            if (r->type == REC_DIR) {
                DirMeta *d = (DirMeta *)mem_alloc(sizeof(DirMeta));
                rep_end(rep, RP_OTHER, 0);
                if (!plat_mkdir(dest)) {
                    char t[100];
                    plat_errtext(plat_ioerr(), t, sizeof(t));
                    rep_msg(rep, RL_ERROR, "Cannot create the directory %s (%s)", dest, t);
                    failed++;
                    if (d) mem_free(d);
                    continue;
                }
                ndirs++;
                if (d) {
                    ab_strlcpy(d->path, dest, sizeof(d->path));
                    d->prot = r->prot; d->date = r->date; d->uid = r->uid; d->gid = r->gid;
                    ab_strlcpy(d->comment, r->comment, sizeof(d->comment));
                    d->up = dirs;
                    dirs = d;
                }
                continue;
            }
            if (r->type != REC_FILE) {
                Link *l = (Link *)mem_alloc(sizeof(Link));
                rep_end(rep, RP_OTHER, 0);
                if (!l || !(l->path = ab_strdup(dest)) || !(l->target = ab_strdup(r->link))) {
                    rep_msg(rep, RL_ERROR, "Out of memory");
                    rc = RETURN_FAIL;
                    cat_close(&c);
                    goto out;
                }
                l->type = r->type; l->src = r->src; l->prot = r->prot; l->date = r->date;
                *ltail = l; ltail = &l->next;
                continue;
            }
            /* a file */
            {
                PInfo ex;
                PFile *f;
                LONG e = VR_OK, err = 0;
                BOOL there = plat_examine(dest, &ex), viatmp = exact && there;
                if (viatmp) {
                    rep_file(rep, dest, r->size);
                    if (same_contents(dest, &ex, r, vr.out, rep)) {
                        if (!same_attrs(&ex, r)) plat_setmeta(dest, r->prot, r->comment, &r->date, r->uid, r->gid);
                        same++;
                        rep_end(rep, RP_SKIP, r->size);
                        continue;
                    }
                    if (rep && rep->stopped) {
                        rep_msg(rep, RL_ERROR, "Stopped");
                        cat_close(&c); rc = RETURN_ERROR; goto out;
                    }
                    temp_beside(dest, tmp, AB_PATHLEN);
                } else if (there) {
                    if (o->overwrite == OW_NEVER || (o->overwrite == OW_OLDER && ab_datecmp(&ex.date, &r->date) >= 0)) {
                        rep_msg(rep, RL_DEBUG, "Exists, not replaced: %s", dest);
                        skipped++;
                        rep_end(rep, RP_SKIP, r->size);
                        continue;
                    }
                    plat_setprot(dest, 0);
                }
            again:
                rep_file(rep, dest, r->size);
                f = pf_open(viatmp ? tmp : dest, PF_WRITE);
                if (!f) {
                    char t[100];
                    plat_errtext(plat_ioerr(), t, sizeof(t));
                    rep_msg(rep, RL_ERROR, "Cannot create %s (%s)", dest, t);
                    if (plat_ioerr() == ABERR_IN_USE) inuse++;
                    failed++;
                    rep_end(rep, RP_OTHER, r->size);
                    continue;
                }
                if (r->bref != BREF_NONE) e = vr_extract(&vr, h, r, f, rep);
                if (e == VR_WRITE) err = plat_ioerr();
                pf_close(f);
                if (viatmp && e != VR_OK) {                              /* the old one stays */
                    plat_delete(tmp);
                    if (e == VR_WRITE && err == ABERR_DISK_FULL && plat_delete(dest)) {
                        viatmp = FALSE;                                  /* no room for both */
                        goto again;
                    }
                    if (e != VR_STOPPED) {
                        rep_msg(rep, RL_ERROR, "%s: %s - not replaced", dest, vr_errtext(e));
                        failed++;
                        rep_end(rep, RP_OTHER, r->size);
                        continue;
                    }
                    rep_msg(rep, RL_ERROR, "Stopped");
                    cat_close(&c); rc = RETURN_ERROR; goto out;
                }
                if (viatmp) {
                    BOOL gone = plat_delete(dest);
                    if (!gone || !plat_rename(tmp, dest)) {
                        char t[100];
                        err = plat_ioerr();
                        plat_errtext(err, t, sizeof(t));
                        if (gone) rep_msg(rep, RL_ERROR, "Cannot rename %s to %s (%s)", tmp, dest, t);
                        else { rep_msg(rep, RL_ERROR, "Cannot replace %s (%s)", dest, t); plat_delete(tmp); }
                        if (err == ABERR_IN_USE) inuse++;
                        failed++;
                        rep_end(rep, RP_OTHER, r->size);
                        continue;
                    }
                }
                if (e == VR_STOPPED) {                                   /* no half files */
                    plat_delete(dest);
                    rep_msg(rep, RL_ERROR, "Stopped");
                    cat_close(&c); rc = RETURN_ERROR; goto out;
                }
                if (e != VR_OK) {
                    rep_msg(rep, RL_ERROR, "%s: %s", dest, vr_errtext(e));
                    failed++;
                    if (e != VR_CRC) { plat_delete(dest); rep_end(rep, RP_OTHER, r->size); continue; }
                }
                if (r->flags & RECF_INCOMPLETE)
                    rep_msg(rep, RL_WARN, "%s was incomplete when it was backed up", dest);
                plat_setmeta(dest, r->prot, r->comment, &r->date, r->uid, r->gid);
                files++;
                rep_end(rep, RP_DONE, r->size);
                bytes += r->size;
            }
        }
        cat_close(&c);
        if (n < 0) { rep_msg(rep, RL_ERROR, "The catalog is damaged"); rc = RETURN_ERROR; goto out; }
        if (pass == 0) {
            rep_msg(rep, RL_INFO, "%lu object(s) selected", total);
            if (longnames) rep_msg(rep, RL_WARN, "%lu name(s) are too long for the target filesystem and will be skipped", longnames);
            st->system = on_system(o, h);
            if (exact) {
                if (h->xpk[0] && !xpk_available()) {
                    rep_msg(rep, RL_ERROR, "The backup is XPK packed, but xpkmaster.library is not available. Nothing was changed");
                    rc = RETURN_ERROR; goto out;
                }
                if (!exact_delete(o, h, nrec, st, &failed, &inuse, rep)) { rc = RETURN_ERROR; goto out; }
                rep_msg(rep, RL_INFO, o->check_only ? "Not in the backup, would be deleted: %lu files, %lu directories"
                                                    : "Not in the backup, deleted: %lu files, %lu directories", st->delfiles, st->deldirs);
            }
            if (o->check_only) { rc = longnames ? RETURN_WARN : RETURN_OK; goto out; }
            rep_run(rep, PRG_RESTORE);
        }
    }
    pop_dirs(&dirs, NULL);

    /* links, now that their targets exist */
    while (links) {
        Link *l = links;
        BOOL ok;
        links = l->next;
        if (exact && plat_readlink(l->path, l->type, dest, AB_PATHLEN)) {      /* right already? */
            CatRec *t = r;
            if (l->type == REC_SOFTLINK) ok = !strcmp(dest, l->target);
            else {
                t->src = l->src;
                ab_strlcpy(t->path, l->target, sizeof(t->path));
                dest_path(o, h, t, tmp, AB_PATHLEN);
                ok = ab_stricmp(tmp, l->path) && plat_fullpath(tmp, tmp, AB_PATHLEN) && !ab_stricmp(dest, tmp);
            }
            if (ok) { same++; goto next; }
        }
        if (l->type == REC_SOFTLINK) {
            ok = plat_makelink(l->path, l->target, TRUE);
            if (!ok && plat_ioerr() == ABERR_EXISTS) {
                if (o->overwrite < OW_ALWAYS) { skipped++; goto next; }
                plat_delete(l->path);
                ok = plat_makelink(l->path, l->target, TRUE);
            }
        } else {
            CatRec t;
            memset(&t, 0, sizeof(t));
            t.src = l->src;
            ab_strlcpy(t.path, l->target, sizeof(t.path));
            dest_path(o, h, &t, tmp, AB_PATHLEN);
            ok = plat_makelink(l->path, tmp, FALSE);
            if (!ok && plat_ioerr() == ABERR_EXISTS) {
                if (o->overwrite < OW_ALWAYS) { skipped++; goto next; }
                plat_delete(l->path);
                ok = plat_makelink(l->path, tmp, FALSE);
            }
            if (!ok && l->type == REC_HARDFILE && copy_file(tmp, l->path)) {
                rep_msg(rep, RL_INFO, "Hard link %s restored as a copy of %s", l->path, tmp);
                plat_setmeta(l->path, l->prot, "", &l->date, 0, 0);
                ok = TRUE;
            }
        }
        if (ok) nlinks++;
        else { rep_msg(rep, RL_ERROR, "Cannot make the link %s -> %s", l->path, l->target); failed++; }
    next:
        mem_free(l->path); mem_free(l->target); mem_free(l);
    }
    {
        char s[32];
        ab_sizestr(bytes, s, sizeof(s));
        rep_msg(rep, RL_INFO, "Restored %lu files (%s), %lu directories, %lu links; %lu skipped, %lu failed",
                files, s, ndirs, nlinks, skipped, failed);
        if (exact) rep_msg(rep, RL_INFO, "%lu files and links were right already; %lu files and %lu directories deleted", same, st->delfiles, st->deldirs);
        if (inuse) rep_msg(rep, RL_ERROR, "%lu object(s) were in use. Close all programs (or start without the Startup-Sequence) and restore again", inuse);
        rep_finish(rep);
    }
    rc = failed || (rep && rep->errors > err0) ? RETURN_ERROR : skipped ? RETURN_WARN : RETURN_OK;
out:
    pop_dirs(&dirs, NULL);
    while (links) { Link *l = links; links = l->next; mem_free(l->path); mem_free(l->target); mem_free(l); }
    vr_free(&vr);
out0:
    if (seenvol) mem_free(seenvol);
    if (h) mem_free(h);
    if (r) mem_free(r);
    if (dest) mem_free(dest);
    return rc;
}

/* ---- listing --------------------------------------------------------- */
static void protstr(ULONG p, char *s)
{
    static const char hi[] = "hspa", lo[] = "rwed";
    LONG i;
    for (i = 0; i < 4; i++) s[i] = (p & (0x80UL >> i)) ? hi[i] : '-';
    for (i = 0; i < 4; i++) s[4 + i] = (p & (0x08UL >> i)) ? '-' : lo[i];
    s[8] = 0;
}

LONG restore_list(const char *jobdir, const char *stamp, const char *pattern, Report *rep)
{
    Catalog c;
    CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
    CatRec *r = (CatRec *)mem_alloc(sizeof(CatRec));
    char full[AB_PATHLEN], dt[40], ps[10], sz[16];
    LONG n, shown = 0, rc = RETURN_OK;
    if (!h || !r) { if (h) mem_free(h); if (r) mem_free(r); return RETURN_FAIL; }
    if (!open_snapshot(jobdir, stamp, &c, h, rep)) { mem_free(h); mem_free(r); return RETURN_ERROR; }
    while ((n = cat_next(&c, r)) > 0) {
        if (rep_aborted(rep)) break;
        restore_srcpath(h, r, full, sizeof(full));
        if (pattern && pattern[0]) {
            BOOL hit;
            if (pat_is_wild(pattern)) hit = pat_match(pattern, full) || pat_match(pattern, ab_basename(full));
            else {
                ULONG l = strlen(pattern);
                hit = !ab_strnicmp(full, pattern, l) && (!full[l] || full[l] == '/' || pattern[l - 1] == ':');
            }
            if (!hit) continue;
        }
        ab_datestr(&r->date, dt, sizeof(dt));
        dt[16] = 0;
        protstr(r->prot, ps);
        if (r->type == REC_DIR) ab_strlcpy(sz, "<dir>", sizeof(sz));
        else if (r->type != REC_FILE) ab_strlcpy(sz, "<link>", sizeof(sz));
        else snprintf(sz, sizeof(sz), "%lu", r->size);
        rep_msg(rep, RL_INFO, "%10s %s %s %s%s%s%s", sz, dt, ps, full,
                r->link[0] ? " -> " : "", r->link, (r->flags & RECF_INCOMPLETE) ? "  (incomplete)" : "");
        shown++;
    }
    if (n < 0) { rep_msg(rep, RL_ERROR, "The catalog is damaged"); rc = RETURN_ERROR; }
    else rep_msg(rep, RL_INFO, "%ld object(s)", shown);
    cat_close(&c);
    mem_free(h); mem_free(r);
    return rc;
}

/* ---- verify -------------------------------------------------------- */
static LONG do_verify(const char *jobdir, const char *stamp, Report *rep)
{
    Catalog c;
    CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
    CatRec *r = (CatRec *)mem_alloc(sizeof(CatRec));
    VolReader vr;
    char full[AB_PATHLEN];
    LONG n, rc = RETURN_OK;
    ULONG checked = 0, bad = 0;
    ABQ bytes = 0;
    if (!h || !r || !vr_init(&vr, jobdir)) {
        if (h) mem_free(h);
        if (r) mem_free(r);
        return RETURN_FAIL;
    }
    if (!open_snapshot(jobdir, stamp, &c, h, rep)) { vr_free(&vr); mem_free(h); mem_free(r); return RETURN_ERROR; }
    rep_msg(rep, RL_INFO, "Verifying %s-%c", h->stamp, h->type);
    rep_begin(rep);                                  /* the total first */
    while (cat_next(&c, r) > 0) {
        if (rep_aborted(rep)) break;                 /* and again below */
        if (r->type == REC_FILE && r->bref != BREF_NONE) rep_count(rep, r->path, TRUE, r->size);
    }
    cat_close(&c);
    if (!open_snapshot(jobdir, stamp, &c, h, rep)) { vr_free(&vr); mem_free(h); mem_free(r); return RETURN_ERROR; }
    rep_run(rep, PRG_VERIFY);
    while ((n = cat_next(&c, r)) > 0) {
        LONG e;
        if (r->type != REC_FILE || r->bref == BREF_NONE) continue;
        if (rep_aborted(rep)) { rep_msg(rep, RL_ERROR, "Stopped"); rc = RETURN_ERROR; break; }
        restore_srcpath(h, r, full, sizeof(full));
        rep_file(rep, full, r->size);
        e = vr_extract(&vr, h, r, NULL, rep);
        if (e == VR_STOPPED) { rep_msg(rep, RL_ERROR, "Stopped"); rc = RETURN_ERROR; break; }
        checked++;
        bytes += r->size;
        rep_end(rep, RP_DONE, r->size);
        if (e != VR_OK) { rep_msg(rep, RL_ERROR, "%s: %s", full, vr_errtext(e)); bad++; }
    }
    if (n < 0) { rep_msg(rep, RL_ERROR, "The catalog is damaged"); rc = RETURN_ERROR; }
    cat_close(&c);
    {
        char s[32];
        ab_sizestr(bytes, s, sizeof(s));
        rep_msg(rep, RL_INFO, "%lu files (%s) checked, %lu bad", checked, s, bad);
        if (n == 0) rep_finish(rep);
    }
    if (bad) rc = RETURN_ERROR;
    vr_free(&vr);
    mem_free(h); mem_free(r);
    return rc;
}

/* the same, written to the job log too */
LONG restore_run(const RestoreOpts *o, Report *rep)
{
    char what[AB_PATHLEN + 80];
    BOOL opened;
    LONG rc;
    snprintf(what, sizeof(what), "%s of %s, backup %s, to %s", o->check_only ? "Restore check" : "Restore",
             ab_basename(o->jobdir), o->stamp ? o->stamp : "newest", o->to ? o->to : "the original places");
    if (o->overwrite == OW_EXACT) ab_strlcpy(what + strlen(what), ", exact copy", sizeof(what) - strlen(what));
    opened = joblog_begin(o->jobdir, rep, what);
    rc = do_restore(o, rep);
    joblog_end(rep, opened);
    return rc;
}

LONG restore_verify(const char *jobdir, const char *stamp, Report *rep)
{
    char what[80];
    BOOL opened;
    LONG rc;
    snprintf(what, sizeof(what), "Verify of %s, %s", ab_basename(jobdir), stamp ? stamp : "all backups");
    opened = joblog_begin(jobdir, rep, what);
    rc = do_verify(jobdir, stamp, rep);
    joblog_end(rep, opened);
    return rc;
}

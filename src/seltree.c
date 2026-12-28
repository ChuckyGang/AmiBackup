/*
 * seltree.c - the selection tree.
 *
 * One window, one list: the mounted volumes (or, for a restore, the
 * sources of the backup), opened in place into directories and files.
 * Every line has a check box:
 *
 *   [x]  taken, with everything below it
 *   [ ]  left out
 *   [-]  partly: something below it is set differently
 *
 * A click on the box takes or leaves the entry with everything below it;
 * a click on the +/- box (or a double click on the name) opens or closes
 * a directory.  Keys: cursor up/down (with Shift: a page), right opens,
 * left closes or goes to the parent, Space ticks, Return opens.
 *
 * The job behind it stays Source/Include/Exclude (docs/FORMAT.md 6):
 * ticking something no source covers makes it a source, unticking a
 * source drops it, inside a source the smallest set of rules that gives
 * the boxes shown is kept.  Entries the job's filters skip (skip list,
 * size) are drawn grey with the reason; ticking one
 * gives it an Include rule of its own, which overrides the filters.
 *
 * seltree_pick() is the same tree with directories only and no boxes:
 * the window's own directory requester (asl.library's left old lines in
 * its list on a tall screen).
 *
 * The list is drawn here (GadTools' listview has a single text colour);
 * the scroller and the buttons are GadTools gadgets.
 */
#ifdef AMIBACKUP_HOST
#include "amiga_compat.h"
#endif
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <libraries/gadtools.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include "gt_compat.h"

#include "ab.h"
#include "seltree.h"
#include "gadwin.h"
#include "version.h"
#include "locale_support.h"

#define TN_OPEN     0x01
#define TN_LOADED   0x02
#define TN_MISSING  0x04          /* a source that is not there */
#define TN_REASONED 0x08          /* reason worked out           */

#define R_INDIR     0xFE          /* grey because its directory is */

#define ST_OFF  0
#define ST_ON   1
#define ST_PART 2

typedef struct TNode {
    struct TNode *parent, *child, *next;
    char  *name;                  /* a root: its full path         */
    const char *note;             /* a root: "DH1:", "not mounted" */
    ULONG  size;
    UBYTE  type, flags, reason, depth;
    UWORD  src;                   /* restore: the catalog source   */
} TNode;

enum { TID_SCROLL = 400, TID_INFO, TID_COLLAPSE, TID_ALL, TID_NONE, TID_CANCEL, TID_DONE, TID_PATH, TID_NEW };
enum { NID_NAME = 450, NID_OK, NID_CANCEL };

typedef struct {
    const TreeEnv *env;
    struct Window *w;
    struct Gadget *gl, *g_scroll, *g_info, *g_path;
    BOOL           pick;                    /* seltree_pick()            */
    const char    *title;
    LONG           synced;                  /* row the path field shows  */
    UWORD         *pen;
    UWORD          bx, by, bw, bh;          /* the bevel box             */
    UWORD          lx, ly, lw, rowh, nvis;  /* the rows inside it        */
    UWORD          legend_y;
    WORD           win_w, win_h;            /* the size it is laid out for */
    TNode         *roots;
    TNode        **rows;
    LONG           nrows, maxrows, top, cur;
    Job           *job;
    BOOL           restore;
    BOOL          *def_include;
    const char    *catpath;
    const CatHdr  *hdr;
    Select         sel;
    ULONG          lsec, lmic;
    LONG           lrow;
    char           info[160];
    char           notes[AB_MAXSRC + 64][40];
    LONG           nnotes;
    char           path[AB_PATHLEN], path2[AB_PATHLEN];
} Tree;

/* ------------------------------------------------------------------ */
/* nodes                                                               */
/* ------------------------------------------------------------------ */
static TNode *node_new(TNode *parent, const char *name, UBYTE type, ULONG size)
{
    TNode *n = (TNode *)mem_alloc(sizeof(TNode));
    if (!n) return NULL;
    memset(n, 0, sizeof(*n));
    n->name = ab_strdup(name);
    if (!n->name) { mem_free(n); return NULL; }
    n->parent = parent;
    n->type = type;
    n->size = size;
    n->depth = parent ? (UBYTE)(parent->depth + 1) : 0;
    return n;
}

static void node_free_list(TNode *n)
{
    while (n) {
        TNode *next = n->next;
        node_free_list(n->child);
        mem_free(n->name);
        mem_free(n);
        n = next;
    }
}

static BOOL node_isdir(const TNode *n) { return !n->parent || n->type == REC_DIR; }

static void node_path(const TNode *n, char *buf, ULONG size)
{
    if (!n->parent) { ab_strlcpy(buf, n->name, size); return; }
    node_path(n->parent, buf, size);
    ab_join(buf, size, buf, n->name);
}

/* path below the root ("" for the root itself) */
static void node_rel(const TNode *n, char *buf, ULONG size)
{
    if (!n->parent) { buf[0] = 0; return; }
    node_rel(n->parent, buf, size);
    if (buf[0]) ab_join(buf, size, buf, n->name);
    else ab_strlcpy(buf, n->name, size);
}

static const TNode *node_root(const TNode *n)
{
    while (n->parent) n = n->parent;
    return n;
}

static BOOL node_before(const TNode *a, const TNode *b)
{
    BOOL ad = node_isdir(a), bd = node_isdir(b);
    if (ad != bd) return ad;
    return ab_pathcmp(a->name, b->name) < 0;
}

/* sort a sibling chain: directories first, then by name */
static TNode *sort_chain(TNode *first)
{
    LONG n = 0, i, k, gap = 1;
    TNode *x, **v;
    for (x = first; x; x = x->next) n++;
    if (n < 2) return first;
    v = (TNode **)mem_alloc(sizeof(TNode *) * (ULONG)n);
    if (!v) return first;
    for (i = 0, x = first; x; x = x->next) v[i++] = x;
    while (gap < n / 3) gap = gap * 3 + 1;
    for (; gap > 0; gap /= 3)
        for (i = gap; i < n; i++) {
            TNode *t = v[i];
            for (k = i; k >= gap && node_before(t, v[k - gap]); k -= gap) v[k] = v[k - gap];
            v[k] = t;
        }
    for (i = 0; i < n - 1; i++) v[i]->next = v[i + 1];
    v[n - 1]->next = NULL;
    x = v[0];
    mem_free(v);
    return x;
}

typedef struct { TNode *parent, *last; BOOL dirs_only; } Adder;

static void add_child(Adder *a, const char *name, UBYTE type, ULONG size)
{
    TNode *c;
    if (a->dirs_only && type != REC_DIR) return;
    c = node_new(a->parent, name, type, size);
    if (!c) return;
    if (a->last) a->last->next = c; else a->parent->child = c;
    a->last = c;
}

static BOOL dir_fn(void *ud, const PInfo *pi)
{
    add_child((Adder *)ud, pi->name, pi->type, pi->size);
    return TRUE;
}

static void load_catalog(Tree *t, TNode *n, Adder *a)
{
    Catalog c;
    CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
    CatRec *r = (CatRec *)mem_alloc(sizeof(CatRec));
    UWORD src = node_root(n)->src;
    ULONG rl;
    node_rel(n, t->path2, sizeof(t->path2));
    rl = strlen(t->path2);
    if (h && r && cat_open(&c, t->catpath, h)) {
        while (cat_next(&c, r) > 0) {
            const char *p = r->path;
            if (r->src != src) continue;
            if (rl) {
                if (ab_strnicmp(p, t->path2, rl) || p[rl] != '/') continue;
                p += rl + 1;
            }
            if (!*p || ab_strchr(p, '/')) continue;
            add_child(a, p, r->type, r->size);
        }
        cat_close(&c);
    }
    if (h) mem_free(h);
    if (r) mem_free(r);
}

static void node_load(Tree *t, TNode *n)
{
    Adder a;
    if (n->flags & TN_LOADED) return;
    n->flags |= TN_LOADED;
    if (n->flags & TN_MISSING) return;
    a.parent = n; a.last = NULL; a.dirs_only = t->pick;
    plat_quiet(TRUE);
    if (t->restore) load_catalog(t, n, &a);
    else {
        node_path(n, t->path2, sizeof(t->path2));
        plat_scandir(t->path2, dir_fn, &a);
    }
    plat_quiet(FALSE);
    n->child = sort_chain(n->child);
}

/* ------------------------------------------------------------------ */
/* the rows on show                                                    */
/* ------------------------------------------------------------------ */
static void add_row(Tree *t, TNode *n)
{
    if (t->nrows == t->maxrows) {
        LONG nm = t->maxrows ? t->maxrows * 2 : 256;
        TNode **v = (TNode **)mem_alloc(sizeof(TNode *) * (ULONG)nm);
        if (!v) return;
        if (t->rows) { memcpy(v, t->rows, sizeof(TNode *) * (ULONG)t->nrows); mem_free(t->rows); }
        t->rows = v; t->maxrows = nm;
    }
    t->rows[t->nrows++] = n;
}

static void flatten(Tree *t, TNode *n)
{
    for (; n; n = n->next) {
        add_row(t, n);
        if (n->flags & TN_OPEN) flatten(t, n->child);
    }
}

static void rebuild(Tree *t)
{
    t->nrows = 0;
    flatten(t, t->roots);
    if (t->cur >= t->nrows) t->cur = t->nrows - 1;
    if (t->cur < 0 && t->nrows) t->cur = 0;
}

/* ------------------------------------------------------------------ */
/* what a path's box shows                                             */
/* ------------------------------------------------------------------ */
static LONG src_of(Tree *t, const char *p)
{
    LONG i, best = -1;
    ULONG bl = 0;
    if (t->restore) return -2;
    for (i = 0; i < t->job->nsrc; i++)
        if (sel_covers(t->job->src[i], p) && strlen(t->job->src[i]) >= bl) { best = i; bl = strlen(t->job->src[i]); }
    return best;
}

static BOOL has_rule(Tree *t, const char *p, BOOL include)
{
    LONG r = job_find_rule(t->job, p);
    return r >= 0 && t->job->rules[r].include == include;
}

/* the filter that skips this node itself (cached), ignoring rules */
static UBYTE own_reason(Tree *t, TNode *n)
{
    if (!(n->flags & TN_REASONED)) {
        n->flags |= TN_REASONED;
        n->reason = SKIP_NONE;
        if (!t->restore && n->parent) {
            PInfo pi;
            Select s;
            memset(&pi, 0, sizeof(pi));
            ab_strlcpy(pi.name, n->name, sizeof(pi.name));
            pi.type = n->type;
            pi.size = n->size;
            sel_init(&s, t->job, TRUE);
            node_path(n, t->path2, sizeof(t->path2));
            n->reason = (UBYTE)sel_filter_reason(&s, t->path2, &pi);
        }
    }
    return n->reason;
}

/* why the node is grey: 0, a SKIP_ value, or R_INDIR */
static UBYTE grey_reason(Tree *t, TNode *n)
{
    UBYTE r;
    if (t->restore || t->pick || !n->parent) return 0;
    r = own_reason(t, n);
    if (r) {
        node_path(n, t->path2, sizeof(t->path2));
        if (!has_rule(t, t->path2, TRUE)) return r;
    }
    return grey_reason(t, n->parent) ? R_INDIR : 0;
}

static LONG state(Tree *t, const char *p)
{
    LONG dec, i;
    ULONG pl = strlen(p);
    if (src_of(t, p) == -1) {                     /* outside every source */
        for (i = 0; i < t->job->nsrc; i++)
            if (sel_covers(p, t->job->src[i])) return ST_PART;
        return ST_OFF;
    }
    dec = sel_path(&t->sel, p, NULL);
    for (i = 0; i < t->job->nrules; i++) {
        const Rule *r = &t->job->rules[i];
        if ((LONG)r->include != (dec == SEL_INCLUDE) && strlen(r->path) > pl && sel_covers(p, r->path))
            return ST_PART;
    }
    return dec == SEL_INCLUDE ? ST_ON : ST_OFF;
}

/* ------------------------------------------------------------------ */
/* ticking                                                             */
/* ------------------------------------------------------------------ */
static void remove_rules_below(Job *j, const char *p, BOOL itself)
{
    LONG i;
    for (i = (LONG)j->nrules - 1; i >= 0; i--) {
        const char *r = j->rules[i].path;
        if (sel_covers(p, r) && (itself || ab_stricmp(r, p))) job_remove_rule(j, j->rules[i].path);
    }
}

static void remove_source(Job *j, LONG i)
{
    remove_rules_below(j, j->src[i], TRUE);
    memmove(j->src[i], j->src[i + 1], sizeof(j->src[0]) * (ULONG)(j->nsrc - i - 1));
    j->nsrc--;
}

static void tell(Tree *t, const char *body)
{
    struct EasyStruct es;
    es.es_StructSize   = sizeof(es);
    es.es_Flags        = 0;
    es.es_Title        = (UBYTE *)AMIBACKUP_VERTITLE;
    es.es_TextFormat   = (UBYTE *)body;
    es.es_GadgetFormat = (UBYTE *)GS(MSG_OK);
    EasyRequestArgs(t->w, &es, NULL, NULL);
}

static void set_on(Tree *t, TNode *n, BOOL on)
{
    Job *j = t->job;
    char *p = t->path;
    LONG s, i;
    BOOL filtered;
    node_path(n, p, sizeof(t->path));
    s = src_of(t, p);
    if (s == -1) {                                /* outside every source */
        for (i = (LONG)j->nsrc - 1; i >= 0; i--)
            if (sel_covers(p, j->src[i])) remove_source(j, i);
        remove_rules_below(j, p, TRUE);
        if (on) {
            if (j->nsrc >= AB_MAXSRC) { tell(t, GS(MSG_TREE_TOOMANY)); return; }
            ab_strlcpy(j->src[j->nsrc++], p, sizeof(j->src[0]));
        }
        return;
    }
    remove_rules_below(j, p, FALSE);
    if (s >= 0 && !ab_stricmp(j->src[s], p)) {   /* the source itself */
        job_remove_rule(j, p);
        if (!on) remove_source(j, s);
        return;
    }
    job_remove_rule(j, p);
    filtered = !t->restore && n->parent && own_reason(t, n) != SKIP_NONE;
    if (filtered) {
        if (on) job_add_rule(j, p, TRUE);         /* keep it despite the filters */
    } else if ((sel_path(&t->sel, p, NULL) == SEL_INCLUDE) != on) {
        job_add_rule(j, p, on);
    }
}

static void toggle(Tree *t, TNode *n)
{
    UBYTE g = grey_reason(t, n);
    LONG st;
    if (g == R_INDIR) { tell(t, GS(MSG_TREE_INDIR)); return; }
    node_path(n, t->path, sizeof(t->path));
    st = g ? ST_OFF : state(t, t->path);
    set_on(t, n, st != ST_ON);
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */
static void update_info(Tree *t)
{
    if (t->pick) return;
    if (t->restore)
        snprintf(t->info, sizeof(t->info), GS(*t->def_include ? MSG_RESTORE_MARKED_ALL : MSG_RESTORE_MARKED), (LONG)t->job->nrules);
    else
        snprintf(t->info, sizeof(t->info), GS(MSG_TREE_SUMMARY), (LONG)t->job->nsrc, (LONG)t->job->nrules);
    if (t->g_info) {
        struct TagItem tg[2];
        tg[0].ti_Tag = GTTX_Text; tg[0].ti_Data = (IPTR)t->info;
        tg[1].ti_Tag = TAG_DONE;  tg[1].ti_Data = 0;
        GT_SetGadgetAttrsA(t->g_info, t->w, NULL, tg);
    }
}

static void update_scroller(Tree *t)
{
    struct TagItem tg[4];
    tg[0].ti_Tag = GTSC_Top;     tg[0].ti_Data = (ULONG)t->top;
    tg[1].ti_Tag = GTSC_Total;   tg[1].ti_Data = (ULONG)t->nrows;
    tg[2].ti_Tag = GTSC_Visible; tg[2].ti_Data = t->nvis;
    tg[3].ti_Tag = TAG_DONE;     tg[3].ti_Data = 0;
    GT_SetGadgetAttrsA(t->g_scroll, t->w, NULL, tg);
}

static void frame(struct RastPort *rp, LONG x0, LONG y0, LONG x1, LONG y1)
{
    Move(rp, x0, y0); Draw(rp, x1, y0); Draw(rp, x1, y1); Draw(rp, x0, y1); Draw(rp, x0, y0);
}

static void bevel(Tree *t)
{
    struct RastPort *rp = t->w->RPort;
    LONG x0 = t->bx, y0 = t->by, x1 = t->bx + t->bw - 1, y1 = t->by + t->bh - 1;
    SetAPen(rp, t->pen[SHADOWPEN]);
    Move(rp, x0, y1); Draw(rp, x0, y0); Draw(rp, x1 - 1, y0);
    Move(rp, x0 + 1, y1 - 1); Draw(rp, x0 + 1, y0 + 1);
    SetAPen(rp, t->pen[SHINEPEN]);
    Move(rp, x1, y0); Draw(rp, x1, y1); Draw(rp, x0 + 1, y1);
    Move(rp, x1 - 1, y0 + 1); Draw(rp, x1 - 1, y1 - 1);
    y0 = t->ly + t->nvis * t->rowh;                       /* below the last whole row */
    if (y0 <= y1 - 2) RectFill(rp, t->lx, y0, t->lx + t->lw - 1, y1 - 2);
}

static UWORD textw(Tree *t, const char *s) { return (UWORD)TextLength(t->w->RPort, (CONST_STRPTR)s, strlen(s)); }

/* x positions of a row's parts */
static void row_geom(Tree *t, const TNode *n, LONG *ex, LONG *cx, LONG *nx)
{
    *ex = t->lx + 2 + (LONG)n->depth * t->rowh;
    *cx = *ex + t->rowh;
    *nx = t->pick ? *cx + 2 : *cx + t->rowh + 6;
}

static void draw_row(Tree *t, LONG vis)
{
    struct RastPort *rp = t->w->RPort;
    LONG i = t->top + vis, y = t->ly + vis * t->rowh, ex, cx, nx, rx = t->lx + t->lw - 3;
    LONG ty, bs, st;
    UWORD bg, fg;
    UBYTE grey;
    TNode *n;
    char right[64];
    ULONG len;

    bg = t->pen[SHINEPEN];
    if (i >= t->nrows) {
        SetAPen(rp, bg);
        RectFill(rp, t->lx, y, t->lx + t->lw - 1, y + t->rowh - 1);
        return;
    }
    n = t->rows[i];
    if (i == t->cur) bg = t->pen[FILLPEN];
    SetAPen(rp, bg);
    RectFill(rp, t->lx, y, t->lx + t->lw - 1, y + t->rowh - 1);
    grey = grey_reason(t, n);
    fg = grey ? t->pen[BACKGROUNDPEN] : i == t->cur ? t->pen[FILLTEXTPEN] : t->pen[TEXTPEN];
    if (grey && i == t->cur) fg = t->pen[SHINEPEN];
    row_geom(t, n, &ex, &cx, &nx);
    ty = y + (t->rowh - t->env->fh) / 2 + t->env->baseline;
    SetDrMd(rp, JAM1);

    /* +/- box */
    bs = t->rowh - 5;
    if (node_isdir(n) && !(n->flags & TN_MISSING) && ex + bs < rx) {
        LONG bx = ex + 1, by = y + 2, mid = by + bs / 2;
        SetAPen(rp, t->pen[TEXTPEN]);
        frame(rp, bx, by, bx + bs, by + bs);
        Move(rp, bx + 2, mid); Draw(rp, bx + bs - 2, mid);
        if (!(n->flags & TN_OPEN) && !((n->flags & TN_LOADED) && !n->child)) {
            Move(rp, bx + bs / 2, by + 2); Draw(rp, bx + bs / 2, by + bs - 2);
        }
    }

    /* check box */
    node_path(n, t->path, sizeof(t->path));
    st = grey || t->pick ? ST_OFF : state(t, t->path);
    if (!t->pick && cx + t->rowh < rx) {
        LONG x0 = cx, y0 = y + 1, x1 = cx + t->rowh, y1 = y + t->rowh - 2;
        SetAPen(rp, t->pen[SHINEPEN]);
        RectFill(rp, x0 + 1, y0 + 1, x1 - 1, y1 - 1);
        SetAPen(rp, grey ? t->pen[BACKGROUNDPEN] : t->pen[TEXTPEN]);
        frame(rp, x0, y0, x1, y1);
        if (st == ST_ON) {
            LONG k;
            SetAPen(rp, t->pen[TEXTPEN]);
            for (k = 0; k < 2; k++) {
                Move(rp, x0 + 2 + k, y0 + (y1 - y0) / 2);
                Draw(rp, x0 + (x1 - x0) / 3 + 1 + k, y1 - 2);
                Draw(rp, x1 - 3 + k, y0 + 2);
            }
        } else if (st == ST_PART) {
            SetAPen(rp, t->pen[FILLPEN]);
            RectFill(rp, x0 + 3, y0 + 3, x1 - 3, y1 - 3);
        }
    }

    /* right column: why grey, a root's note, a file's size */
    right[0] = 0;
    if (grey == R_INDIR) ab_strlcpy(right, GS(MSG_SKIP_INDIR), sizeof(right));
    else if (grey == SKIP_PATTERN) ab_strlcpy(right, GS(MSG_SKIP_PATTERN), sizeof(right));
    else if (grey == SKIP_SIZE) { char s[24]; ab_sizestr((ABQ)n->size, s, sizeof(s)); snprintf(right, sizeof(right), GS(MSG_SKIP_SIZE), s); }
    else if (!n->parent && n->note) ab_strlcpy(right, n->note, sizeof(right));
    else if (!node_isdir(n) && n->type == REC_FILE) ab_sizestr((ABQ)n->size, right, sizeof(right));
    else if (n->type == REC_SOFTLINK || n->type == REC_HARDFILE || n->type == REC_HARDDIR) ab_strlcpy(right, GS(MSG_TREE_LINK), sizeof(right));
    SetAPen(rp, fg);
    if (right[0]) {
        LONG w = textw(t, right);
        if (rx - w > nx + 40) {
            Move(rp, rx - w, ty);
            Text(rp, (CONST_STRPTR)right, strlen(right));
            rx -= w + 12;
        }
    }
    /* the name, cut to fit */
    len = strlen(n->name);
    while (len && nx + TextLength(rp, (CONST_STRPTR)n->name, len) > rx) len--;
    if (len) {
        Move(rp, nx, ty);
        Text(rp, (CONST_STRPTR)n->name, len);
    }
}

static void draw_list(Tree *t)
{
    LONG v;
    for (v = 0; v < t->nvis; v++) draw_row(t, v);
}

static void draw_legend(Tree *t)
{
    struct RastPort *rp = t->w->RPort;
    const char *s = GS(t->pick ? MSG_PICK_LEGEND : t->restore ? MSG_TREE_LEGEND_RESTORE : MSG_TREE_LEGEND);
    ULONG len = strlen(s);
    LONG max = t->w->Width - t->w->BorderRight - t->bx - 4;
    while (len && TextLength(rp, (CONST_STRPTR)s, len) > max) len--;
    SetAPen(rp, t->pen[TEXTPEN]);
    SetDrMd(rp, JAM1);
    Move(rp, t->bx, t->legend_y + t->env->baseline);
    Text(rp, (CONST_STRPTR)s, len);
}

static void clamp_top(Tree *t)
{
    if (t->top > t->nrows - t->nvis) t->top = t->nrows - t->nvis;
    if (t->top < 0) t->top = 0;
}

static void show_cur(Tree *t)
{
    if (t->cur < t->top) t->top = t->cur;
    if (t->cur >= t->top + t->nvis) t->top = t->cur - t->nvis + 1;
    clamp_top(t);
}

static void refresh(Tree *t, BOOL rows_changed)
{
    if (rows_changed) rebuild(t);
    clamp_top(t);
    draw_list(t);
    update_scroller(t);
    update_info(t);
}

/* ------------------------------------------------------------------ */
/* opening and closing                                                 */
/* ------------------------------------------------------------------ */
static void open_node(Tree *t, TNode *n, BOOL open)
{
    if (!node_isdir(n) || (n->flags & TN_MISSING)) return;
    if (open) { node_load(t, n); n->flags |= TN_OPEN; }
    else n->flags &= (UBYTE)~TN_OPEN;
}

static void collapse_all(TNode *n)
{
    for (; n; n = n->next) { n->flags &= (UBYTE)~TN_OPEN; collapse_all(n->child); }
}

static LONG row_of(Tree *t, const TNode *n)
{
    LONG i;
    for (i = 0; i < t->nrows; i++) if (t->rows[i] == n) return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* the roots                                                           */
/* ------------------------------------------------------------------ */
static const char *keep_note(Tree *t, const char *s)
{
    if (t->nnotes >= (LONG)(sizeof(t->notes) / sizeof(t->notes[0]))) return NULL;
    ab_strlcpy(t->notes[t->nnotes], s, sizeof(t->notes[0]));
    return t->notes[t->nnotes++];
}

static void add_root(Tree *t, const char *name, const char *note, UBYTE flags, UWORD src)
{
    TNode *n = node_new(NULL, name, REC_DIR, 0), **pp;
    if (!n) return;
    n->note = note ? keep_note(t, note) : NULL;
    n->flags = flags;
    n->src = src;
    for (pp = &t->roots; *pp; pp = &(*pp)->next) ;
    *pp = n;
}

static void job_roots(Tree *t)
{
    char (*names)[64] = mem_alloc(64 * 64);
    char (*devs)[32] = mem_alloc(32 * 64);
    LONG n = 0, i, k;
    if (names && devs) n = plat_volumes(names, devs, 64);
    /* volumes, by name */
    for (i = 1; i < n; i++)
        for (k = i; k > 0 && ab_stricmp(names[k - 1], names[k]) > 0; k--) {
            char a[64], b[32];
            memcpy(a, names[k], 64); memcpy(names[k], names[k - 1], 64); memcpy(names[k - 1], a, 64);
            memcpy(b, devs[k], 32); memcpy(devs[k], devs[k - 1], 32); memcpy(devs[k - 1], b, 32);
        }
    for (i = 0; i < n; i++) add_root(t, names[i], devs[i][0] ? devs[i] : NULL, 0, 0);
    /* sources no volume shows (a device name, or not mounted) */
    plat_quiet(TRUE);
    for (i = 0; i < t->job->nsrc; i++) {
        const char *s = t->job->src[i];
        BOOL covered = FALSE;
        for (k = 0; k < n; k++) if (sel_covers(names[k], s)) covered = TRUE;
        if (!plat_exists(s)) add_root(t, s, GS(covered ? MSG_TREE_NOTFOUND : MSG_TREE_NOTMOUNTED), TN_MISSING | TN_LOADED, 0);
        else if (!covered) add_root(t, s, NULL, 0, 0);
    }
    plat_quiet(FALSE);
    if (names) mem_free(names);
    if (devs) mem_free(devs);
}

/* open what leads to the job's sources and rules, so they show */
static void open_to(Tree *t, const char *target)
{
    TNode *n = t->roots;
    while (n) {
        node_path(n, t->path, sizeof(t->path));
        if (!ab_stricmp(t->path, target)) return;
        if (sel_covers(t->path, target) && node_isdir(n) && !(n->flags & TN_MISSING)) {
            open_node(t, n, TRUE);
            n = n->child;
        } else {
            n = n->next;
        }
    }
}

/* ------------------------------------------------------------------ */
/* the window                                                          */
/* ------------------------------------------------------------------ */
static struct Gadget *mkgad(struct Gadget *prev, struct NewGadget *ng, ULONG kind, const char *label, UWORD id,
                            ULONG t1, IPTR d1, ULONG t2, IPTR d2, ULONG t3, IPTR d3)
{
    struct TagItem tg[4];
    tg[0].ti_Tag = t1 ? t1 : TAG_IGNORE; tg[0].ti_Data = d1;
    tg[1].ti_Tag = t2 ? t2 : TAG_IGNORE; tg[1].ti_Data = d2;
    tg[2].ti_Tag = t3 ? t3 : TAG_IGNORE; tg[2].ti_Data = d3;
    tg[3].ti_Tag = TAG_DONE; tg[3].ti_Data = 0;
    ng->ng_GadgetText = (UBYTE *)label;
    ng->ng_GadgetID = id;
    ng->ng_Flags = label ? PLACETEXT_IN : 0;
    return prev ? CreateGadgetA(kind, prev, ng, tg) : NULL;
}

static void click(Tree *t, WORD mx, WORD my, ULONG sec, ULONG mic)
{
    LONG vis, i, ex, cx, nx;
    TNode *n;
    if (mx < t->lx || mx >= t->lx + t->lw || my < t->ly || my >= t->ly + t->nvis * t->rowh) return;
    vis = (my - t->ly) / t->rowh;
    i = t->top + vis;
    if (i >= t->nrows) return;
    n = t->rows[i];
    row_geom(t, n, &ex, &cx, &nx);
    if (mx >= ex && mx < cx) {                            /* +/- */
        open_node(t, n, !(n->flags & TN_OPEN));
        t->cur = i;
        refresh(t, TRUE);
        t->lrow = -1;
        return;
    }
    if (!t->pick && mx >= cx && mx < cx + t->rowh + 4) { /* box */
        t->cur = i;
        toggle(t, n);
        refresh(t, FALSE);
        t->lrow = -1;
        return;
    }
    if (t->lrow == i && DoubleClick(t->lsec, t->lmic, sec, mic)) {
        if (node_isdir(n)) { open_node(t, n, !(n->flags & TN_OPEN)); refresh(t, TRUE); }
        else if (!t->pick) { toggle(t, n); refresh(t, FALSE); }
        t->lrow = -1;
        return;
    }
    t->cur = i;
    t->lrow = i; t->lsec = sec; t->lmic = mic;
    draw_list(t);
}

static void key(Tree *t, UWORD raw, UWORD qual)
{
    TNode *n = t->cur >= 0 && t->cur < t->nrows ? t->rows[t->cur] : NULL;
    BOOL shift = (qual & 0x0003) != 0;
    switch (raw) {
    case 0x4C: t->cur -= shift ? t->nvis - 1 : 1; if (t->cur < 0) t->cur = 0; break;      /* up */
    case 0x4D: t->cur += shift ? t->nvis - 1 : 1; if (t->cur >= t->nrows) t->cur = t->nrows - 1; break;
    case 0x4E:                                                                           /* right */
        if (n && node_isdir(n)) {
            if (!(n->flags & TN_OPEN)) { open_node(t, n, TRUE); rebuild(t); }
            else if (n->child) t->cur++;
        }
        break;
    case 0x4F:                                                                           /* left */
        if (n && (n->flags & TN_OPEN)) { open_node(t, n, FALSE); rebuild(t); }
        else if (n && n->parent) { LONG r = row_of(t, n->parent); if (r >= 0) t->cur = r; }
        break;
    case 0x7A: t->top -= 3; clamp_top(t); refresh(t, FALSE); return;                     /* wheel */
    case 0x7B: t->top += 3; clamp_top(t); refresh(t, FALSE); return;
    default: return;
    }
    show_cur(t);
    refresh(t, FALSE);
}

static void vkey(Tree *t, UWORD c)
{
    TNode *n = t->cur >= 0 && t->cur < t->nrows ? t->rows[t->cur] : NULL;
    if (!n) return;
    if (c == ' ' && !t->pick) { toggle(t, n); refresh(t, FALSE); }
    else if (c == 13) { open_node(t, n, !(n->flags & TN_OPEN)); refresh(t, TRUE); }
}

/* ------------------------------------------------------------------ */
/* picking a directory                                                 */
/* ------------------------------------------------------------------ */
static const char *gad_text(struct Gadget *g) { return (const char *)((struct StringInfo *)g->SpecialInfo)->Buffer; }

static void set_path_field(Tree *t, const char *p)
{
    struct TagItem tg[2];
    tg[0].ti_Tag = GTST_String; tg[0].ti_Data = (IPTR)p;
    tg[1].ti_Tag = TAG_DONE;    tg[1].ti_Data = 0;
    GT_SetGadgetAttrsA(t->g_path, t->w, NULL, tg);
}

/* the path field follows the row under the cursor */
static void pick_sync(Tree *t)
{
    if (t->cur == t->synced || t->cur < 0 || t->cur >= t->nrows) return;
    t->synced = t->cur;
    node_path(t->rows[t->cur], t->path2, sizeof(t->path2));
    set_path_field(t, t->path2);
}

/* a small window asking for a name; FALSE on Cancel */
static BOOL ask_name(Tree *t, const char *title, char *out, ULONG size)
{
    const TreeEnv *e = t->env;
    struct Gadget *gl = NULL, *prev, *g_name;
    struct NewGadget ng;
    struct Window *w;
    UWORD pad = 4, ww = 360, iw = ww - e->bor_l - e->bor_r, bh = e->fh + 4, lbl, y, wh;
    BOOL done = FALSE, ok = FALSE;
    lbl = (UWORD)(TextLength(t->w->RPort, (CONST_STRPTR)GS(MSG_PICK_NAME), strlen(GS(MSG_PICK_NAME))) + 8);
    if (!CreateContext(&gl)) return FALSE;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = e->vi;
    ng.ng_TextAttr = e->scr->Font;
    y = e->bor_t + pad;
    ng.ng_LeftEdge = e->bor_l + pad + lbl; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad - lbl; ng.ng_Height = e->fh + 6;
    {
        struct TagItem tg[3];
        tg[0].ti_Tag = GTST_String;   tg[0].ti_Data = (IPTR)"";
        tg[1].ti_Tag = GTST_MaxChars; tg[1].ti_Data = 100;
        tg[2].ti_Tag = TAG_DONE;      tg[2].ti_Data = 0;
        ng.ng_GadgetText = (UBYTE *)GS(MSG_PICK_NAME); ng.ng_GadgetID = NID_NAME; ng.ng_Flags = PLACETEXT_LEFT;
        prev = g_name = CreateGadgetA(STRING_KIND, gl, &ng, tg);
    }
    y += e->fh + 6 + pad;
    ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = 12 * e->cw;
    ng.ng_LeftEdge = e->bor_l + pad;
    prev = mkgad(prev, &ng, BUTTON_KIND, GS(MSG_OK), NID_OK, 0, 0, 0, 0, 0, 0);
    ng.ng_LeftEdge = ww - e->bor_r - pad - 12 * e->cw;
    prev = mkgad(prev, &ng, BUTTON_KIND, GS(MSG_BTN_CANCEL), NID_CANCEL, 0, 0, 0, 0, 0, 0);
    wh = (UWORD)(y + bh + pad + e->bor_b);
    if (!prev) { FreeGadgets(gl); return FALSE; }
    {
        struct TagItem wt[10];
        LONG k = 0;
        wt[k].ti_Tag = WA_Left;      wt[k++].ti_Data = (ULONG)((e->scr->Width - ww) / 2);
        wt[k].ti_Tag = WA_Top;       wt[k++].ti_Data = (ULONG)((e->scr->Height - wh) / 2);
        wt[k].ti_Tag = WA_Width;     wt[k++].ti_Data = ww;
        wt[k].ti_Tag = WA_Height;    wt[k++].ti_Data = wh;
        wt[k].ti_Tag = WA_Title;     wt[k++].ti_Data = (IPTR)title;
        wt[k].ti_Tag = WA_Gadgets;   wt[k++].ti_Data = (IPTR)gl;
        wt[k].ti_Tag = WA_PubScreen; wt[k++].ti_Data = (IPTR)e->scr;
        wt[k].ti_Tag = WA_IDCMP;     wt[k++].ti_Data = IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_REFRESHWINDOW;
        wt[k].ti_Tag = WA_Flags;     wt[k++].ti_Data = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
                                                       WFLG_ACTIVATE | WFLG_SMART_REFRESH;
        wt[k].ti_Tag = TAG_DONE;     wt[k].ti_Data = 0;
        w = OpenWindowTagList(NULL, wt);
    }
    if (!w) { FreeGadgets(gl); return FALSE; }
    GT_RefreshWindow(w, NULL);
    ActivateGadget(g_name, w, NULL);
    while (!done) {
        struct IntuiMessage *m;
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) done = TRUE;
            else if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); }
            else if (cls == IDCMP_GADGETUP) {
                if (gad->GadgetID == NID_CANCEL) done = TRUE;
                else {                                    /* OK, or Return in the field */
                    ab_strlcpy(out, gad_text(g_name), size);
                    ab_trim(out);
                    if (out[0]) ok = done = TRUE;
                }
            }
        }
    }
    CloseWindow(w);
    FreeGadgets(gl);
    return ok;
}

static void new_drawer(Tree *t)
{
    TNode *n = t->cur >= 0 && t->cur < t->nrows ? t->rows[t->cur] : NULL, *c;
    char name[104], title[AB_PATHLEN + 40];
    LONG r;
    if (!n || (n->flags & TN_MISSING)) { tell(t, GS(MSG_PICK_NODIR)); return; }
    node_path(n, t->path, sizeof(t->path));
    snprintf(title, sizeof(title), GS(MSG_PICK_NEWTITLE), t->path);
    if (!ask_name(t, title, name, sizeof(name))) return;
    if (ab_strchr(name, '/') || ab_strchr(name, ':')) { tell(t, GS(MSG_PICK_BADNAME)); return; }
    ab_join(t->path2, sizeof(t->path2), t->path, name);
    if (!plat_mkdir(t->path2)) {
        char msg[AB_PATHLEN + 60];
        snprintf(msg, sizeof(msg), GS(MSG_PICK_MKFAIL), t->path2);
        tell(t, msg);
        return;
    }
    /* read the directory again, open it, put the cursor on the new one */
    node_free_list(n->child);
    n->child = NULL;
    n->flags &= (UBYTE)~TN_LOADED;
    open_node(t, n, TRUE);
    rebuild(t);
    for (c = n->child; c; c = c->next)
        if (!ab_stricmp(c->name, name)) { r = row_of(t, c); if (r >= 0) t->cur = r; }
    show_cur(t);
    t->synced = -1;
    refresh(t, FALSE);
}

/* the buttons below the tree */
static const LONG job_btn[] = { MSG_TREE_COLLAPSE, MSG_TREE_UNCHECK, MSG_BTN_CANCEL, MSG_BTN_DONE };
static const UWORD job_id[] = { TID_COLLAPSE, TID_NONE, TID_CANCEL, TID_DONE };
static const LONG rst_btn[] = { MSG_TREE_COLLAPSE, MSG_BTN_ALL, MSG_BTN_NONE, MSG_BTN_CANCEL, MSG_BTN_DONE };
static const UWORD rst_id[] = { TID_COLLAPSE, TID_ALL, TID_NONE, TID_CANCEL, TID_DONE };
static const LONG pick_btn[] = { MSG_PICK_NEW, MSG_BTN_CANCEL, MSG_OK };
static const UWORD pick_id[] = { TID_NEW, TID_CANCEL, TID_DONE };

/* the sizes of the tree and the directory picker once the user changed them */
static WORD tree_w[2], tree_h[2];

#define TPAD 4
#define TSCROLLW 18

static LONG tree_btns(Tree *t, const LONG **bl, const UWORD **bid)
{
    *bl = t->pick ? pick_btn : t->restore ? rst_btn : job_btn;
    *bid = t->pick ? pick_id : t->restore ? rst_id : job_id;
    return t->pick ? 3 : t->restore ? 5 : 4;
}

/* the height inside the borders without the rows */
static WORD tree_fixed(Tree *t)
{
    WORD fh = t->env->fh;
    return (WORD)(TPAD + 4 + TPAD + (fh + 4) + TPAD + fh + TPAD + (fh + 4) + TPAD);
}

/* Make the gadgets for the window's present size, unless they are, and
 * draw everything; the rows get the height there is.  Returns swap_gads'
 * SEEN_ bits. */
static ULONG tree_fit(Tree *t)
{
    const TreeEnv *e = t->env;
    struct Window *w = t->w;
    struct Gadget *gl = NULL, *p, *scroll, *info = NULL, *path = NULL;
    struct NewGadget ng;
    const LONG *bl;
    const UWORD *bid;
    WORD iw, ih, x, y, cw, boxh, bw;
    LONG nb = tree_btns(t, &bl, &bid), i;
    BOOL cur_shown = t->cur >= t->top && t->cur < t->top + t->nvis;
    ULONG seen;

    if (w->Width == t->win_w && w->Height == t->win_h) return 0;
    t->win_w = w->Width; t->win_h = w->Height;
    iw = (WORD)(w->Width - w->BorderLeft - w->BorderRight);
    ih = (WORD)(w->Height - w->BorderTop - w->BorderBottom);
    boxh = (WORD)(ih - tree_fixed(t) + 4);
    if (boxh < t->rowh + 4) boxh = (WORD)(t->rowh + 4);
    x = (WORD)(w->BorderLeft + TPAD);
    y = (WORD)(w->BorderTop + TPAD);
    cw = (WORD)(iw - 2 * TPAD);
    if (t->g_path) ab_strlcpy(t->path, gad_text(t->g_path), sizeof(t->path));     /* what was typed so far */

    p = CreateContext(&gl);
    if (!p) return 0;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = e->vi;
    ng.ng_TextAttr = e->scr->Font;
    ng.ng_LeftEdge = x + cw - TSCROLLW; ng.ng_TopEdge = y; ng.ng_Width = TSCROLLW; ng.ng_Height = boxh;
    {
        struct TagItem tg[5];
        tg[0].ti_Tag = PGA_Freedom;  tg[0].ti_Data = LORIENT_VERT;
        tg[1].ti_Tag = GTSC_Arrows;  tg[1].ti_Data = 8;
        tg[2].ti_Tag = GA_RelVerify; tg[2].ti_Data = TRUE;
        tg[3].ti_Tag = GA_Immediate; tg[3].ti_Data = TRUE;
        tg[4].ti_Tag = TAG_DONE;     tg[4].ti_Data = 0;
        ng.ng_GadgetText = NULL; ng.ng_GadgetID = TID_SCROLL; ng.ng_Flags = 0;
        p = scroll = CreateGadgetA(SCROLLER_KIND, p, &ng, tg);
    }
    y += boxh + TPAD;
    ng.ng_LeftEdge = x; ng.ng_TopEdge = y; ng.ng_Width = cw; ng.ng_Height = e->fh + 4;
    if (t->pick)
        p = path = mkgad(p, &ng, STRING_KIND, NULL, TID_PATH, GTST_String, (IPTR)t->path, GTST_MaxChars, 255, 0, 0);
    else
        p = info = mkgad(p, &ng, TEXT_KIND, NULL, TID_INFO, GTTX_Border, TRUE, 0, 0, 0, 0);
    y += e->fh + 4 + TPAD;
    bw = (WORD)((cw - TPAD * (nb - 1)) / nb);
    ng.ng_TopEdge = y + e->fh + TPAD; ng.ng_Height = e->fh + 4; ng.ng_Width = bw;
    for (i = 0; i < nb; i++) {
        ng.ng_LeftEdge = (WORD)(x + i * (bw + TPAD));
        p = mkgad(p, &ng, BUTTON_KIND, GS(bl[i]), bid[i], 0, 0, 0, 0, 0, 0);
    }
    if (!p) { FreeGadgets(gl); return 0; }                 /* out of memory: keep the old ones */

    seen = swap_gads(w, t->gl, gl, 0);
    t->gl = gl; t->g_scroll = scroll; t->g_info = info; t->g_path = path;
    t->legend_y = y;
    t->bx = x; t->by = (UWORD)(w->BorderTop + TPAD);
    t->bw = cw - TSCROLLW; t->bh = boxh;
    t->lx = t->bx + 2; t->ly = t->by + 2; t->lw = t->bw - 4;
    t->nvis = (UWORD)((boxh - 4) / t->rowh);
    if (cur_shown) show_cur(t);
    t->lrow = -1;
    bevel(t);
    draw_legend(t);
    refresh(t, FALSE);
    return seen;
}

/* Open the window, laid out; as many rows as fit, at most 22, or the size
 * the user gave it last. */
static BOOL tree_open(Tree *t)
{
    const TreeEnv *e = t->env;
    const LONG *bl;
    const UWORD *bid;
    LONG nb = tree_btns(t, &bl, &bid), i, k = 0, rows, ww, wh, minw = 0;
    WORD by = (WORD)(e->bor_t + (e->bor_b > 10 ? e->bor_b : 10));
    struct TagItem wt[10];

    for (i = 0; i < nb; i++) {
        LONG tw = TextLength(&e->scr->RastPort, (CONST_STRPTR)GS(bl[i]), strlen(GS(bl[i])));
        if (tw > minw) minw = tw;
    }
    minw = nb * (minw + 8) + (nb + 1) * TPAD;
    rows = (e->scr->Height - 4 - by - tree_fixed(t)) / t->rowh;
    if (rows > 22) rows = 22;
    if (rows < 3) rows = 3;
    ww = 64 * e->cw > 620 ? 64 * e->cw : 620;
    if (ww < minw + e->bor_l + e->bor_r) ww = minw + e->bor_l + e->bor_r;
    wh = by + tree_fixed(t) + rows * t->rowh;
    if (tree_w[t->pick]) { ww = tree_w[t->pick]; wh = tree_h[t->pick]; }
    if (ww > e->scr->Width) ww = e->scr->Width;
    if (wh > e->scr->Height) wh = e->scr->Height;

    wt[k].ti_Tag = WA_Left;      wt[k++].ti_Data = (ULONG)((e->scr->Width - ww) / 2);
    wt[k].ti_Tag = WA_Top;       wt[k++].ti_Data = (ULONG)((e->scr->Height - wh) / 2);
    wt[k].ti_Tag = WA_Width;     wt[k++].ti_Data = ww;
    wt[k].ti_Tag = WA_Height;    wt[k++].ti_Data = wh;
    wt[k].ti_Tag = WA_Title;     wt[k++].ti_Data = (IPTR)(t->pick ? t->title : GS(t->restore ? MSG_TITLE_MARK : MSG_TITLE_SELECT));
    wt[k].ti_Tag = WA_PubScreen; wt[k++].ti_Data = (IPTR)e->scr;
    wt[k].ti_Tag = WA_IDCMP;     wt[k++].ti_Data = IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_GADGETDOWN |
                                                   IDCMP_MOUSEMOVE | IDCMP_MOUSEBUTTONS | IDCMP_RAWKEY |
                                                   IDCMP_VANILLAKEY | IDCMP_REFRESHWINDOW | IDCMP_NEWSIZE |
                                                   IDCMP_INTUITICKS;
    wt[k].ti_Tag = WA_Flags;     wt[k++].ti_Data = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
                                                   WFLG_SIZEGADGET | WFLG_SIZEBBOTTOM |
                                                   WFLG_ACTIVATE | WFLG_SMART_REFRESH | WFLG_RMBTRAP;
    wt[k].ti_Tag = TAG_DONE;     wt[k].ti_Data = 0;
    t->w = OpenWindowTagList(NULL, wt);
    if (!t->w) return FALSE;
    if (e->scr->RastPort.Font) SetFont(t->w->RPort, e->scr->RastPort.Font);      /* the rows */
    set_limits(t->w, (WORD)minw, (WORD)(tree_fixed(t) + 3 * t->rowh));
    rebuild(t);
    tree_fit(t);
    return t->gl != NULL;
}

static BOOL run(Tree *t)
{
    const TreeEnv *e = t->env;
    struct DrawInfo *dri;
    BOOL done = FALSE, ok = FALSE;

    dri = GetScreenDrawInfo(e->scr);
    if (!dri) return FALSE;
    t->pen = dri->dri_Pens;
    t->rowh = (UWORD)(e->fh + 3);
    if (t->rowh < 10) t->rowh = 10;
    if (!tree_open(t)) done = TRUE;

    while (!done) {
        struct IntuiMessage *m;
        if (tree_fit(t) & SEEN_CLOSE) break;
        WaitPort(t->w->UserPort);
        while (!done && (m = GT_GetIMsg(t->w->UserPort)) != NULL) {
            ULONG cls = m->Class, sec = m->Seconds, mic = m->Micros;
            UWORD code = m->Code, qual = m->Qualifier;
            WORD mx = m->MouseX, my = m->MouseY;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            switch (cls) {
            case IDCMP_CLOSEWINDOW: done = TRUE; break;
            case IDCMP_REFRESHWINDOW:
                GT_BeginRefresh(t->w);
                bevel(t); draw_legend(t); draw_list(t);
                GT_EndRefresh(t->w, TRUE);
                break;
            case IDCMP_NEWSIZE:
                tree_w[t->pick] = t->w->Width; tree_h[t->pick] = t->w->Height;
                break;
            case IDCMP_MOUSEBUTTONS:
                if (code == SELECTDOWN) click(t, mx, my, sec, mic);
                break;
            case IDCMP_RAWKEY: key(t, code, qual); break;
            case IDCMP_VANILLAKEY:
                if (code == 27) done = TRUE;
                else vkey(t, code);
                break;
            case IDCMP_GADGETDOWN:
            case IDCMP_MOUSEMOVE:
                if (gad == t->g_scroll) { t->top = code; clamp_top(t); draw_list(t); }
                break;
            case IDCMP_GADGETUP:
                switch (gad->GadgetID) {
                case TID_SCROLL: t->top = code; clamp_top(t); draw_list(t); break;
                case TID_COLLAPSE:
                    collapse_all(t->roots);
                    t->cur = 0; t->top = 0;
                    refresh(t, TRUE);
                    break;
                case TID_ALL: case TID_NONE:
                    while (t->job->nrules) job_remove_rule(t->job, t->job->rules[0].path);
                    if (t->restore) {
                        *t->def_include = gad->GadgetID == TID_ALL;
                        sel_init(&t->sel, t->job, *t->def_include);
                    } else {
                        t->job->nsrc = 0;
                    }
                    refresh(t, FALSE);
                    break;
                case TID_CANCEL: done = TRUE; break;
                case TID_NEW: new_drawer(t); break;
                case TID_DONE:
                    if (t->pick) {
                        ab_strlcpy(t->path, gad_text(t->g_path), sizeof(t->path));
                        ab_trim(t->path);
                        if (!t->path[0]) break;
                    }
                    ok = done = TRUE;
                    break;
                }
                break;
            }
            if (t->pick && !done) pick_sync(t);
            if (cls == IDCMP_NEWSIZE) break;               /* tree_fit() above */
        }
    }
    if (t->w) CloseWindow(t->w);
    if (t->gl) FreeGadgets(t->gl);
    FreeScreenDrawInfo(e->scr, dri);
    return ok;
}

static void tree_free(Tree *t)
{
    node_free_list(t->roots);
    if (t->rows) mem_free(t->rows);
}

BOOL seltree_job(const TreeEnv *e, Job *j)
{
    Tree *t = (Tree *)mem_alloc(sizeof(Tree));
    Job *saved = (Job *)mem_alloc(sizeof(Job));
    BOOL ok = FALSE;
    LONG i;
    if (!t || !saved || !job_copy(saved, j)) goto out;
    memset(t, 0, sizeof(*t));
    t->env = e;
    t->job = j;
    sel_init(&t->sel, j, TRUE);
    job_roots(t);
    for (i = 0; i < j->nsrc; i++) open_to(t, j->src[i]);
    for (i = 0; i < j->nrules; i++) open_to(t, j->rules[i].path);
    ok = run(t);
    tree_free(t);
    if (!ok) { job_free(j); *j = *saved; saved->rules = NULL; saved->nrules = 0; }
out:
    if (saved) { job_free(saved); mem_free(saved); }
    if (t) mem_free(t);
    return ok;
}

BOOL seltree_restore(const TreeEnv *e, const char *catpath, const CatHdr *h, Job *rules, BOOL *def_include)
{
    Tree *t = (Tree *)mem_alloc(sizeof(Tree));
    Job *saved = (Job *)mem_alloc(sizeof(Job));
    BOOL ok = FALSE, def = *def_include;
    UWORD i;
    if (!t || !saved || !job_copy(saved, rules)) goto out;
    memset(t, 0, sizeof(*t));
    t->env = e;
    t->job = rules;
    t->restore = TRUE;
    t->def_include = def_include;
    t->catpath = catpath;
    t->hdr = h;
    sel_init(&t->sel, rules, *def_include);
    for (i = 0; i < h->nsrc; i++) {
        char note[AB_NAMELEN + 4];
        snprintf(note, sizeof(note), "%s", h->src[i].volname);
        add_root(t, h->src[i].spec, note[0] ? note : NULL, 0, i);
    }
    if (h->nsrc == 1) open_node(t, t->roots, TRUE);
    for (i = 0; i < rules->nrules; i++) open_to(t, rules->rules[i].path);
    ok = run(t);
    tree_free(t);
    if (!ok) { job_free(rules); *rules = *saved; saved->rules = NULL; saved->nrules = 0; *def_include = def; }
out:
    if (saved) { job_free(saved); mem_free(saved); }
    if (t) mem_free(t);
    return ok;
}

BOOL seltree_pick(const TreeEnv *e, const char *title, const char *initial, char *out, ULONG size)
{
    Tree *t = (Tree *)mem_alloc(sizeof(Tree));
    char (*names)[64] = mem_alloc(64 * 64);
    char (*devs)[32] = mem_alloc(32 * 64);
    LONG n = 0, i, k;
    BOOL ok = FALSE;
    if (!t || !names || !devs) goto out;
    memset(t, 0, sizeof(*t));
    t->env = e;
    t->pick = TRUE;
    t->title = title;
    n = plat_volumes(names, devs, 64);
    for (i = 1; i < n; i++)
        for (k = i; k > 0 && ab_stricmp(names[k - 1], names[k]) > 0; k--) {
            char a[64], b[32];
            memcpy(a, names[k], 64); memcpy(names[k], names[k - 1], 64); memcpy(names[k - 1], a, 64);
            memcpy(b, devs[k], 32); memcpy(devs[k], devs[k - 1], 32); memcpy(devs[k - 1], b, 32);
        }
    for (i = 0; i < n; i++) add_root(t, names[i], devs[i][0] ? devs[i] : NULL, 0, 0);
    /* open the tree to the current value; the field starts with it */
    ab_strlcpy(t->path, initial ? initial : "", sizeof(t->path));
    if (t->path[0]) {
        char want[AB_PATHLEN];
        ab_strlcpy(want, t->path, sizeof(want));
        open_to(t, want);
        rebuild(t);
        for (i = 0; i < t->nrows; i++) {
            node_path(t->rows[i], t->path2, sizeof(t->path2));
            if (!ab_stricmp(t->path2, want)) t->cur = i;
        }
        ab_strlcpy(t->path, want, sizeof(t->path));
        show_cur(t);
    }
    t->synced = t->cur;
    ok = run(t);
    if (ok) ab_strlcpy(out, t->path, size);
    tree_free(t);
out:
    if (names) mem_free(names);
    if (devs) mem_free(devs);
    if (t) mem_free(t);
    return ok;
}

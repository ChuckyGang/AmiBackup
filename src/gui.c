/*
 * gui.c - the GadTools windows.
 *
 *   main window   jobs | job information
 *                 New  Edit  Delete  Full backup  Incremental  Restore...
 *                 Verify  Prune  Scheduler  About  Stop
 *                 log, status line
 *   job editor    settings of one job (docs/FORMAT.md 6)
 *   file browser  include / exclude paths, a directory at a time
 *   restore       pick a backup, mark what to restore, where to
 *
 * Backups and restores run synchronously; the Report callbacks drain the
 * windows' message ports so Stop and redraws work meanwhile.
 *
 * The same source is the Linux window (host/gui: Intuition/GadTools on
 * SDL2), used by the headless GUI test; pointers in tag lists are cast to
 * IPTR for that reason.
 */
#ifdef AMIBACKUP_HOST
#include "amiga_compat.h"
#endif
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfxbase.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <libraries/gadtools.h>
#include <libraries/asl.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/asl.h>
#include "gt_compat.h"

#include "ab.h"
#include "gui.h"
#include "version.h"
#include "locale_support.h"

#ifndef ASLFR_DrawersOnly
#define ASLFR_DrawersOnly (ASL_TB + 47)
#endif

extern struct Library *AslBase;

#define MAX_LINES 2000
#define MAXJOBS   64

/* ------------------------------------------------------------------ */
/* shared state                                                        */
/* ------------------------------------------------------------------ */
enum {
    GID_JOBS = 1, GID_NEW, GID_EDIT, GID_DELETE, GID_FULL, GID_INCR, GID_RESTORE,
    GID_VERIFY, GID_PRUNE, GID_SCHED, GID_ABOUT, GID_STOP, GID_LOG, GID_INFO
};

struct Line { struct Node node; char text[1]; };

struct Gui {
    struct Screen *scr;
    APTR           vi;
    UWORD          fh, cw, baseline, bor_l, bor_t, bor_r, bor_b;
    struct Window *win;
    struct Gadget *glist, *g_jobs, *g_info[5], *g_log, *g_stop, *g_sched;
    struct List    jobl;
    struct Node    jobnode[MAXJOBS];
    char           jobname[MAXJOBS][32];
    LONG           njobs, sel;
    char           info[5][160];
    struct List    lines;
    ULONG          nlines, pending;
    BOOL           lines_attached;
    UWORD          log_cols, status_y, win_w, win_h;
    char           status[200];
    BOOL           quit, busy, stop;
    struct Window *busywin;
    ULONG          progcount;
};

static void init_list(struct List *l)
{
    l->lh_Head     = (struct Node *)&l->lh_Tail;
    l->lh_Tail     = NULL;
    l->lh_TailPred = (struct Node *)&l->lh_Head;
}

static void tag_set(struct Gadget *gad, struct Window *w, ULONG tag, IPTR data)
{
    struct TagItem t[2];
    t[0].ti_Tag = tag; t[0].ti_Data = data;
    t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
    GT_SetGadgetAttrsA(gad, w, NULL, t);
}

static void disable(struct Gadget *gad, struct Window *w, BOOL off) { if (gad) tag_set(gad, w, GA_Disabled, off); }

static const char *gad_string(struct Gadget *gad) { return (const char *)((struct StringInfo *)gad->SpecialInfo)->Buffer; }

static BOOL gad_checked(struct Gadget *gad, struct Window *w)
{
    ULONG v = 0;
    struct TagItem t[2];
    t[0].ti_Tag = GTCB_Checked; t[0].ti_Data = (IPTR)&v;
    t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
    GT_GetGadgetAttrsA(gad, w, NULL, t);
    return v != 0;
}

static LONG gad_cycle(struct Gadget *gad, struct Window *w)
{
    ULONG v = 0;
    struct TagItem t[2];
    t[0].ti_Tag = GTCY_Active; t[0].ti_Data = (IPTR)&v;
    t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
    GT_GetGadgetAttrsA(gad, w, NULL, t);
    return (LONG)v;
}

static LONG ask(struct Window *w, const char *body, const char *gadgets)
{
    struct EasyStruct es;
    es.es_StructSize   = sizeof(es);
    es.es_Flags        = 0;
    es.es_Title        = (UBYTE *)AMIBACKUP_VERTITLE;
    es.es_TextFormat   = (UBYTE *)body;
    es.es_GadgetFormat = (UBYTE *)gadgets;
    return EasyRequestArgs(w, &es, NULL, NULL);
}

static void tell(struct Window *w, const char *body) { ask(w, body, GS(MSG_OK)); }

/* pixel width of a string in the screen font */
static UWORD textw(struct Gui *g, const char *s) { return (UWORD)TextLength(&g->scr->RastPort, (CONST_STRPTR)s, strlen(s)); }

/* room for the widest of some PLACETEXT_LEFT labels */
static UWORD labelw(struct Gui *g, const LONG *ids, LONG n)
{
    UWORD m = 0;
    LONG i;
    for (i = 0; i < n; i++) { UWORD w = textw(g, GS(ids[i])); if (w > m) m = w; }
    return (UWORD)(m + 8);
}

/* A gadget-making helper: kind, label, id, flags, then a short tag list. */
static struct Gadget *mk(struct Gadget *prev, struct NewGadget *ng, ULONG kind, const char *label, UWORD id,
                         ULONG flags, ULONG t1, IPTR d1, ULONG t2, IPTR d2)
{
    struct TagItem t[3];
    t[0].ti_Tag = t1 ? t1 : TAG_IGNORE; t[0].ti_Data = d1;
    t[1].ti_Tag = t2 ? t2 : TAG_IGNORE; t[1].ti_Data = d2;
    t[2].ti_Tag = TAG_DONE; t[2].ti_Data = 0;
    ng->ng_GadgetText = (UBYTE *)label;
    ng->ng_GadgetID = id;
    ng->ng_Flags = flags;
    return prev ? CreateGadgetA(kind, prev, ng, t) : NULL;
}

static struct Window *open_win(struct Gui *g, const char *title, UWORD w, UWORD h, struct Gadget *gl)
{
    struct TagItem wt[11];
    LONG i = 0;
    if (w > g->scr->Width) w = g->scr->Width;
    if (h > g->scr->Height) h = g->scr->Height;
    wt[i].ti_Tag = WA_Left;      wt[i++].ti_Data = (ULONG)((g->scr->Width - w) / 2);
    wt[i].ti_Tag = WA_Top;       wt[i++].ti_Data = (ULONG)((g->scr->Height - h) / 2);
    wt[i].ti_Tag = WA_Width;     wt[i++].ti_Data = w;
    wt[i].ti_Tag = WA_Height;    wt[i++].ti_Data = h;
    wt[i].ti_Tag = WA_Title;     wt[i++].ti_Data = (IPTR)title;
    wt[i].ti_Tag = WA_Gadgets;   wt[i++].ti_Data = (IPTR)gl;
    wt[i].ti_Tag = WA_PubScreen; wt[i++].ti_Data = (IPTR)g->scr;
    wt[i].ti_Tag = WA_IDCMP;     wt[i++].ti_Data = IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_REFRESHWINDOW |
                                                   IDCMP_GADGETDOWN | IDCMP_MOUSEMOVE | IDCMP_MOUSEBUTTONS |
                                                   IDCMP_INTUITICKS;
    wt[i].ti_Tag = WA_Flags;     wt[i++].ti_Data = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
                                                   WFLG_ACTIVATE | WFLG_SMART_REFRESH;
    wt[i].ti_Tag = TAG_DONE;     wt[i].ti_Data = 0;
    {
        struct Window *win = OpenWindowTagList(NULL, wt);
        if (win) GT_RefreshWindow(win, NULL);
        return win;
    }
}

/* Throw away what piled up in a window's port (clicks on the main
 * window while a sub window was open). */
static void drain(struct Window *w)
{
    struct IntuiMessage *m;
    while ((m = GT_GetIMsg(w->UserPort)) != NULL) {
        ULONG c = m->Class;
        GT_ReplyIMsg(m);
        if (c == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); }
    }
}

/* ------------------------------------------------------------------ */
/* the log and the status line                                         */
/* ------------------------------------------------------------------ */
static void draw_status(struct Gui *g)
{
    struct RastPort *rp = g->win->RPort;
    UWORD x = g->bor_l + 6;
    ULONG len = strlen(g->status), max = (ULONG)((g->win_w - g->bor_l - g->bor_r - 12) / g->cw);
    SetAPen(rp, 0);
    RectFill(rp, x, g->status_y, g->win_w - g->bor_r - 1, g->status_y + g->fh - 1);
    SetAPen(rp, 1);
    SetDrMd(rp, JAM1);
    Move(rp, x, g->status_y + g->baseline);
    Text(rp, (CONST_STRPTR)g->status, len > max ? max : len);
}

static void set_status(struct Gui *g, const char *s)
{
    ab_strlcpy(g->status, s, sizeof(g->status));
    draw_status(g);
}

static void lines_detach(struct Gui *g)
{
    if (!g->lines_attached) return;
    tag_set(g->g_log, g->win, GTLV_Labels, (IPTR)~0UL);
    g->lines_attached = FALSE;
}

static void lines_attach(struct Gui *g)
{
    struct TagItem t[3];
    t[0].ti_Tag = GTLV_Labels; t[0].ti_Data = (IPTR)&g->lines;
    t[1].ti_Tag = GTLV_Top;    t[1].ti_Data = g->nlines > 4 ? g->nlines - 4 : 0;
    t[2].ti_Tag = TAG_DONE;    t[2].ti_Data = 0;
    GT_SetGadgetAttrsA(g->g_log, g->win, NULL, t);
    g->lines_attached = TRUE;
    g->pending = 0;
}

static void add_piece(struct Gui *g, const char *s, ULONG len)
{
    struct Line *ln;
    if (g->nlines >= MAX_LINES) {                 /* drop the oldest */
        struct Node *n = g->lines.lh_Head;
        lines_detach(g);
        n->ln_Pred->ln_Succ = n->ln_Succ;
        n->ln_Succ->ln_Pred = n->ln_Pred;
        FreeVec(n);
        g->nlines--;
    }
    ln = (struct Line *)AllocVec(sizeof(struct Line) + len, MEMF_PUBLIC | MEMF_CLEAR);
    if (!ln) return;
    memcpy(ln->text, s, len);
    ln->text[len] = 0;
    ln->node.ln_Name = ln->text;
    lines_detach(g);
    AddTail(&g->lines, &ln->node);
    g->nlines++;
    g->pending++;
}

static void add_line(struct Gui *g, const char *s)
{
    ULONG cols = g->log_cols ? g->log_cols : 70, len = strlen(s);
    BOOL first = TRUE;
    while (len > 0 || first) {
        ULONG take = len, room = first ? cols : cols - 2;
        char buf[256];
        if (room > sizeof(buf) - 4) room = sizeof(buf) - 4;
        if (take > room) {
            take = room;
            while (take > room / 2 && s[take] != ' ') take--;
            if (s[take] != ' ') take = room;
        }
        if (first) { memcpy(buf, s, take); buf[take] = 0; }
        else { buf[0] = ' '; buf[1] = ' '; memcpy(buf + 2, s, take); buf[take + 2] = 0; }
        add_piece(g, buf, strlen(buf));
        s += take; len -= take;
        while (len && *s == ' ') { s++; len--; }
        first = FALSE;
    }
    if (g->pending >= 10 || !g->busy) lines_attach(g);
}

/* ------------------------------------------------------------------ */
/* Report bridge                                                       */
/* ------------------------------------------------------------------ */
struct GRep { Report r; struct Gui *g; };

static void poll(struct Gui *g)
{
    struct Window *ws[2];
    LONG i;
    ws[0] = g->win; ws[1] = g->busywin != g->win ? g->busywin : NULL;
    for (i = 0; i < 2; i++) {
        struct IntuiMessage *m;
        if (!ws[i]) continue;
        while ((m = GT_GetIMsg(ws[i]->UserPort)) != NULL) {
            ULONG c = m->Class;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (c == IDCMP_REFRESHWINDOW) {
                GT_BeginRefresh(ws[i]);
                if (ws[i] == g->win) draw_status(g);
                GT_EndRefresh(ws[i], TRUE);
            } else if (c == IDCMP_GADGETUP && gad->GadgetID == GID_STOP) {
                g->stop = TRUE;
            } else if (c == IDCMP_CLOSEWINDOW) {
                g->stop = TRUE;
                if (ws[i] == g->win) g->quit = TRUE;
            }
        }
    }
}

static void gr_msg(Report *r, LONG level, const char *text)
{
    struct Gui *g = ((struct GRep *)r)->g;
    char buf[AB_PATHLEN + 220];
    if (level == RL_WARN) snprintf(buf, sizeof(buf), "%s %s", GS(MSG_LOG_WARNING), text);
    else if (level == RL_ERROR) snprintf(buf, sizeof(buf), "%s %s", GS(MSG_LOG_ERROR), text);
    else ab_strlcpy(buf, text, sizeof(buf));
    add_line(g, buf);
}

static void gr_progress(Report *r, const char *what, ULONG files, ABQ bytes)
{
    struct Gui *g = ((struct GRep *)r)->g;
    char s[200], sz[32];
    if ((g->progcount++ & 7) != 0) return;
    ab_sizestr(bytes, sz, sizeof(sz));
    snprintf(s, sizeof(s), GS(MSG_STATUS_PROGRESS), files, sz, ab_basename(what));
    set_status(g, s);
    poll(g);
}

static BOOL gr_aborted(Report *r)
{
    struct Gui *g = ((struct GRep *)r)->g;
    poll(g);
    return g->stop;
}

static void grep_init(struct GRep *gr, struct Gui *g)
{
    memset(gr, 0, sizeof(*gr));
    gr->r.msg = gr_msg;
    gr->r.progress = gr_progress;
    gr->r.aborted = gr_aborted;
    gr->g = g;
}

static void busy(struct Gui *g, struct Window *w, BOOL on)
{
    static const UWORD ids[] = { GID_NEW, GID_EDIT, GID_DELETE, GID_FULL, GID_INCR, GID_RESTORE, GID_VERIFY, GID_PRUNE, GID_SCHED };
    struct Gadget *gad;
    g->busy = on;
    g->busywin = w;
    g->stop = FALSE;
    g->progcount = 0;
    for (gad = g->glist; gad; gad = gad->NextGadget) {
        ULONG i;
        for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
            if (gad->GadgetID == ids[i]) disable(gad, g->win, on);
    }
    disable(g->g_stop, g->win, !on);
    if (!on) lines_attach(g);
}

/* ------------------------------------------------------------------ */
/* job list and information                                            */
/* ------------------------------------------------------------------ */
static void show_info(struct Gui *g)
{
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    LONG i;
    for (i = 0; i < 5; i++) g->info[i][0] = 0;
    if (j && g->sel >= 0 && g->sel < g->njobs && job_load_named(j, g->jobname[g->sel])) {
        char jobdir[AB_PATHLEN], d[40];
        BakList l;
        ABDate now, m;
        snprintf(g->info[0], sizeof(g->info[0]), GS(MSG_INFO_DEST), j->dest);
        if (j->nsrc == 1) snprintf(g->info[1], sizeof(g->info[1]), GS(MSG_INFO_SOURCE), j->src[0]);
        else snprintf(g->info[1], sizeof(g->info[1]), GS(MSG_INFO_SOURCES), (LONG)j->nsrc, j->nsrc ? j->src[0] : "");
        job_dir(j, jobdir, sizeof(jobdir));
        plat_quiet(TRUE);
        if (plat_exists(j->dest) && repo_list(jobdir, &l, FALSE)) {
            if (l.n) {
                LONG k, sets = 0;
                ab_datestr(&l.b[l.n - 1].start, d, sizeof(d));
                snprintf(g->info[2], sizeof(g->info[2]), GS(MSG_INFO_LAST), d,
                         l.b[l.n - 1].type == 'F' ? GS(MSG_FULL) : GS(MSG_INCREMENTAL));
                for (k = 0; k < l.n; k++) if (l.b[k].type == 'F') sets++;
                snprintf(g->info[3], sizeof(g->info[3]), GS(MSG_INFO_COUNT), l.n, sets);
            } else {
                ab_strlcpy(g->info[2], GS(MSG_INFO_NONE), sizeof(g->info[2]));
            }
            repo_free(&l);
        } else {
            ab_strlcpy(g->info[2], GS(MSG_INFO_NODEST), sizeof(g->info[2]));
        }
        plat_quiet(FALSE);
        plat_now(&now);
        if (sched_next_moment(j, &now, &m)) {
            ab_datestr(&m, d, sizeof(d));
            d[16] = 0;
            snprintf(g->info[4], sizeof(g->info[4]), GS(MSG_INFO_NEXT), d);
        } else {
            ab_strlcpy(g->info[4], GS(MSG_INFO_MANUAL), sizeof(g->info[4]));
        }
        job_free(j);
    } else if (!g->njobs) {
        ab_strlcpy(g->info[0], GS(MSG_INFO_NOJOBS), sizeof(g->info[0]));
    }
    if (j) FreeVec(j);
    for (i = 0; i < 5; i++) tag_set(g->g_info[i], g->win, GTTX_Text, (IPTR)g->info[i]);
}

static void fill_jobs(struct Gui *g, const char *select)
{
    LONG i;
    if (g->win) tag_set(g->g_jobs, g->win, GTLV_Labels, (IPTR)~0UL);
    init_list(&g->jobl);
    g->njobs = job_list(g->jobname, MAXJOBS);
    for (i = 0; i < g->njobs; i++) {
        g->jobnode[i].ln_Name = g->jobname[i];
        AddTail(&g->jobl, &g->jobnode[i]);
    }
    if (select)
        for (i = 0; i < g->njobs; i++) if (!ab_stricmp(g->jobname[i], select)) g->sel = i;
    if (g->sel >= g->njobs) g->sel = g->njobs - 1;
    if (g->sel < 0 && g->njobs) g->sel = 0;
    if (g->win) {
        struct TagItem t[3];
        t[0].ti_Tag = GTLV_Labels;   t[0].ti_Data = (IPTR)&g->jobl;
        t[1].ti_Tag = GTLV_Selected; t[1].ti_Data = g->sel < 0 ? ~0UL : (ULONG)g->sel;
        t[2].ti_Tag = TAG_DONE;      t[2].ti_Data = 0;
        GT_SetGadgetAttrsA(g->g_jobs, g->win, NULL, t);
        show_info(g);
    }
}

static void update_sched_button(struct Gui *g)
{
    tag_set(g->g_sched, g->win, GA_Disabled, FALSE);
    set_status(g, plat_daemon_running() ? GS(MSG_STATUS_SCHED_ON) : GS(MSG_STATUS_SCHED_OFF));
}

/* ------------------------------------------------------------------ */
/* ASL drawer requester                                                */
/* ------------------------------------------------------------------ */
static BOOL pick_drawer(struct Window *w, const char *title, const char *initial, char *out, ULONG size)
{
    struct FileRequester *fr;
    struct TagItem t[5];
    BOOL ok = FALSE;
    if (!AslBase) return FALSE;
    t[0].ti_Tag = ASLFR_TitleText;     t[0].ti_Data = (IPTR)title;
    t[1].ti_Tag = ASLFR_InitialDrawer; t[1].ti_Data = (IPTR)(initial ? initial : "");
    t[2].ti_Tag = ASLFR_DrawersOnly;   t[2].ti_Data = TRUE;
    t[3].ti_Tag = TAG_DONE;            t[3].ti_Data = 0;
    fr = (struct FileRequester *)AllocAslRequest(ASL_FileRequest, t);
    if (!fr) return FALSE;
    t[0].ti_Tag = ASLFR_Window; t[0].ti_Data = (IPTR)w;
    t[1].ti_Tag = TAG_DONE;     t[1].ti_Data = 0;
    if (AslRequest(fr, t) && fr->fr_Drawer && fr->fr_Drawer[0]) {
        ab_strlcpy(out, (const char *)fr->fr_Drawer, size);
        ok = TRUE;
    }
    FreeAslRequest(fr);
    return ok;
}

/* ------------------------------------------------------------------ */
/* directory browser, used for the job's include/exclude paths and for  */
/* marking what to restore                                             */
/* ------------------------------------------------------------------ */
typedef struct { char *name; UBYTE isdir; } BEnt;

typedef struct Browser {
    struct Gui *g;
    Job       *rules;            /* the rules being edited             */
    Select     sel;
    char       cur[AB_PATHLEN];  /* "" = the list of sources           */
    UWORD      nroots;
    char       roots[AB_MAXSRC][256];
    /* restore: list from this catalog instead of the disk */
    const char *catpath;
    /* entries */
    BEnt      *e;
    LONG       n, max;
    struct List lst;
    struct Node *nodes;
    char      (*texts)[AB_NAMELEN + 8];
} Browser;

static void b_clear(Browser *b)
{
    LONG i;
    for (i = 0; i < b->n; i++) mem_free(b->e[i].name);
    if (b->e) mem_free(b->e);
    if (b->nodes) mem_free(b->nodes);
    if (b->texts) mem_free(b->texts);
    b->e = NULL; b->nodes = NULL; b->texts = NULL;
    b->n = b->max = 0;
}

static void b_add(Browser *b, const char *name, BOOL isdir)
{
    LONG i;
    for (i = 0; i < b->n; i++) if (!strcmp(b->e[i].name, name)) return;
    if (b->n == b->max) {
        LONG nm = b->max ? b->max * 2 : 64;
        BEnt *ne = (BEnt *)mem_alloc(sizeof(BEnt) * (ULONG)nm);
        if (!ne) return;
        if (b->e) { memcpy(ne, b->e, sizeof(BEnt) * (ULONG)b->n); mem_free(b->e); }
        b->e = ne; b->max = nm;
    }
    b->e[b->n].name = ab_strdup(name);
    if (!b->e[b->n].name) return;
    b->e[b->n].isdir = (UBYTE)isdir;
    b->n++;
}

static BOOL b_dirfn(void *ud, const PInfo *pi)
{
    b_add((Browser *)ud, pi->name, pi->type == REC_DIR || pi->type == REC_HARDDIR);
    return TRUE;
}

/* which root a path is in; -1 if none */
static LONG b_root(Browser *b, const char *path, const char **rel)
{
    LONG i, best = -1;
    ULONG bl = 0;
    for (i = 0; i < b->nroots; i++) {
        ULONG l = strlen(b->roots[i]);
        if (l >= bl && !ab_strnicmp(path, b->roots[i], l) &&
            (!path[l] || path[l] == '/' || b->roots[i][l - 1] == ':' || b->roots[i][l - 1] == '/')) {
            best = i; bl = l;
        }
    }
    if (best >= 0 && rel) { *rel = path + bl; if (**rel == '/') (*rel)++; }
    return best;
}

static void b_list_catalog(Browser *b)
{
    Catalog c;
    CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
    CatRec *r = (CatRec *)mem_alloc(sizeof(CatRec));
    const char *rel = "";
    LONG src = b_root(b, b->cur, &rel), n;
    ULONG rl = strlen(rel);
    if (h && r && src >= 0 && cat_open(&c, b->catpath, h)) {
        while ((n = cat_next(&c, r)) > 0) {
            const char *p = r->path, *slash;
            if (r->src != src) continue;
            if (rl) {
                if (ab_strnicmp(p, rel, rl) || p[rl] != '/') continue;
                p += rl + 1;
            }
            slash = ab_strchr(p, '/');
            if (slash) continue;                   /* deeper */
            b_add(b, p, r->type == REC_DIR);
        }
        cat_close(&c);
    }
    if (h) mem_free(h);
    if (r) mem_free(r);
}

static void b_sort(Browser *b)
{
    LONG gap = 1, i, k;
    while (gap < b->n / 3) gap = gap * 3 + 1;
    for (; gap > 0; gap /= 3)
        for (i = gap; i < b->n; i++) {
            BEnt t = b->e[i];
            for (k = i; k >= gap; k -= gap) {
                BEnt *x = &b->e[k - gap];
                if (x->isdir != t.isdir ? x->isdir > t.isdir ? 0 : 1 : ab_pathcmp(x->name, t.name) > 0) b->e[k] = *x;
                else break;
            }
            b->e[k] = t;
        }
}

static void b_full(Browser *b, LONG i, char *buf, ULONG size)
{
    if (!b->cur[0]) ab_strlcpy(buf, b->e[i].name, size);
    else ab_join(buf, size, b->cur, b->e[i].name);
}

/* the mark in front of an entry */
static const char *b_mark(Browser *b, const char *full)
{
    LONG r = job_find_rule(b->rules, full);
    BOOL below;
    if (r >= 0) return b->rules->rules[r].include ? "[+]" : "[-]";
    if (sel_path(&b->sel, full, &below) == SEL_INCLUDE) return "(+)";
    return below ? "(*)" : "(-)";
}

static void b_texts(Browser *b)
{
    LONG i;
    char full[AB_PATHLEN];
    init_list(&b->lst);
    if (!b->nodes) {
        b->nodes = (struct Node *)mem_alloc(sizeof(struct Node) * (ULONG)(b->n + 1));
        b->texts = mem_alloc((AB_NAMELEN + 8) * (ULONG)(b->n + 1));
    }
    if (!b->nodes || !b->texts) return;
    for (i = 0; i < b->n; i++) {
        b_full(b, i, full, sizeof(full));
        snprintf(b->texts[i], AB_NAMELEN + 8, "%s %s%s", b_mark(b, full), b->e[i].name,
                 b->e[i].isdir && !b->cur[0] ? "" : b->e[i].isdir ? "/" : "");
        b->nodes[i].ln_Name = b->texts[i];
        AddTail(&b->lst, &b->nodes[i]);
    }
}

static void b_load(Browser *b)
{
    LONG i;
    b_clear(b);
    if (!b->cur[0]) {
        for (i = 0; i < b->nroots; i++) b_add(b, b->roots[i], TRUE);
    } else if (b->catpath) {
        b_list_catalog(b);
        b_sort(b);
    } else {
        plat_scandir(b->cur, b_dirfn, b);
        b_sort(b);
    }
    b_texts(b);
}

static void b_parent(Browser *b)
{
    LONG l = (LONG)strlen(b->cur);
    if (!b->cur[0]) return;
    if (b_root(b, b->cur, NULL) >= 0 && b->nroots > 0) {
        LONG i;
        for (i = 0; i < b->nroots; i++)
            if (!ab_stricmp(b->cur, b->roots[i])) {         /* at a root */
                if (b->nroots > 1) b->cur[0] = 0;
                return;
            }
    }
    while (l > 0 && b->cur[l - 1] != '/' && b->cur[l - 1] != ':') l--;
    if (l > 0 && b->cur[l - 1] == '/') l--;
    b->cur[l] = 0;
}

enum { BID_PATH = 100, BID_LIST, BID_PARENT, BID_OPEN, BID_INC, BID_EXC, BID_CLEAR, BID_ALL, BID_NONE, BID_DONE };

/* The browser window.  For restore, "All"/"None" set the default. */
static void browse(struct Gui *g, Browser *b, const char *title, BOOL *def_include)
{
    struct Gadget *gl = NULL, *prev, *g_list, *g_path;
    struct NewGadget ng;
    struct Window *w;
    UWORD pad = 4, bh = g->fh + 4, ww = 600, iw, lvh, y, bw, x0;
    LONG cur = -1;
    ULONG lastsec = 0, lastmic = 0;
    BOOL done = FALSE;

    sel_init(&b->sel, b->rules, def_include ? *def_include : TRUE);
    if (!b->cur[0] && b->nroots == 1) ab_strlcpy(b->cur, b->roots[0], sizeof(b->cur));
    b_load(b);

    iw = ww - g->bor_l - g->bor_r;
    x0 = g->bor_l + pad;
    lvh = 14 * (g->fh + 1) + 4;
    if (g->bor_t + lvh + 4 * bh + 40 > g->scr->Height) lvh = (UWORD)(g->scr->Height - g->bor_t - 4 * bh - 40);
    bw = (iw - pad * 6) / 5;
    if (!CreateContext(&gl)) return;
    prev = gl;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = g->vi;
    ng.ng_TextAttr = g->scr->Font;
    y = g->bor_t + pad;
    ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad; ng.ng_Height = g->fh + 4;
    prev = g_path = mk(prev, &ng, TEXT_KIND, NULL, BID_PATH, 0, GTTX_Text, (IPTR)(b->cur[0] ? b->cur : GS(MSG_BROWSE_SOURCES)), GTTX_Border, TRUE);
    y += g->fh + 4 + pad;
    ng.ng_TopEdge = y; ng.ng_Height = lvh;
    prev = g_list = mk(prev, &ng, LISTVIEW_KIND, NULL, BID_LIST, 0, GTLV_Labels, (IPTR)&b->lst, GTLV_ShowSelected, 0);
    y += lvh + pad;
    ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = bw;
    ng.ng_LeftEdge = x0;                    prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_PARENT), BID_PARENT, PLACETEXT_IN, 0, 0, 0, 0);
    ng.ng_LeftEdge += bw + pad;             prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_OPEN), BID_OPEN, PLACETEXT_IN, 0, 0, 0, 0);
    ng.ng_LeftEdge += bw + pad;             prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_INCLUDE), BID_INC, PLACETEXT_IN, 0, 0, 0, 0);
    ng.ng_LeftEdge += bw + pad;             prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_EXCLUDE), BID_EXC, PLACETEXT_IN, 0, 0, 0, 0);
    ng.ng_LeftEdge += bw + pad;             prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_CLEAR), BID_CLEAR, PLACETEXT_IN, 0, 0, 0, 0);
    y += bh + pad;
    ng.ng_TopEdge = y; ng.ng_LeftEdge = x0;
    if (def_include) {
        prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_ALL), BID_ALL, PLACETEXT_IN, 0, 0, 0, 0);
        ng.ng_LeftEdge += bw + pad;
        prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_NONE), BID_NONE, PLACETEXT_IN, 0, 0, 0, 0);
    }
    ng.ng_LeftEdge = x0 + 4 * (bw + pad);
    prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_DONE), BID_DONE, PLACETEXT_IN, 0, 0, 0, 0);
    y += bh + pad;
    if (!prev) { FreeGadgets(gl); b_clear(b); return; }
    ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad; ng.ng_Height = g->fh;
    w = open_win(g, title, ww, (UWORD)(y + g->fh + pad + g->bor_b), gl);
    if (!w) { FreeGadgets(gl); b_clear(b); return; }
    {
        struct RastPort *rp = w->RPort;
        SetAPen(rp, 1); SetDrMd(rp, JAM1);
        Move(rp, x0, y + g->baseline);
        Text(rp, (CONST_STRPTR)GS(MSG_BROWSE_LEGEND), strlen(GS(MSG_BROWSE_LEGEND)));
    }

    while (!done) {
        struct IntuiMessage *m;
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class, sec = m->Seconds, mic = m->Micros;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            BOOL reload = FALSE, relabel = FALSE;
            char full[AB_PATHLEN];
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) { done = TRUE; break; }
            if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); continue; }
            if (cls != IDCMP_GADGETUP) continue;
            switch (gad->GadgetID) {
            case BID_LIST:
                if (cur == (LONG)code && DoubleClick(lastsec, lastmic, sec, mic) && cur < b->n && b->e[cur].isdir) {
                    b_full(b, cur, b->cur, sizeof(b->cur));
                    reload = TRUE;
                }
                cur = code; lastsec = sec; lastmic = mic;
                break;
            case BID_OPEN:
                if (cur >= 0 && cur < b->n && b->e[cur].isdir) { b_full(b, cur, full, sizeof(full)); ab_strlcpy(b->cur, full, sizeof(b->cur)); reload = TRUE; }
                break;
            case BID_PARENT:
                if (b->cur[0] && !(b->nroots == 1 && !ab_stricmp(b->cur, b->roots[0]))) { b_parent(b); reload = TRUE; }
                break;
            case BID_INC: case BID_EXC: case BID_CLEAR:
                if (cur >= 0 && cur < b->n) {
                    b_full(b, cur, full, sizeof(full));
                    if (gad->GadgetID == BID_CLEAR) job_remove_rule(b->rules, full);
                    else job_add_rule(b->rules, full, gad->GadgetID == BID_INC);
                    relabel = TRUE;
                }
                break;
            case BID_ALL: case BID_NONE:
                while (b->rules->nrules) job_remove_rule(b->rules, b->rules->rules[0].path);
                *def_include = gad->GadgetID == BID_ALL;
                b->sel.def_include = *def_include;
                relabel = TRUE;
                break;
            case BID_DONE:
                done = TRUE;
                break;
            }
            if (reload || relabel) {
                tag_set(g_list, w, GTLV_Labels, (IPTR)~0UL);
                if (reload) { b_load(b); cur = -1; }
                else b_texts(b);
                {
                    struct TagItem t[3];
                    t[0].ti_Tag = GTLV_Labels;   t[0].ti_Data = (IPTR)&b->lst;
                    t[1].ti_Tag = GTLV_Selected; t[1].ti_Data = cur < 0 ? ~0UL : (ULONG)cur;
                    t[2].ti_Tag = TAG_DONE;      t[2].ti_Data = 0;
                    GT_SetGadgetAttrsA(g_list, w, NULL, t);
                }
                if (reload) tag_set(g_path, w, GTTX_Text, (IPTR)(b->cur[0] ? b->cur : GS(MSG_BROWSE_SOURCES)));
            }
        }
    }
    CloseWindow(w);
    FreeGadgets(gl);
    b_clear(b);
    drain(g->win);
}

/* ------------------------------------------------------------------ */
/* job editor                                                          */
/* ------------------------------------------------------------------ */
enum {
    EID_NAME = 200, EID_DEST, EID_DESTPICK, EID_SRCLIST, EID_SRCADD, EID_SRCDEL, EID_SELECT,
    EID_PATTERN, EID_MAXKB, EID_XPK, EID_SPLIT, EID_CHECK,
    EID_SCHED, EID_TIME, EID_DAY0, EID_FULLEVERY = EID_DAY0 + 7, EID_FULLDAY, EID_KEEP, EID_CATCHUP,
    EID_TYPE0, EID_SAVE = EID_TYPE0 + DT_COUNT, EID_CANCEL
};

typedef struct {
    struct Gadget *name, *dest, *srcl, *pattern, *maxkb, *xpk, *split, *check, *sched, *time,
                  *day[7], *fullevery, *fullday, *keep, *catchup, *type[DT_COUNT];
    struct List    srcs;
    struct Node    srcnode[AB_MAXSRC];
    LONG           srcsel;
    char           xpknames[40][6];
    char          *xpklabels[42];
    LONG           nxpk;
} Ed;

static void ed_srcs(Ed *e, Job *j)
{
    LONG i;
    init_list(&e->srcs);
    for (i = 0; i < j->nsrc; i++) {
        e->srcnode[i].ln_Name = j->src[i];
        AddTail(&e->srcs, &e->srcnode[i]);
    }
}

static void ed_refresh_srcs(Ed *e, Job *j, struct Window *w)
{
    tag_set(e->srcl, w, GTLV_Labels, (IPTR)~0UL);
    ed_srcs(e, j);
    tag_set(e->srcl, w, GTLV_Labels, (IPTR)&e->srcs);
}

static BOOL ed_read(Ed *e, Job *j, struct Window *w, char *err, ULONG errsize)
{
    LONG i, x;
    char t[16];
    ab_strlcpy(j->name, gad_string(e->name), sizeof(j->name));
    ab_trim(j->name);
    ab_strlcpy(j->dest, gad_string(e->dest), sizeof(j->dest));
    ab_trim(j->dest);
    ab_strlcpy(j->pattern, gad_string(e->pattern), sizeof(j->pattern));
    j->maxkb = strtoul(gad_string(e->maxkb), NULL, 10);
    x = gad_cycle(e->xpk, w);
    ab_strlcpy(j->xpk, x > 0 && x <= e->nxpk ? e->xpknames[x - 1] : "", sizeof(j->xpk));
    j->splitmb = strtoul(gad_string(e->split), NULL, 10);
    if (j->splitmb < 1) j->splitmb = 1;
    if (j->splitmb > 2047) j->splitmb = 2047;
    j->check = gad_checked(e->check, w);
    j->sched = gad_checked(e->sched, w);
    ab_strlcpy(t, gad_string(e->time), sizeof(t));
    {
        char *end;
        ULONG h = strtoul(t, &end, 10), m = 0;
        if (*end == ':') m = strtoul(end + 1, NULL, 10);
        if (h > 23 || m > 59 || (*end && *end != ':')) { ab_strlcpy(err, GS(MSG_ERR_TIME), errsize); return FALSE; }
        j->time = (UWORD)(h * 60 + m);
    }
    j->days = 0;
    for (i = 0; i < 7; i++) if (gad_checked(e->day[i], w)) j->days |= (UBYTE)(1 << ((i + 1) % 7));
    j->fullevery = (UWORD)strtoul(gad_string(e->fullevery), NULL, 10);
    x = gad_cycle(e->fullday, w);
    j->fullday = (WORD)(x == 0 ? -1 : (x % 7));          /* labels: Any, Mon..Sun */
    j->keepfull = (UWORD)strtoul(gad_string(e->keep), NULL, 10);
    j->catchup = gad_checked(e->catchup, w);
    j->types = 0;
    for (i = 0; i < DT_COUNT; i++) if (gad_checked(e->type[i], w)) j->types |= 1UL << i;
    if (!job_valid_name(j->name)) { ab_strlcpy(err, GS(MSG_ERR_NAME), errsize); return FALSE; }
    if (!j->dest[0]) { ab_strlcpy(err, GS(MSG_ERR_DEST), errsize); return FALSE; }
    if (!j->nsrc) { ab_strlcpy(err, GS(MSG_ERR_NOSRC), errsize); return FALSE; }
    return TRUE;
}

/* Returns TRUE if the job was saved. */
static BOOL edit_job(struct Gui *g, const char *name)
{
    Ed *e = (Ed *)AllocVec(sizeof(Ed), MEMF_PUBLIC | MEMF_CLEAR);
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    struct Gadget *gl = NULL, *prev;
    struct NewGadget ng;
    struct Window *w = NULL;
    static const char *dayl[7];
    static char *fulldayl[9];
    char oldname[32], num[4][16], timestr[8];
    UWORD pad = 4, rh = g->fh + 6, ww = 640, iw, colw, colr, lx, rx, y, yl, yr, lbl, rlbl, bh = g->fh + 4;
    static const LONG llabels[] = { MSG_ED_NAME, MSG_ED_DEST, MSG_ED_PATTERN, MSG_ED_MAXKB, MSG_ED_XPK, MSG_ED_SPLIT };
    static const LONG rlabels[] = { MSG_ED_TIME, MSG_ED_FULLEVERY, MSG_ED_FULLDAY, MSG_ED_KEEP };
    BOOL saved = FALSE, done = FALSE;
    LONG i;

    if (!e || !j) goto out;
    if (name) { if (!job_load_named(j, name)) { tell(g->win, GS(MSG_ERR_LOADJOB)); goto out; } }
    else job_init(j);
    ab_strlcpy(oldname, name ? name : "", sizeof(oldname));

    dayl[0] = GS(MSG_DAY_MON); dayl[1] = GS(MSG_DAY_TUE); dayl[2] = GS(MSG_DAY_WED); dayl[3] = GS(MSG_DAY_THU);
    dayl[4] = GS(MSG_DAY_FRI); dayl[5] = GS(MSG_DAY_SAT); dayl[6] = GS(MSG_DAY_SUN);
    fulldayl[0] = GS(MSG_FULLDAY_ANY);
    for (i = 0; i < 7; i++) fulldayl[i + 1] = (char *)dayl[i];
    fulldayl[8] = NULL;
    e->xpklabels[0] = GS(MSG_XPK_NONE);
    e->nxpk = xpk_methods(e->xpknames, 40);
    {
        LONG have = -1;
        for (i = 0; i < e->nxpk; i++) { e->xpklabels[i + 1] = e->xpknames[i]; if (!ab_stricmp(e->xpknames[i], j->xpk)) have = i; }
        if (j->xpk[0] && have < 0 && e->nxpk < 40) {           /* method not installed: keep it */
            ab_strlcpy(e->xpknames[e->nxpk], j->xpk, 6);
            e->xpklabels[e->nxpk + 1] = e->xpknames[e->nxpk];
            e->nxpk++;
        }
        e->xpklabels[e->nxpk + 1] = NULL;
    }
    ed_srcs(e, j);

    iw = ww - g->bor_l - g->bor_r;
    colw = (UWORD)((iw - pad * 3) * 46 / 100);         /* the right column gets more */
    colr = (UWORD)(iw - pad * 3 - colw);
    lx = g->bor_l + pad;
    rx = lx + colw + pad;
    lbl = labelw(g, llabels, 6);
    rlbl = labelw(g, rlabels, 4);
    if (!CreateContext(&gl)) goto out;
    prev = gl;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = g->vi;
    ng.ng_TextAttr = g->scr->Font;

    /* left column */
    y = g->bor_t + pad;
    ng.ng_Height = rh;
    ng.ng_LeftEdge = lx + lbl; ng.ng_TopEdge = y; ng.ng_Width = colw - lbl;
    prev = e->name = mk(prev, &ng, STRING_KIND, GS(MSG_ED_NAME), EID_NAME, PLACETEXT_LEFT, GTST_String, (IPTR)j->name, GTST_MaxChars, 30);
    y += rh + pad;
    ng.ng_TopEdge = y; ng.ng_Width = colw - lbl - 8 * g->cw - pad;
    prev = e->dest = mk(prev, &ng, STRING_KIND, GS(MSG_ED_DEST), EID_DEST, PLACETEXT_LEFT, GTST_String, (IPTR)j->dest, GTST_MaxChars, 255);
    ng.ng_LeftEdge = lx + colw - 8 * g->cw; ng.ng_Width = 8 * g->cw;
    prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_PICK), EID_DESTPICK, PLACETEXT_IN, 0, 0, 0, 0);
    y += rh + pad + g->fh + 2;
    ng.ng_LeftEdge = lx; ng.ng_TopEdge = y; ng.ng_Width = colw; ng.ng_Height = 4 * (g->fh + 1) + 4;
    prev = e->srcl = mk(prev, &ng, LISTVIEW_KIND, GS(MSG_ED_SOURCES), EID_SRCLIST, PLACETEXT_ABOVE, GTLV_Labels, (IPTR)&e->srcs, GTLV_ShowSelected, 0);
    y += ng.ng_Height + pad;
    {
        UWORD b3 = (colw - 2 * pad) / 3;
        ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = b3;
        ng.ng_LeftEdge = lx;                 prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_ADD), EID_SRCADD, PLACETEXT_IN, 0, 0, 0, 0);
        ng.ng_LeftEdge += b3 + pad;          prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_REMOVE), EID_SRCDEL, PLACETEXT_IN, 0, 0, 0, 0);
        ng.ng_LeftEdge += b3 + pad;          prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_SELECT), EID_SELECT, PLACETEXT_IN, 0, 0, 0, 0);
    }
    y += bh + pad;
    ng.ng_Height = rh; ng.ng_LeftEdge = lx + lbl; ng.ng_Width = colw - lbl; ng.ng_TopEdge = y;
    prev = e->pattern = mk(prev, &ng, STRING_KIND, GS(MSG_ED_PATTERN), EID_PATTERN, PLACETEXT_LEFT, GTST_String, (IPTR)j->pattern, GTST_MaxChars, 255);
    y += rh + pad;
    snprintf(num[0], sizeof(num[0]), "%lu", j->maxkb);
    ng.ng_TopEdge = y;
    prev = e->maxkb = mk(prev, &ng, STRING_KIND, GS(MSG_ED_MAXKB), EID_MAXKB, PLACETEXT_LEFT, GTST_String, (IPTR)num[0], GTST_MaxChars, 10);
    y += rh + pad;
    {
        LONG act = 0;
        for (i = 0; i < e->nxpk; i++) if (!ab_stricmp(e->xpknames[i], j->xpk)) act = i + 1;
        ng.ng_TopEdge = y; ng.ng_Height = bh;
        prev = e->xpk = mk(prev, &ng, CYCLE_KIND, GS(MSG_ED_XPK), EID_XPK, PLACETEXT_LEFT, GTCY_Labels, (IPTR)e->xpklabels, GTCY_Active, (IPTR)act);
    }
    y += bh + pad;
    snprintf(num[1], sizeof(num[1]), "%lu", j->splitmb);
    ng.ng_TopEdge = y; ng.ng_Height = rh;
    prev = e->split = mk(prev, &ng, STRING_KIND, GS(MSG_ED_SPLIT), EID_SPLIT, PLACETEXT_LEFT, GTST_String, (IPTR)num[1], GTST_MaxChars, 5);
    y += rh + pad;
    ng.ng_LeftEdge = lx; ng.ng_TopEdge = y; ng.ng_Width = 26; ng.ng_Height = g->fh + 3;
    prev = e->check = mk(prev, &ng, CHECKBOX_KIND, GS(MSG_ED_CHECK), EID_CHECK, PLACETEXT_RIGHT, GTCB_Checked, j->check, 0, 0);
    yl = y + g->fh + 3 + pad;

    /* right column */
    y = g->bor_t + pad;
    ng.ng_LeftEdge = rx; ng.ng_TopEdge = y; ng.ng_Width = 26; ng.ng_Height = g->fh + 3;
    prev = e->sched = mk(prev, &ng, CHECKBOX_KIND, GS(MSG_ED_SCHED), EID_SCHED, PLACETEXT_RIGHT, GTCB_Checked, j->sched, 0, 0);
    y += g->fh + 3 + pad;
    snprintf(timestr, sizeof(timestr), "%02lu:%02lu", (ULONG)(j->time / 60), (ULONG)(j->time % 60));
    ng.ng_LeftEdge = rx + rlbl; ng.ng_TopEdge = y; ng.ng_Width = 8 * g->cw; ng.ng_Height = rh;
    prev = e->time = mk(prev, &ng, STRING_KIND, GS(MSG_ED_TIME), EID_TIME, PLACETEXT_LEFT, GTST_String, (IPTR)timestr, GTST_MaxChars, 5);
    y += rh + pad;
    {
        UWORD dw = colr / 4;
        for (i = 0; i < 7; i++) {
            ng.ng_LeftEdge = rx + (i % 4) * dw; ng.ng_TopEdge = y + (i / 4) * (g->fh + 3 + pad);
            ng.ng_Width = 26; ng.ng_Height = g->fh + 3;
            prev = e->day[i] = mk(prev, &ng, CHECKBOX_KIND, dayl[i], (UWORD)(EID_DAY0 + i), PLACETEXT_RIGHT,
                                  GTCB_Checked, (j->days & (1 << ((i + 1) % 7))) != 0, 0, 0);
        }
        y += 2 * (g->fh + 3 + pad);
    }
    snprintf(num[2], sizeof(num[2]), "%lu", (ULONG)j->fullevery);
    ng.ng_LeftEdge = rx + rlbl; ng.ng_TopEdge = y; ng.ng_Width = 8 * g->cw; ng.ng_Height = rh;
    prev = e->fullevery = mk(prev, &ng, STRING_KIND, GS(MSG_ED_FULLEVERY), EID_FULLEVERY, PLACETEXT_LEFT, GTST_String, (IPTR)num[2], GTST_MaxChars, 4);
    y += rh + pad;
    ng.ng_TopEdge = y; ng.ng_Width = colr - rlbl; ng.ng_Height = bh;
    prev = e->fullday = mk(prev, &ng, CYCLE_KIND, GS(MSG_ED_FULLDAY), EID_FULLDAY, PLACETEXT_LEFT, GTCY_Labels, (IPTR)fulldayl,
                           GTCY_Active, (IPTR)(j->fullday < 0 ? 0 : j->fullday == 0 ? 7 : j->fullday));
    y += bh + pad;
    snprintf(num[3], sizeof(num[3]), "%lu", (ULONG)j->keepfull);
    ng.ng_TopEdge = y; ng.ng_Width = 8 * g->cw; ng.ng_Height = rh;
    prev = e->keep = mk(prev, &ng, STRING_KIND, GS(MSG_ED_KEEP), EID_KEEP, PLACETEXT_LEFT, GTST_String, (IPTR)num[3], GTST_MaxChars, 4);
    y += rh + pad;
    ng.ng_LeftEdge = rx; ng.ng_TopEdge = y; ng.ng_Width = 26; ng.ng_Height = g->fh + 3;
    prev = e->catchup = mk(prev, &ng, CHECKBOX_KIND, GS(MSG_ED_CATCHUP), EID_CATCHUP, PLACETEXT_RIGHT, GTCB_Checked, j->catchup, 0, 0);
    y += g->fh + 3 + pad + g->fh + 2;
    {
        UWORD cx[3], cwid[3];
        static LONG tmsg[DT_COUNT];
        tmsg[0] = MSG_DT_PICTURE; tmsg[1] = MSG_DT_SOUND; tmsg[2] = MSG_DT_MUSIC; tmsg[3] = MSG_DT_ANIMATION;
        tmsg[4] = MSG_DT_MOVIE; tmsg[5] = MSG_DT_TEXT; tmsg[6] = MSG_DT_DOCUMENT; tmsg[7] = MSG_DT_INSTRUMENT;
        tmsg[8] = MSG_DT_SYSTEM;
        for (i = 0; i < 3; i++) cwid[i] = 0;
        for (i = 0; i < DT_COUNT; i++) { UWORD w = (UWORD)(26 + 4 + textw(g, GS(tmsg[i]))); if (w > cwid[i % 3]) cwid[i % 3] = w; }
        {
            UWORD gap = cwid[0] + cwid[1] + cwid[2] < colr ? (UWORD)((colr - cwid[0] - cwid[1] - cwid[2]) / 3) : 0;
            cx[0] = rx; cx[1] = cx[0] + cwid[0] + gap; cx[2] = cx[1] + cwid[1] + gap;
        }
        for (i = 0; i < DT_COUNT; i++) {
            ng.ng_LeftEdge = cx[i % 3]; ng.ng_TopEdge = y + (i / 3) * (g->fh + 3 + pad);
            ng.ng_Width = 26; ng.ng_Height = g->fh + 3;
            prev = e->type[i] = mk(prev, &ng, CHECKBOX_KIND, GS(tmsg[i]), (UWORD)(EID_TYPE0 + i), PLACETEXT_RIGHT,
                                   GTCB_Checked, (j->types >> i) & 1, 0, 0);
        }
        yr = y + 3 * (g->fh + 3 + pad);
    }
    y = (yl > yr ? yl : yr) + pad;
    ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = 12 * g->cw;
    ng.ng_LeftEdge = lx;                               prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_SAVE), EID_SAVE, PLACETEXT_IN, 0, 0, 0, 0);
    ng.ng_LeftEdge = lx + iw - 2 * pad - 12 * g->cw;  prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_CANCEL), EID_CANCEL, PLACETEXT_IN, 0, 0, 0, 0);
    y += bh + pad;
    if (!prev) goto out;
    w = open_win(g, name ? GS(MSG_TITLE_EDIT) : GS(MSG_TITLE_NEW), ww, (UWORD)(y + g->bor_b), gl);
    if (!w) goto out;
    {
        /* the "Exclude file types" heading above the checkboxes */
        struct RastPort *rp = w->RPort;
        const char *h = GS(MSG_ED_TYPES);
        SetAPen(rp, 1); SetDrMd(rp, JAM1);
        Move(rp, rx, yr - 3 * (g->fh + 3 + pad) - 2 - g->fh + g->baseline);
        Text(rp, (CONST_STRPTR)h, strlen(h));
    }
    e->srcsel = -1;

    while (!done) {
        struct IntuiMessage *m;
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) { done = TRUE; break; }
            if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); continue; }
            if (cls != IDCMP_GADGETUP) continue;
            switch (gad->GadgetID) {
            case EID_DESTPICK: {
                char p[256];
                if (pick_drawer(w, GS(MSG_ASL_DEST), gad_string(e->dest), p, sizeof(p))) tag_set(e->dest, w, GTST_String, (IPTR)p);
                break;
            }
            case EID_SRCLIST: e->srcsel = code; break;
            case EID_SRCADD: {
                char p[256];
                if (j->nsrc >= AB_MAXSRC) break;
                if (pick_drawer(w, GS(MSG_ASL_SOURCE), NULL, p, sizeof(p))) {
                    ab_strlcpy(j->src[j->nsrc++], p, sizeof(j->src[0]));
                    ed_refresh_srcs(e, j, w);
                }
                break;
            }
            case EID_SRCDEL:
                if (e->srcsel >= 0 && e->srcsel < j->nsrc) {
                    memmove(j->src[e->srcsel], j->src[e->srcsel + 1], sizeof(j->src[0]) * (ULONG)(j->nsrc - e->srcsel - 1));
                    j->nsrc--;
                    e->srcsel = -1;
                    ed_refresh_srcs(e, j, w);
                }
                break;
            case EID_SELECT: {
                Browser *b;
                char err[120];
                if (!j->nsrc) { tell(w, GS(MSG_ERR_NOSRC)); break; }
                b = (Browser *)AllocVec(sizeof(Browser), MEMF_PUBLIC | MEMF_CLEAR);
                if (!b) break;
                ab_strlcpy(j->pattern, gad_string(e->pattern), sizeof(j->pattern));
                (void)err;
                b->g = g;
                b->rules = j;
                b->nroots = j->nsrc;
                for (i = 0; i < j->nsrc; i++) ab_strlcpy(b->roots[i], j->src[i], sizeof(b->roots[0]));
                if (e->srcsel >= 0 && e->srcsel < j->nsrc) ab_strlcpy(b->cur, j->src[e->srcsel], sizeof(b->cur));
                browse(g, b, GS(MSG_TITLE_SELECT), NULL);
                FreeVec(b);
                drain(w);
                break;
            }
            case EID_SAVE: {
                char err[160];
                if (!ed_read(e, j, w, err, sizeof(err))) { tell(w, err); break; }
                if (ab_stricmp(oldname, j->name)) {
                    char p[AB_PATHLEN];
                    job_path(j->name, p, sizeof(p));
                    if (plat_exists(p)) { tell(w, GS(MSG_ERR_EXISTS)); break; }
                }
                if (!job_save_named(j)) { tell(w, GS(MSG_ERR_SAVE)); break; }
                if (oldname[0] && ab_stricmp(oldname, j->name)) job_delete_named(oldname);
                saved = done = TRUE;
                break;
            }
            case EID_CANCEL:
                done = TRUE;
                break;
            }
        }
    }
out:
    if (w) CloseWindow(w);
    if (gl) FreeGadgets(gl);
    if (j) { if (saved) fill_jobs(g, j->name); job_free(j); FreeVec(j); }
    if (e) FreeVec(e);
    drain(g->win);
    return saved;
}

/* ------------------------------------------------------------------ */
/* restore window                                                      */
/* ------------------------------------------------------------------ */
enum { RID_BACKUPS = 300, RID_FILES, RID_TARGET, RID_TO, RID_TOPICK, RID_OVERWRITE, RID_CHECK, RID_RESTORE, RID_CLOSE };

static void restore_window(struct Gui *g, const char *jobname)
{
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    Job *rules = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    Browser *b = (Browser *)AllocVec(sizeof(Browser), MEMF_PUBLIC | MEMF_CLEAR);
    char *jobdir = (char *)AllocVec(AB_PATHLEN * 2, MEMF_PUBLIC | MEMF_CLEAR), *catpath;
    BakList l;
    struct List bl;
    struct Node *bn = NULL;
    char (*bt)[80] = NULL;
    struct Gadget *gl = NULL, *prev, *g_bak, *g_target, *g_to, *g_ow, *g_info;
    struct NewGadget ng;
    struct Window *w = NULL;
    static char *targetl[3], *owl[4];
    char infotext[160];
    UWORD pad = 4, bh = g->fh + 4, rh = g->fh + 6, ww = 620, iw, x0, y, lvh, lbl;
    static const LONG rlabels[] = { MSG_RESTORE_TARGET, MSG_RESTORE_TO, MSG_RESTORE_OVERWRITE };
    LONG cur = -1, i;
    BOOL done = FALSE, listed = FALSE, def_include = TRUE;

    if (!j || !rules || !b || !jobdir) goto out;
    catpath = jobdir + AB_PATHLEN;
    if (!job_load_named(j, jobname)) { tell(g->win, GS(MSG_ERR_LOADJOB)); goto out; }
    job_dir(j, jobdir, AB_PATHLEN);
    plat_quiet(TRUE);
    listed = plat_exists(j->dest) && repo_list(jobdir, &l, TRUE);
    plat_quiet(FALSE);
    if (!listed || !l.n) { tell(g->win, GS(MSG_ERR_NOBACKUPS)); goto out; }
    job_init(rules);
    bn = (struct Node *)AllocVec(sizeof(struct Node) * (ULONG)l.n, MEMF_PUBLIC | MEMF_CLEAR);
    bt = AllocVec(80 * (ULONG)l.n, MEMF_PUBLIC | MEMF_CLEAR);
    if (!bn || !bt) goto out;
    init_list(&bl);
    for (i = l.n - 1; i >= 0; i--) {                       /* newest first */
        char d[40], s[32];
        LONG k = l.n - 1 - i;
        ab_datestr(&l.b[i].start, d, sizeof(d));
        d[16] = 0;
        ab_sizestr((ABQ)l.b[i].kb * 1024, s, sizeof(s));
        snprintf(bt[k], 80, "%s  %-11s %7lu %s %10s", d, l.b[i].type == 'F' ? GS(MSG_FULL) : GS(MSG_INCREMENTAL),
                 l.b[i].files, GS(MSG_FILES), s);
        bn[k].ln_Name = bt[k];
        AddTail(&bl, &bn[k]);
    }
    targetl[0] = GS(MSG_TARGET_ORIGINAL); targetl[1] = GS(MSG_TARGET_DIR); targetl[2] = NULL;
    owl[0] = GS(MSG_OW_NEVER); owl[1] = GS(MSG_OW_OLDER); owl[2] = GS(MSG_OW_ALWAYS); owl[3] = NULL;
    snprintf(infotext, sizeof(infotext), "%s", GS(MSG_RESTORE_PICK));

    iw = ww - g->bor_l - g->bor_r;
    x0 = g->bor_l + pad;
    lbl = labelw(g, rlabels, 3);
    lvh = 8 * (g->fh + 1) + 4;
    if (!CreateContext(&gl)) goto out;
    prev = gl;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = g->vi;
    ng.ng_TextAttr = g->scr->Font;
    y = g->bor_t + pad + g->fh + 2;
    ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad; ng.ng_Height = lvh;
    prev = g_bak = mk(prev, &ng, LISTVIEW_KIND, GS(MSG_RESTORE_BACKUPS), RID_BACKUPS, PLACETEXT_ABOVE, GTLV_Labels, (IPTR)&bl, GTLV_ShowSelected, 0);
    y += lvh + pad;
    ng.ng_TopEdge = y; ng.ng_Height = g->fh + 4;
    prev = g_info = mk(prev, &ng, TEXT_KIND, NULL, 0, 0, GTTX_Text, (IPTR)infotext, GTTX_Border, TRUE);
    y += g->fh + 4 + pad;
    ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = 16 * g->cw;
    prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_FILES), RID_FILES, PLACETEXT_IN, 0, 0, 0, 0);
    y += bh + pad;
    ng.ng_LeftEdge = x0 + lbl; ng.ng_TopEdge = y; ng.ng_Width = 22 * g->cw;
    prev = g_target = mk(prev, &ng, CYCLE_KIND, GS(MSG_RESTORE_TARGET), RID_TARGET, PLACETEXT_LEFT, GTCY_Labels, (IPTR)targetl, GTCY_Active, 1);
    y += bh + pad;
    ng.ng_TopEdge = y; ng.ng_Height = rh; ng.ng_Width = iw - 2 * pad - lbl - 8 * g->cw - pad;
    prev = g_to = mk(prev, &ng, STRING_KIND, GS(MSG_RESTORE_TO), RID_TO, PLACETEXT_LEFT, GTST_String, (IPTR)"RAM:Restored", GTST_MaxChars, 255);
    ng.ng_LeftEdge = x0 + iw - 2 * pad - 8 * g->cw; ng.ng_Width = 8 * g->cw; ng.ng_Height = bh;
    prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_PICK), RID_TOPICK, PLACETEXT_IN, 0, 0, 0, 0);
    y += rh + pad;
    ng.ng_LeftEdge = x0 + lbl; ng.ng_TopEdge = y; ng.ng_Width = 22 * g->cw; ng.ng_Height = bh;
    prev = g_ow = mk(prev, &ng, CYCLE_KIND, GS(MSG_RESTORE_OVERWRITE), RID_OVERWRITE, PLACETEXT_LEFT, GTCY_Labels, (IPTR)owl, GTCY_Active, 0);
    y += bh + pad;
    {
        UWORD b3 = (iw - 4 * pad) / 3;
        ng.ng_TopEdge = y; ng.ng_Width = b3;
        ng.ng_LeftEdge = x0;            prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_CHECK), RID_CHECK, PLACETEXT_IN, 0, 0, 0, 0);
        ng.ng_LeftEdge += b3 + pad;     prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_DORESTORE), RID_RESTORE, PLACETEXT_IN, 0, 0, 0, 0);
        ng.ng_LeftEdge += b3 + pad;     prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_BTN_CLOSE), RID_CLOSE, PLACETEXT_IN, 0, 0, 0, 0);
    }
    y += bh + pad;
    if (!prev) goto out;
    {
        char title[80];
        snprintf(title, sizeof(title), GS(MSG_TITLE_RESTORE), j->name);
        w = open_win(g, title, ww, (UWORD)(y + g->bor_b), gl);
    }
    if (!w) goto out;
    cur = 0;
    tag_set(g_bak, w, GTLV_Selected, 0);

    while (!done) {
        struct IntuiMessage *m;
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) { done = TRUE; break; }
            if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); continue; }
            if (cls != IDCMP_GADGETUP) continue;
            switch (gad->GadgetID) {
            case RID_BACKUPS:
                if (cur != code) {
                    cur = code;
                    while (rules->nrules) job_remove_rule(rules, rules->rules[0].path);
                    def_include = TRUE;
                }
                break;
            case RID_FILES: {
                LONG bi = l.n - 1 - cur;
                CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
                ULONG cnt;
                if (!h || cur < 0) { if (h) mem_free(h); break; }
                repo_catpath(jobdir, &l.b[bi], catpath, AB_PATHLEN);
                if (cat_peek(catpath, h, &cnt)) {
                    memset(b, 0, sizeof(*b));
                    b->g = g;
                    b->rules = rules;
                    b->catpath = catpath;
                    b->nroots = h->nsrc;
                    for (i = 0; i < h->nsrc; i++) ab_strlcpy(b->roots[i], h->src[i].spec, sizeof(b->roots[0]));
                    browse(g, b, GS(MSG_TITLE_MARK), &def_include);
                    drain(w);
                    snprintf(infotext, sizeof(infotext), GS(def_include ? MSG_RESTORE_MARKED_ALL : MSG_RESTORE_MARKED), (LONG)rules->nrules);
                    tag_set(g_info, w, GTTX_Text, (IPTR)infotext);
                }
                mem_free(h);
                break;
            }
            case RID_TOPICK: {
                char p[256];
                if (pick_drawer(w, GS(MSG_ASL_TARGET), gad_string(g_to), p, sizeof(p))) {
                    tag_set(g_to, w, GTST_String, (IPTR)p);
                    tag_set(g_target, w, GTCY_Active, 1);
                }
                break;
            }
            case RID_CHECK:
            case RID_RESTORE: {
                RestoreOpts o;
                struct GRep gr;
                LONG rc, bi = l.n - 1 - cur;
                char msg[200];
                BOOL original = gad_cycle(g_target, w) == 0;
                if (cur < 0) break;
                if (gad->GadgetID == RID_RESTORE && original) {
                    if (!ask(w, GS(MSG_ASK_ORIGINAL), GS(MSG_ASK_YESNO))) break;
                }
                memset(&o, 0, sizeof(o));
                o.jobdir = jobdir;
                o.stamp = l.b[bi].stamp;
                o.sel = rules;
                o.sel_default = def_include;
                o.to = original ? NULL : gad_string(g_to);
                o.overwrite = gad_cycle(g_ow, w);
                o.check_only = gad->GadgetID == RID_CHECK;
                grep_init(&gr, g);
                busy(g, w, TRUE);
                rc = restore_run(&o, &gr.r);
                busy(g, w, FALSE);
                xpk_close();
                snprintf(msg, sizeof(msg), GS(rc == RETURN_OK ? MSG_DONE_OK : rc == RETURN_WARN ? MSG_DONE_WARN : MSG_DONE_ERR),
                         gr.r.warnings, gr.r.errors);
                set_status(g, msg);
                if (g->quit) done = TRUE;
                else if (!o.check_only) tell(w, msg);
                break;
            }
            case RID_CLOSE:
                done = TRUE;
                break;
            }
        }
    }
out:
    if (w) CloseWindow(w);
    if (gl) FreeGadgets(gl);
    if (bn) FreeVec(bn);
    if (bt) FreeVec(bt);
    if (listed) repo_free(&l);
    if (j) { job_free(j); FreeVec(j); }
    if (rules) { job_free(rules); FreeVec(rules); }
    if (b) FreeVec(b);
    if (jobdir) FreeVec(jobdir);
    drain(g->win);
}

/* ------------------------------------------------------------------ */
/* main window actions                                                 */
/* ------------------------------------------------------------------ */
static void run_backup(struct Gui *g, LONG mode)
{
    Job *j;
    struct GRep gr;
    BackupStats st;
    LONG rc;
    char msg[200];
    if (g->sel < 0 || g->sel >= g->njobs) { set_status(g, GS(MSG_STATUS_PICKJOB)); return; }
    j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    if (!j) return;
    if (!job_load_named(j, g->jobname[g->sel])) { tell(g->win, GS(MSG_ERR_LOADJOB)); FreeVec(j); return; }
    grep_init(&gr, g);
    busy(g, g->win, TRUE);
    plat_quiet(TRUE);
    rc = backup_run(j, mode, &gr.r, &st);
    plat_quiet(FALSE);
    busy(g, g->win, FALSE);
    xpk_close();
    snprintf(msg, sizeof(msg), GS(rc == RETURN_OK ? MSG_DONE_OK : rc == RETURN_WARN ? MSG_DONE_WARN : MSG_DONE_ERR),
             gr.r.warnings, gr.r.errors);
    set_status(g, msg);
    job_free(j);
    FreeVec(j);
    show_info(g);
}

static void run_verify(struct Gui *g, BOOL prune)
{
    Job *j;
    struct GRep gr;
    char jobdir[AB_PATHLEN], msg[200];
    LONG rc = RETURN_OK;
    if (g->sel < 0 || g->sel >= g->njobs) { set_status(g, GS(MSG_STATUS_PICKJOB)); return; }
    j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    if (!j) return;
    if (!job_load_named(j, g->jobname[g->sel])) { tell(g->win, GS(MSG_ERR_LOADJOB)); FreeVec(j); return; }
    job_dir(j, jobdir, sizeof(jobdir));
    if (prune) {
        char q[200];
        if (!j->keepfull) { tell(g->win, GS(MSG_PRUNE_KEEPALL)); goto out; }
        snprintf(q, sizeof(q), GS(MSG_ASK_PRUNE), (LONG)j->keepfull);
        if (!ask(g->win, q, GS(MSG_ASK_YESNO))) goto out;
    }
    grep_init(&gr, g);
    busy(g, g->win, TRUE);
    plat_quiet(TRUE);
    if (prune) {
        LONG n = repo_prune(jobdir, j->keepfull, &gr.r);
        snprintf(msg, sizeof(msg), GS(MSG_PRUNED), n);
        add_line(g, msg);
    } else {
        rc = restore_verify(jobdir, NULL, &gr.r);
    }
    plat_quiet(FALSE);
    busy(g, g->win, FALSE);
    xpk_close();
    snprintf(msg, sizeof(msg), GS(rc == RETURN_OK && !gr.r.errors ? MSG_DONE_OK : MSG_DONE_ERR), gr.r.warnings, gr.r.errors);
    set_status(g, msg);
    show_info(g);
out:
    job_free(j);
    FreeVec(j);
}

static void delete_job(struct Gui *g)
{
    char q[200];
    if (g->sel < 0 || g->sel >= g->njobs) return;
    snprintf(q, sizeof(q), GS(MSG_ASK_DELETE), g->jobname[g->sel]);
    if (!ask(g->win, q, GS(MSG_ASK_YESNO))) return;
    if (!job_delete_named(g->jobname[g->sel])) tell(g->win, GS(MSG_ERR_DELETE));
    fill_jobs(g, NULL);
}

static void toggle_scheduler(struct Gui *g)
{
    if (plat_daemon_running()) {
        plat_daemon_stop();
        plat_delay(60);
    } else if (!plat_start_daemon()) {
        tell(g->win, GS(MSG_ERR_SCHED));
    } else {
        plat_delay(60);
    }
    update_sched_button(g);
}

static void about(struct Gui *g)
{
    char s[400];
    snprintf(s, sizeof(s), GS(MSG_ABOUT), AMIBACKUP_VERTITLE, AmiBackup_BuildStamp);
    tell(g->win, s);
}

static void handle(struct Gui *g, ULONG cls, UWORD code, struct Gadget *gad)
{
    if (cls == IDCMP_CLOSEWINDOW) { g->quit = TRUE; return; }
    if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(g->win); draw_status(g); GT_EndRefresh(g->win, TRUE); return; }
    if (cls != IDCMP_GADGETUP) return;
    switch (gad->GadgetID) {
    case GID_JOBS:    g->sel = code; show_info(g); break;
    case GID_NEW:     edit_job(g, NULL); break;
    case GID_EDIT:    if (g->sel >= 0 && g->sel < g->njobs) { char n[32]; ab_strlcpy(n, g->jobname[g->sel], sizeof(n)); edit_job(g, n); } break;
    case GID_DELETE:  delete_job(g); break;
    case GID_FULL:    run_backup(g, BK_FULL); break;
    case GID_INCR:    run_backup(g, BK_INCR); break;
    case GID_RESTORE: if (g->sel >= 0 && g->sel < g->njobs) { char n[32]; ab_strlcpy(n, g->jobname[g->sel], sizeof(n)); restore_window(g, n); } break;
    case GID_VERIFY:  run_verify(g, FALSE); break;
    case GID_PRUNE:   run_verify(g, TRUE); break;
    case GID_SCHED:   toggle_scheduler(g); break;
    case GID_ABOUT:   about(g); break;
    }
}

/* ------------------------------------------------------------------ */
/* main window                                                         */
/* ------------------------------------------------------------------ */
static BOOL build_main(struct Gui *g)
{
    struct Gadget *prev;
    struct NewGadget ng;
    UWORD pad = 4, bh, bw, iw, y, x0, lvw, lvh, i, logh;
    static const LONG row1[6] = { MSG_BTN_NEW, MSG_BTN_EDIT, MSG_BTN_DELETE, MSG_BTN_FULL, MSG_BTN_INCR, MSG_BTN_RESTORE };
    static const UWORD id1[6] = { GID_NEW, GID_EDIT, GID_DELETE, GID_FULL, GID_INCR, GID_RESTORE };
    static const LONG row2[5] = { MSG_BTN_VERIFY, MSG_BTN_PRUNE, MSG_BTN_SCHED, MSG_BTN_ABOUT, MSG_BTN_STOP };
    static const UWORD id2[5] = { GID_VERIFY, GID_PRUNE, GID_SCHED, GID_ABOUT, GID_STOP };

    g->win_w = g->scr->Width < 640 ? g->scr->Width : 640;
    g->win_h = g->scr->Height < 400 ? g->scr->Height - 2 : 400;
    iw = g->win_w - g->bor_l - g->bor_r;
    bh = g->fh + 4;
    bw = (iw - pad * 7) / 6;
    x0 = g->bor_l + pad;
    lvw = (iw - 3 * pad) / 3;
    lvh = 6 * (g->fh + 1) + 4;

    if (!CreateContext(&g->glist)) return FALSE;
    prev = g->glist;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = g->vi;
    ng.ng_TextAttr = g->scr->Font;

    y = g->bor_t + pad + g->fh + 2;
    ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = lvw; ng.ng_Height = lvh;
    prev = g->g_jobs = mk(prev, &ng, LISTVIEW_KIND, GS(MSG_MAIN_JOBS), GID_JOBS, PLACETEXT_ABOVE,
                          GTLV_Labels, (IPTR)&g->jobl, GTLV_ShowSelected, 0);
    {
        UWORD th = (lvh - 4 * 2) / 5;
        if (th < g->fh + 2) th = g->fh + 2;
        for (i = 0; i < 5; i++) {
            ng.ng_LeftEdge = x0 + lvw + pad; ng.ng_TopEdge = y + i * (th + 2);
            ng.ng_Width = iw - 3 * pad - lvw; ng.ng_Height = th;
            prev = g->g_info[i] = mk(prev, &ng, TEXT_KIND, NULL, GID_INFO, 0, GTTX_Text, (IPTR)g->info[i], 0, 0);
        }
    }
    y += lvh + pad;
    ng.ng_TopEdge = y; ng.ng_Height = bh; ng.ng_Width = bw;
    for (i = 0; i < 6; i++) {
        ng.ng_LeftEdge = x0 + i * (bw + pad);
        prev = mk(prev, &ng, BUTTON_KIND, GS(row1[i]), id1[i], PLACETEXT_IN, 0, 0, 0, 0);
    }
    y += bh + pad;
    ng.ng_TopEdge = y;
    for (i = 0; i < 5; i++) {
        ng.ng_LeftEdge = x0 + (i == 4 ? 5 : i) * (bw + pad);
        prev = mk(prev, &ng, BUTTON_KIND, GS(row2[i]), id2[i], PLACETEXT_IN, GA_Disabled, id2[i] == GID_STOP, 0, 0);
        if (id2[i] == GID_STOP) g->g_stop = prev;
        if (id2[i] == GID_SCHED) g->g_sched = prev;
    }
    y += bh + pad;
    g->status_y = g->win_h - g->bor_b - pad - g->fh;
    logh = g->status_y - pad - y;
    if (logh < 3 * (g->fh + 1) + 4) logh = 3 * (g->fh + 1) + 4;
    ng.ng_LeftEdge = x0; ng.ng_TopEdge = y; ng.ng_Width = iw - 2 * pad; ng.ng_Height = logh;
    prev = g->g_log = mk(prev, &ng, LISTVIEW_KIND, NULL, GID_LOG, 0, GTLV_Labels, (IPTR)&g->lines, GTLV_ReadOnly, TRUE);
    g->lines_attached = TRUE;
    g->log_cols = (UWORD)((ng.ng_Width - 28) / g->cw);
    if (!prev) return FALSE;
    g->win = open_win(g, AMIBACKUP_VERTITLE, g->win_w, g->win_h, g->glist);
    return g->win != NULL;
}

int gui_run(void)
{
    struct Gui *g = (struct Gui *)AllocVec(sizeof(*g), MEMF_PUBLIC | MEMF_CLEAR);
    int rc = 0;
    if (!g) return 20;
    init_list(&g->lines);
    g->sel = -1;
    g->scr = LockPubScreen(NULL);
    if (!g->scr) { FreeVec(g); return 20; }
    g->vi = GetVisualInfoA(g->scr, NULL);
    if (!g->vi) { rc = 20; goto done; }
    g->fh = g->scr->Font->ta_YSize;
    g->baseline = g->scr->RastPort.Font ? g->scr->RastPort.Font->tf_Baseline : g->fh - 2;
    g->cw = g->scr->RastPort.Font ? g->scr->RastPort.Font->tf_XSize : 8;
    if (!g->cw) g->cw = 8;
    g->bor_l = g->scr->WBorLeft;
    g->bor_t = (UWORD)(g->scr->WBorTop + g->fh + 1);
    g->bor_r = g->scr->WBorRight;
    g->bor_b = g->scr->WBorBottom;

    fill_jobs(g, NULL);
    if (!build_main(g)) { rc = 20; goto done; }
    fill_jobs(g, NULL);
    update_sched_button(g);
    add_line(g, GS(MSG_WELCOME));

    while (!g->quit) {
        struct IntuiMessage *m;
        WaitPort(g->win->UserPort);
        while ((m = GT_GetIMsg(g->win->UserPort)) != NULL) {
            ULONG cls = m->Class;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            handle(g, cls, code, gad);
            if (g->quit) break;
        }
    }
done:
    if (g->win) {
        struct Node *n, *next;
        lines_detach(g);
        for (n = g->lines.lh_Head; (next = n->ln_Succ) != NULL; n = next) FreeVec(n);
        CloseWindow(g->win);
    }
    if (g->glist) FreeGadgets(g->glist);
    if (g->vi) FreeVisualInfo(g->vi);
    UnlockPubScreen(NULL, g->scr);
    FreeVec(g);
    return rc;
}

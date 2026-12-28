/*
 * gui.c - the GadTools windows.
 *
 *   main window   jobs | job information
 *                 New  Edit  Delete  Full backup  Incremental  Restore...
 *                 Verify  Prune  Scheduler  View log  Import...  About  Stop
 *                 log, progress bar, status line
 *   job editor    settings of one job (docs/FORMAT.md 6); resizable, on
 *                 pages when it is too small for all of them
 *   file browser  include / exclude paths, a directory at a time
 *   restore       pick a backup, mark what to restore, where to
 *   find backup   backups of another installation (no job needed)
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
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include "gt_compat.h"

#include "ab.h"
#include "gui.h"
#include "seltree.h"
#include "gadwin.h"
#include "version.h"
#include "locale_support.h"



#define MAX_LINES 2000
#define MAXJOBS   64

/* ------------------------------------------------------------------ */
/* shared state                                                        */
/* ------------------------------------------------------------------ */
enum {
    GID_JOBS = 1, GID_NEW, GID_EDIT, GID_DELETE, GID_FULL, GID_INCR, GID_RESTORE,
    GID_VERIFY, GID_PRUNE, GID_SCHED, GID_ABOUT, GID_STOP, GID_LOG, GID_INFO, GID_VIEWLOG, LID_LIST, LID_CLOSE,
    GID_IMPORT
};

/* the restore window's gadgets (poll() needs RID_STOP) */
enum { RID_BACKUPS = 300, RID_FILES, RID_TARGET, RID_TO, RID_TOPICK, RID_OVERWRITE, RID_CHECK, RID_RESTORE, RID_STOP, RID_CLOSE, RID_OTHER,
       FID_LIST, FID_OPEN, FID_CANCEL, PID_LIST, PID_OLD, PID_DELETE, PID_CLOSE, LID_DELETE };

struct Line { struct Node node; char text[1]; };
struct Rest;

struct Gui {
    struct Screen *scr;
    APTR           vi;
    struct TextAttr *font;        /* the screen's, or topaz 8 when the windows do not fit with that */
    struct TextFont *tf;          /* topaz 8 if used, else NULL */
    UWORD          fh, cw, baseline, bor_l, bor_t, bor_r, bor_b;
    struct Window *win;
    struct Gadget *glist, *g_jobs, *g_info[5], *g_log, *g_stop, *g_sched;
    struct Gadget *busyinfo;      /* a sub window's text line for the progress */
    struct Gadget *busygads[5];   /* its buttons to grey out while busy, [0] = its Stop */
    struct List    jobl;
    struct Node    jobnode[MAXJOBS];
    char           jobname[MAXJOBS][32];
    LONG           njobs, sel;
    char           info[5][160];
    struct List    lines;
    ULONG          nlines, pending;
    BOOL           lines_attached;
    UWORD          log_cols, log_vis, status_y;
    UWORD          win_w, win_h;  /* the main window's size its gadgets were made for */
    char           status[200];
    LONG           permille;      /* the progress bar, -1 = empty */
    char           pfile[AB_NAMELEN], ptext[200];     /* the file, and the text for busyinfo */
    UWORD          bar_y;
    BOOL           quit, busy, stop;
    UWORD          ed_w, ed_h, rs_w, rs_h, lg_w, lg_h, fd_w, fd_h, pr_w, pr_h;    /* sizes of the job editor, restore, log,
                                                             "Backups found" and prune window once the user changed them, else 0 */
    struct Rest   *rest;          /* the restore window while it is open */
    struct Window *busywin;
};

/* the sizes of the screen's font */
static void font_sizes(struct Gui *g)
{
    struct TextFont *f = g->scr->RastPort.Font;
    g->font = g->scr->Font;
    g->fh = g->scr->Font->ta_YSize;
    g->baseline = f ? f->tf_Baseline : g->fh - 2;
    g->cw = f ? f->tf_XSize : 8;
    if (!g->cw) g->cw = 8;
}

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

static struct TextAttr topaz8 = { (STRPTR)"topaz.font", 8, 0, 0 };

/* pixel width of a string in the windows' font */
static UWORD textw(struct Gui *g, const char *s) { return (UWORD)(g->tf ? strlen(s) * 8 : TextLength(&g->scr->RastPort, (CONST_STRPTR)s, strlen(s))); }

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

/* A window with a size gadget; the caller adds the gadgets once it knows the
 * borders, and again on IDCMP_NEWSIZE. */
static struct Window *open_win_size(struct Gui *g, const char *title, UWORD w, UWORD h)
{
    struct TagItem wt[10];
    LONG i = 0;
    if (w > g->scr->Width) w = g->scr->Width;
    if (h > g->scr->Height) h = g->scr->Height;
    wt[i].ti_Tag = WA_Left;      wt[i++].ti_Data = (ULONG)((g->scr->Width - w) / 2);
    wt[i].ti_Tag = WA_Top;       wt[i++].ti_Data = (ULONG)((g->scr->Height - h) / 2);
    wt[i].ti_Tag = WA_Width;     wt[i++].ti_Data = w;
    wt[i].ti_Tag = WA_Height;    wt[i++].ti_Data = h;
    wt[i].ti_Tag = WA_Title;     wt[i++].ti_Data = (IPTR)title;
    wt[i].ti_Tag = WA_PubScreen; wt[i++].ti_Data = (IPTR)g->scr;
    wt[i].ti_Tag = WA_IDCMP;     wt[i++].ti_Data = IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_REFRESHWINDOW |
                                                   IDCMP_GADGETDOWN | IDCMP_MOUSEMOVE | IDCMP_MOUSEBUTTONS |
                                                   IDCMP_INTUITICKS | IDCMP_NEWSIZE;
    wt[i].ti_Tag = WA_Flags;     wt[i++].ti_Data = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
                                                   WFLG_ACTIVATE | WFLG_SMART_REFRESH | WFLG_SIZEGADGET | WFLG_SIZEBBOTTOM;
    wt[i].ti_Tag = TAG_DONE;     wt[i].ti_Data = 0;
    {
        struct Window *win = OpenWindowTagList(NULL, wt);
        if (win) GT_RefreshWindow(win, NULL);
        return win;
    }
}

static WORD wmax(WORD a, WORD b) { return a > b ? a : b; }

/* mk() at a place */
static struct Gadget *mkat(struct Gadget *prev, struct NewGadget *ng, ULONG kind, const char *label, UWORD id, ULONG flags,
                           WORD x, WORD y, WORD w, WORD h, ULONG t1, IPTR d1, ULONG t2, IPTR d2)
{
    ng->ng_LeftEdge = x; ng->ng_TopEdge = y; ng->ng_Width = w; ng->ng_Height = h;
    return mk(prev, ng, kind, label, id, flags, t1, d1, t2, d2);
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
    ULONG len = strlen(g->status);
    WORD x1 = (WORD)(g->win->Width - g->win->BorderRight - 1), room = (WORD)(x1 - 6 - x);
    if (x1 <= (WORD)x) return;
    while (len && TextLength(rp, (CONST_STRPTR)g->status, len) > room) len--;
    SetAPen(rp, 0);
    RectFill(rp, x, g->status_y, x1, g->status_y + g->fh - 1);
    SetAPen(rp, 1);
    SetDrMd(rp, JAM1);
    Move(rp, x, g->status_y + g->baseline);
    Text(rp, (CONST_STRPTR)g->status, len);
}

static void draw_bar(struct Gui *g)
{
    struct Window *w = g->win;
    WORD x = (WORD)(w->BorderLeft + 6);
    prog_bar(w, x, (WORD)g->bar_y, (WORD)(w->Width - w->BorderRight - 6 - x), (WORD)g->fh, (WORD)g->baseline, g->permille, g->pfile);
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
    t[1].ti_Tag = GTLV_Top;    t[1].ti_Data = g->nlines > g->log_vis ? g->nlines - g->log_vis : 0;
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

static ULONG main_fit(struct Gui *g);
static ULONG rest_fit(struct Rest *r);
static void rest_bar(struct Rest *r);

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
                if (ws[i] == g->win) { draw_bar(g); draw_status(g); }
                else if (g->rest) rest_bar(g->rest);
                GT_EndRefresh(ws[i], TRUE);
            } else if (c == IDCMP_GADGETUP && (gad->GadgetID == GID_STOP || gad->GadgetID == RID_STOP)) {
                g->stop = TRUE;
            } else if (c == IDCMP_CLOSEWINDOW) {
                g->stop = TRUE;
                if (ws[i] == g->win) g->quit = TRUE;
            }
        }
    }
    {                                             /* resized meanwhile? */
        ULONG seen = main_fit(g);
        if (seen & SEEN_CLOSE) g->quit = TRUE;
        if (g->rest) seen |= rest_fit(g->rest);
        if (seen) g->stop = TRUE;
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

static void gr_progress(Report *r, const Progress *p)       /* a few times a second */
{
    struct Gui *g = ((struct GRep *)r)->g;
    char s[200];
    prog_text(p, s, sizeof(s));
    if (p->what[0] || p->permille == 1000) ab_strlcpy(g->pfile, ab_basename(p->what), sizeof(g->pfile));
    g->permille = p->permille;
    set_status(g, s);
    draw_bar(g);
    if (g->pending) lines_attach(g);          /* the log is empty while it is detached */
    if (g->busyinfo) {
        ULONG len = strlen(s);                    /* TEXT_KIND does not clip before V39 */
        while (len && textw(g, s) > g->busyinfo->Width - 8) s[--len] = 0;
        ab_strlcpy(g->ptext, s, sizeof(g->ptext));
        tag_set(g->busyinfo, g->busywin, GTTX_Text, (IPTR)g->ptext);
    }
    if (g->rest) rest_bar(g->rest);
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
    static const UWORD ids[] = { GID_NEW, GID_EDIT, GID_DELETE, GID_FULL, GID_INCR, GID_RESTORE, GID_VERIFY, GID_PRUNE, GID_SCHED, GID_VIEWLOG, GID_IMPORT };
    struct Gadget *gad;
    g->busy = on;
    g->busywin = w;
    if (on) g->stop = FALSE;          /* kept after the run: was it stopped? */
    if (on) g->permille = -1;         /* afterwards it stays as it was */
    g->pfile[0] = 0;
    g->ptext[0] = 0;
    draw_bar(g);
    if (g->rest) rest_bar(g->rest);
    for (gad = g->glist; gad; gad = gad->NextGadget) {
        ULONG i;
        for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
            if (gad->GadgetID == ids[i]) disable(gad, g->win, on);
    }
    disable(g->g_stop, g->win, !on);
    if (w != g->win) {
        ULONG i;
        for (i = 0; i < 5; i++) if (g->busygads[i]) disable(g->busygads[i], w, i == 0 ? !on : on);
    }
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
/* the tree windows (seltree.c); also the directory picker, which     */
/* replaces asl.library's requester (its list left old lines)         */
/* ------------------------------------------------------------------ */
static void tree_env(struct Gui *g, TreeEnv *e)
{
    e->scr = g->scr; e->vi = g->vi;
    {                                    /* these always use the screen's font */
        UWORD fh = g->fh, cw = g->cw, bl = g->baseline;
        struct TextAttr *ta = g->font;
        font_sizes(g);
        e->fh = g->fh; e->cw = g->cw; e->baseline = g->baseline;
        g->fh = fh; g->cw = cw; g->baseline = bl; g->font = ta;
    }
    e->bor_l = g->bor_l; e->bor_t = g->bor_t; e->bor_r = g->bor_r; e->bor_b = g->bor_b;
}

static BOOL pick_drawer(struct Gui *g, const char *title, const char *initial, char *out, ULONG size)
{
    TreeEnv te;
    tree_env(g, &te);
    return seltree_pick(&te, title, initial, out, size);
}

/* ------------------------------------------------------------------ */
/* job editor                                                          */
/* ------------------------------------------------------------------ */
enum {
    EID_NAME = 200, EID_DEST, EID_DESTPICK, EID_SRCLIST, EID_SELECT,
    EID_PATTERN, EID_MAXKB, EID_XPK, EID_SPLIT, EID_CHECK,
    EID_SCHED, EID_TIME, EID_DAY0, EID_FULLEVERY = EID_DAY0 + 7, EID_FULLDAY, EID_KEEP, EID_CATCHUP,
    EID_SAVE, EID_CANCEL, EID_BEFORE, EID_AFTER, EID_AFTERALWAYS, EID_PAGE, EID_TITLEBAR
};

#define ED_LINES 48
#define ED_CBW   26                      /* a GadTools check box */
#define ED_PAGES 4

/* The settings, by kind.  Their values live in Ed, not in the gadgets: the
 * gadgets are made anew when the window is resized or the page changes. */
enum { ES_NAME, ES_DEST, ES_SKIP, ES_MAXKB, ES_SPLIT, ES_TIME, ES_FULLEVERY, ES_KEEP, ES_BEFORE, ES_AFTER, ES_N };
enum { EC_CHECK, EC_SCHED, EC_CATCHUP, EC_AFTERALWAYS, EC_TITLEBAR, EC_DAY0, EC_N = EC_DAY0 + 7 };
enum { EY_XPK, EY_FULLDAY, EY_N };

static const struct { UWORD id, max; LONG label; } ed_strs[ES_N] = {
    { EID_NAME, 30, MSG_ED_NAME }, { EID_DEST, 255, MSG_ED_DEST }, { EID_PATTERN, 255, MSG_ED_SKIP },
    { EID_MAXKB, 10, MSG_ED_MAXKB }, { EID_SPLIT, 5, MSG_ED_SPLIT }, { EID_TIME, 5, MSG_ED_TIME },
    { EID_FULLEVERY, 4, MSG_ED_FULLEVERY }, { EID_KEEP, 4, MSG_ED_KEEP },
    { EID_BEFORE, 255, MSG_ED_BEFORE }, { EID_AFTER, 255, MSG_ED_AFTER }
};
static const struct { UWORD id; LONG label; } ed_chks[EC_N] = {
    { EID_CHECK, MSG_ED_CHECK }, { EID_SCHED, MSG_ED_SCHED }, { EID_CATCHUP, MSG_ED_CATCHUP },
    { EID_AFTERALWAYS, MSG_ED_AFTERALWAYS }, { EID_TITLEBAR, MSG_ED_TITLEBAR },
    { EID_DAY0, MSG_DAY_MON }, { EID_DAY0 + 1, MSG_DAY_TUE }, { EID_DAY0 + 2, MSG_DAY_WED }, { EID_DAY0 + 3, MSG_DAY_THU },
    { EID_DAY0 + 4, MSG_DAY_FRI }, { EID_DAY0 + 5, MSG_DAY_SAT }, { EID_DAY0 + 6, MSG_DAY_SUN }
};

/* the gadgets there are now; NULL for those on another page */
typedef struct {
    struct Gadget *list, *str[ES_N], *chk[EC_N], *cyc[EY_N], *srcl;
} EdGads;

typedef struct {
    struct Gui    *g;
    EdGads         gd;
    char           str[ES_N][256];
    BOOL           chk[EC_N];
    LONG           cyc[EY_N];
    struct TextAttr *font;                /* the screen's, or topaz 8 on a screen too small for that */
    UWORD          fh, cw;
    BOOL           topaz, paged;
    UWORD          page;
    /* while placing gadgets */
    struct Gadget *prev;
    struct NewGadget ng;
    BOOL           dry;                   /* only measure */
    WORD           pad, rh, bh, ch;       /* gap, height of a string gadget, button, check box */
    char          *fulldayl[9], *pagel[ED_PAGES + 1];
    struct List    srcs;
    struct Node    srcnode[ED_LINES];
    char           srctext[ED_LINES][90];
    UWORD          onsrc;                 /* the sources when the editor opened */
    char           osrc[AB_MAXSRC][256];
    char           xpknames[40][6];
    char          *xpklabels[42];
    LONG           nxpk;
    char           xpkmiss[40];           /* label of a method that is not installed */
    BOOL           noxpk;                 /* there is no packer at all */
} Ed;

/* the summary list: the sources, each followed by its exceptions */
static void ed_line(Ed *e, LONG *n, const char *pfx, const char *text)
{
    if (*n >= ED_LINES) return;
    snprintf(e->srctext[*n], sizeof(e->srctext[0]), "%s%s", pfx, text);
    e->srcnode[*n].ln_Name = e->srctext[*n];
    AddTail(&e->srcs, &e->srcnode[*n]);
    (*n)++;
}

static void ed_srcs(Ed *e, Job *j)
{
    LONG i, k, n = 0;
    init_list(&e->srcs);
    if (!j->nsrc) ed_line(e, &n, "", GS(MSG_ED_NOTHING));
    for (i = 0; i < j->nsrc; i++) {
        ed_line(e, &n, "", j->src[i]);
        for (k = 0; k < j->nrules; k++)
            if (sel_covers(j->src[i], j->rules[k].path) && ab_stricmp(j->src[i], j->rules[k].path))
                ed_line(e, &n, j->rules[k].include ? "  + " : "  - ", j->rules[k].path + strlen(j->src[i]) +
                        (j->rules[k].path[strlen(j->src[i])] == '/' ? 1 : 0));
    }
    if (n == ED_LINES) {
        snprintf(e->srctext[ED_LINES - 1], sizeof(e->srctext[0]), "  %s", "...");
    }
}

/* the job's settings into the editor */
static void ed_load(Ed *e, const Job *j)
{
    LONG i;
    ab_strlcpy(e->str[ES_NAME], j->name, sizeof(e->str[0]));
    ab_strlcpy(e->str[ES_DEST], j->dest, sizeof(e->str[0]));
    ab_strlcpy(e->str[ES_SKIP], j->skip, sizeof(e->str[0]));
    ab_strlcpy(e->str[ES_BEFORE], j->before, sizeof(e->str[0]));
    ab_strlcpy(e->str[ES_AFTER], j->after, sizeof(e->str[0]));
    snprintf(e->str[ES_MAXKB], sizeof(e->str[0]), "%lu", j->maxkb);
    snprintf(e->str[ES_SPLIT], sizeof(e->str[0]), "%lu", j->splitmb);
    snprintf(e->str[ES_TIME], sizeof(e->str[0]), "%02lu:%02lu", (ULONG)(j->time / 60), (ULONG)(j->time % 60));
    snprintf(e->str[ES_FULLEVERY], sizeof(e->str[0]), "%lu", (ULONG)j->fullevery);
    snprintf(e->str[ES_KEEP], sizeof(e->str[0]), "%lu", (ULONG)j->keepfull);
    e->chk[EC_CHECK] = j->check;
    e->chk[EC_SCHED] = j->sched;
    e->chk[EC_CATCHUP] = j->catchup;
    e->chk[EC_AFTERALWAYS] = j->afteralways;
    e->chk[EC_TITLEBAR] = j->titlebar;
    for (i = 0; i < 7; i++) e->chk[EC_DAY0 + i] = (j->days & (1 << ((i + 1) % 7))) != 0;
    for (i = 0; i < e->nxpk; i++) if (!ab_stricmp(e->xpknames[i], j->xpk)) e->cyc[EY_XPK] = i + 1;
    e->cyc[EY_FULLDAY] = j->fullday < 0 ? 0 : j->fullday == 0 ? 7 : j->fullday;
}

/* what the gadgets on screen say now, into the editor */
static void ed_grab(Ed *e, struct Window *w)
{
    LONG i;
    for (i = 0; i < ES_N; i++) if (e->gd.str[i]) ab_strlcpy(e->str[i], gad_string(e->gd.str[i]), sizeof(e->str[0]));
    for (i = 0; i < EC_N; i++) if (e->gd.chk[i]) e->chk[i] = gad_checked(e->gd.chk[i], w);
    for (i = 0; i < EY_N; i++) if (e->gd.cyc[i]) e->cyc[i] = gad_cycle(e->gd.cyc[i], w);
}

/* the filter settings in the window, so the tree can grey what they skip */
static void ed_filters(Ed *e, Job *j, struct Window *w)
{
    ed_grab(e, w);
    ab_strlcpy(j->skip, e->str[ES_SKIP], sizeof(j->skip));
    j->maxkb = strtoul(e->str[ES_MAXKB], NULL, 10);
}

static BOOL ed_src_changed(Ed *e, Job *j)
{
    LONG i, k;
    if (e->onsrc != j->nsrc) return TRUE;
    for (i = 0; i < j->nsrc; i++) {
        BOOL found = FALSE;
        for (k = 0; k < e->onsrc; k++) if (!ab_stricmp(e->osrc[k], j->src[i])) found = TRUE;
        if (!found) return TRUE;
    }
    return FALSE;
}

static void ed_refresh_srcs(Ed *e, Job *j, struct Window *w)
{
    if (e->gd.srcl) tag_set(e->gd.srcl, w, GTLV_Labels, (IPTR)~0UL);
    ed_srcs(e, j);
    if (e->gd.srcl) tag_set(e->gd.srcl, w, GTLV_Labels, (IPTR)&e->srcs);
}

/* The settings into the job.  FALSE: err says what is wrong, *page is the
 * page it is on. */
static BOOL ed_read(Ed *e, Job *j, struct Window *w, char *err, ULONG errsize, UWORD *page)
{
    LONG i, x;
    ed_grab(e, w);
    *page = 2;
    ab_strlcpy(j->name, e->str[ES_NAME], sizeof(j->name));
    ab_trim(j->name);
    ab_strlcpy(j->dest, e->str[ES_DEST], sizeof(j->dest));
    ab_trim(j->dest);
    ab_strlcpy(j->skip, e->str[ES_SKIP], sizeof(j->skip));
    j->maxkb = strtoul(e->str[ES_MAXKB], NULL, 10);
    x = e->cyc[EY_XPK];
    ab_strlcpy(j->xpk, x > 0 && x <= e->nxpk ? e->xpknames[x - 1] : "", sizeof(j->xpk));
    j->splitmb = strtoul(e->str[ES_SPLIT], NULL, 10);
    if (j->splitmb < 1) j->splitmb = 1;
    if (j->splitmb > 2047) j->splitmb = 2047;
    j->check = e->chk[EC_CHECK];
    j->sched = e->chk[EC_SCHED];
    {
        char *end;
        ULONG h = strtoul(e->str[ES_TIME], &end, 10), m = 0;
        if (*end == ':') m = strtoul(end + 1, NULL, 10);
        if (h > 23 || m > 59 || (*end && *end != ':')) { ab_strlcpy(err, GS(MSG_ERR_TIME), errsize); return FALSE; }
        j->time = (UWORD)(h * 60 + m);
    }
    j->days = 0;
    for (i = 0; i < 7; i++) if (e->chk[EC_DAY0 + i]) j->days |= (UBYTE)(1 << ((i + 1) % 7));
    j->fullevery = (UWORD)strtoul(e->str[ES_FULLEVERY], NULL, 10);
    x = e->cyc[EY_FULLDAY];
    j->fullday = (WORD)(x == 0 ? -1 : (x % 7));          /* labels: Any, Mon..Sun */
    j->keepfull = (UWORD)strtoul(e->str[ES_KEEP], NULL, 10);
    j->catchup = e->chk[EC_CATCHUP];
    ab_strlcpy(j->before, e->str[ES_BEFORE], sizeof(j->before));
    ab_trim(j->before);
    ab_strlcpy(j->after, e->str[ES_AFTER], sizeof(j->after));
    ab_trim(j->after);
    j->afteralways = e->chk[EC_AFTERALWAYS];
    j->titlebar = e->chk[EC_TITLEBAR];
    *page = 0;
    if (!job_valid_name(j->name)) { ab_strlcpy(err, GS(MSG_ERR_NAME), errsize); return FALSE; }
    if (!j->dest[0]) { ab_strlcpy(err, GS(MSG_ERR_DEST), errsize); return FALSE; }
    if (!j->nsrc) { ab_strlcpy(err, GS(MSG_ERR_NOSRC), errsize); return FALSE; }
    return TRUE;
}

/* --- layout ---------------------------------------------------------
 * Everything on one page, in two columns with the scripts below; in a
 * window too small for that, one of ED_PAGES pages chosen with a cycle
 * gadget.  Extra height goes to the list, extra width to the columns.
 * The ed_sec_* functions place one group of settings from y down and
 * return the y below it; with e->dry they only measure. */
static WORD ed_tw(Ed *e, const char *s) { return (WORD)(e->topaz ? strlen(s) * 8 : textw(e->g, s)); }

static WORD ed_labels(Ed *e, const LONG *ids, LONG n)
{
    WORD m = 0;
    while (n-- > 0) { WORD w = ed_tw(e, GS(ids[n])); if (w > m) m = w; }
    return (WORD)(m + 8);
}

static struct Gadget *ed_mk(Ed *e, ULONG kind, const char *label, UWORD id, ULONG flags, WORD x, WORD y, WORD w, WORD h,
                            ULONG t1, IPTR d1, ULONG t2, IPTR d2)
{
    if (e->dry) return NULL;
    e->ng.ng_LeftEdge = x; e->ng.ng_TopEdge = y; e->ng.ng_Width = w; e->ng.ng_Height = h;
    e->prev = mk(e->prev, &e->ng, kind, label, id, flags, t1, d1, t2, d2);
    return e->prev;
}

static void ed_str(Ed *e, LONG n, ULONG flags, WORD x, WORD y, WORD w)
{
    e->gd.str[n] = ed_mk(e, STRING_KIND, GS(ed_strs[n].label), ed_strs[n].id, flags, x, y, w, e->rh,
                         GTST_String, (IPTR)e->str[n], GTST_MaxChars, ed_strs[n].max);
}

static void ed_chk(Ed *e, LONG n, WORD x, WORD y)
{
    e->gd.chk[n] = ed_mk(e, CHECKBOX_KIND, GS(ed_chks[n].label), ed_chks[n].id, PLACETEXT_RIGHT, x, y, ED_CBW, e->ch,
                         GTCB_Checked, e->chk[n], 0, 0);
}

static void ed_btn(Ed *e, LONG label, UWORD id, WORD x, WORD y, WORD w)
{
    ed_mk(e, BUTTON_KIND, GS(label), id, PLACETEXT_IN, x, y, w, e->bh, 0, 0, 0, 0);
}

static const LONG ed_llabels[] = { MSG_ED_NAME, MSG_ED_DEST, MSG_ED_MAXKB, MSG_ED_XPK, MSG_ED_SPLIT };
static const LONG ed_rlabels[] = { MSG_ED_TIME, MSG_ED_FULLEVERY, MSG_ED_FULLDAY, MSG_ED_KEEP };
static const LONG ed_slabels[] = { MSG_ED_BEFORE, MSG_ED_AFTER };

static WORD ed_sec_files(Ed *e, WORD x, WORD y, WORD w, WORD listh)
{
    WORD lbl = ed_labels(e, ed_llabels, 5), pw = (WORD)(ed_tw(e, GS(MSG_BTN_PICK)) + 2 * e->cw);
    ed_str(e, ES_NAME, PLACETEXT_LEFT, x + lbl, y, w - lbl);
    y += e->rh + e->pad;
    ed_str(e, ES_DEST, PLACETEXT_LEFT, x + lbl, y, w - lbl - pw - e->pad);
    ed_btn(e, MSG_BTN_PICK, EID_DESTPICK, x + w - pw, y + (e->rh - e->bh) / 2, pw);
    y += e->rh + e->pad + e->fh + 2;
    e->gd.srcl = ed_mk(e, LISTVIEW_KIND, GS(MSG_ED_SOURCES), EID_SRCLIST, PLACETEXT_ABOVE, x, y, w, listh,
                       GTLV_Labels, (IPTR)&e->srcs, GTLV_ReadOnly, TRUE);
    y += listh + e->pad;
    ed_btn(e, MSG_BTN_CHOOSE, EID_SELECT, x, y, w);
    return (WORD)(y + e->bh + e->pad);
}

static WORD ed_sec_options(Ed *e, WORD x, WORD y, WORD w)
{
    WORD lbl = ed_labels(e, ed_llabels, 5);
    ed_str(e, ES_MAXKB, PLACETEXT_LEFT, x + lbl, y, w - lbl);
    y += e->rh + e->pad;
    e->gd.cyc[EY_XPK] = ed_mk(e, CYCLE_KIND, GS(MSG_ED_XPK), EID_XPK, PLACETEXT_LEFT, x + lbl, y, w - lbl, e->bh,
                              GTCY_Labels, (IPTR)e->xpklabels, GTCY_Active, (IPTR)e->cyc[EY_XPK]);
    y += e->bh + e->pad;
    ed_str(e, ES_SPLIT, PLACETEXT_LEFT, x + lbl, y, w - lbl);
    y += e->rh + e->pad;
    ed_chk(e, EC_CHECK, x, y);
    return (WORD)(y + e->ch + e->pad);
}

static WORD ed_sec_sched(Ed *e, WORD x, WORD y, WORD w)
{
    WORD lbl = ed_labels(e, ed_rlabels, 4), i;
    ed_chk(e, EC_SCHED, x, y);
    y += e->ch + e->pad;
    ed_str(e, ES_TIME, PLACETEXT_LEFT, x + lbl, y, 8 * e->cw);
    y += e->rh + e->pad;
    for (i = 0; i < 7; i++) ed_chk(e, EC_DAY0 + i, x + (i % 4) * (w / 4), y + (i / 4) * (e->ch + e->pad));
    y += 2 * (e->ch + e->pad);
    ed_str(e, ES_FULLEVERY, PLACETEXT_LEFT, x + lbl, y, 8 * e->cw);
    y += e->rh + e->pad;
    e->gd.cyc[EY_FULLDAY] = ed_mk(e, CYCLE_KIND, GS(MSG_ED_FULLDAY), EID_FULLDAY, PLACETEXT_LEFT, x + lbl, y, w - lbl, e->bh,
                                  GTCY_Labels, (IPTR)e->fulldayl, GTCY_Active, (IPTR)e->cyc[EY_FULLDAY]);
    y += e->bh + e->pad;
    ed_str(e, ES_KEEP, PLACETEXT_LEFT, x + lbl, y, 8 * e->cw);
    y += e->rh + e->pad;
    ed_chk(e, EC_CATCHUP, x, y);
    return (WORD)(y + e->ch + e->pad);
}

/* the skip list, its label above it: ".lha, .jpg, #?.bak" */
static WORD ed_sec_skip(Ed *e, WORD x, WORD y, WORD w)
{
    y += e->fh + 6;                                        /* GadTools puts the label 4 above */
    ed_str(e, ES_SKIP, PLACETEXT_ABOVE, x, y, w);
    y += e->rh + e->pad;
    ed_chk(e, EC_TITLEBAR, x, y);
    return (WORD)(y + e->ch + e->pad);
}

/* the job's scripts: %j job, %t type, %r result (docs/FORMAT.md 6) */
static WORD ed_sec_scripts(Ed *e, WORD x, WORD y, WORD w)
{
    WORD lbl = ed_labels(e, ed_slabels, 2);
    ed_str(e, ES_BEFORE, PLACETEXT_LEFT, x + lbl, y, w - lbl);
    y += e->rh + e->pad;
    ed_str(e, ES_AFTER, PLACETEXT_LEFT, x + lbl, y, w - lbl);
    y += e->rh + e->pad;
    ed_chk(e, EC_AFTERALWAYS, x + lbl, y);
    return (WORD)(y + e->ch + e->pad);
}

static void ed_metrics(Ed *e, WORD pad)
{
    e->pad = pad;
    e->rh = e->fh + 6; e->bh = e->fh + 4; e->ch = e->fh + 3;
}

/* narrowest useful left and right column */
static void ed_colwidths(Ed *e, WORD *l, WORD *r)
{
    WORD m, i, lbl = ed_labels(e, ed_llabels, 5);
    m = (WORD)(lbl + ed_tw(e, GS(MSG_BTN_PICK)) + 14 * e->cw + e->pad);
    m = wmax(m, ed_tw(e, GS(MSG_BTN_CHOOSE)) + 2 * e->cw);
    m = wmax(m, ed_tw(e, GS(MSG_ED_CHECK)) + ED_CBW + 10);
    *l = m;
    m = 0;
    for (i = 0; i < 7; i++) m = wmax(m, ed_tw(e, GS(ed_chks[EC_DAY0 + i].label)));
    m = (WORD)(4 * (m + ED_CBW + 14));
    m = wmax(m, ed_labels(e, ed_rlabels, 4) + ed_tw(e, GS(MSG_FULLDAY_ANY)) + 36);
    m = wmax(m, ed_tw(e, GS(MSG_ED_SCHED)) + ED_CBW + 10);
    m = wmax(m, ed_tw(e, GS(MSG_ED_CATCHUP)) + ED_CBW + 10);
    m = wmax(m, ed_tw(e, GS(MSG_ED_SKIP)));
    m = wmax(m, ed_tw(e, GS(MSG_ED_TITLEBAR)) + ED_CBW + 10);
    *r = m;
}

/* the space inside the borders a layout needs, with a list of `rows` lines */
static void ed_need(Ed *e, BOOL paged, WORD pad, WORD rows, WORD *w, WORD *h)
{
    WORD l, r, s, a, b, listh = (WORD)(rows * (e->fh + 1) + 4);
    BOOL dry = e->dry;
    e->dry = TRUE;
    ed_metrics(e, pad);
    ed_colwidths(e, &l, &r);
    s = (WORD)(ed_labels(e, ed_slabels, 2) + ed_tw(e, GS(MSG_ED_AFTERALWAYS)) + ED_CBW + 10);
    if (paged) {
        a = wmax(l, r);
        for (b = 0; b < ED_PAGES; b++) a = wmax(a, ed_tw(e, e->pagel[b]) + 36);
        *w = (WORD)(wmax(a, s) + 2 * pad);
        a = wmax(ed_sec_files(e, 0, 0, l, listh), ed_sec_skip(e, 0, ed_sec_options(e, 0, 0, l), l));
        a = wmax(a, ed_sec_sched(e, 0, 0, r));
        a = wmax(a, ed_sec_scripts(e, 0, 0, l));
        a += e->bh + pad;                                  /* the page gadget */
    } else {
        *w = (WORD)(wmax(l + r + 3 * pad, s) + 2 * pad);
        a = wmax(ed_sec_options(e, 0, ed_sec_files(e, 0, 0, l, listh), l), ed_sec_skip(e, 0, ed_sec_sched(e, 0, 0, r), r));
        a = (WORD)(ed_sec_scripts(e, 0, a + pad, l));
    }
    *h = (WORD)(pad + a + e->bh + pad);                    /* and Save / Cancel */
    e->dry = dry;
}

/* the most spacious gap a layout fits with in iw x ih; 0: it does not */
static WORD ed_fit(Ed *e, BOOL paged, WORD iw, WORD ih)
{
    WORD pad, w, h;
    for (pad = e->fh >= 12 ? 6 : 4; pad >= 2; pad -= 2) {
        ed_need(e, paged, pad, 3, &w, &h);
        if (w <= iw && h <= ih) return pad;
    }
    return 0;
}

/* Make the gadgets for the window's present size, and swap them in.
 * FALSE: out of memory, the old ones are still there. */
static BOOL ed_layout(Ed *e, struct Window *w, BOOL *closed)
{
    EdGads old = e->gd;
    WORD x = w->BorderLeft, y = w->BorderTop, pad, nw, nh, rows3, listh, cw, bw;
    WORD iw = (WORD)(w->Width - w->BorderLeft - w->BorderRight), ih = (WORD)(w->Height - w->BorderTop - w->BorderBottom), by;

    if (old.list) ed_grab(e, w);
    pad = ed_fit(e, FALSE, iw, ih);
    e->paged = pad == 0;
    if (e->paged) pad = ed_fit(e, TRUE, iw, ih);
    if (!pad) pad = 2;
    ed_need(e, e->paged, pad, 3, &nw, &nh);                /* sets the metrics too */
    rows3 = (WORD)(3 * (e->fh + 1) + 4);

    memset(&e->gd, 0, sizeof(e->gd));
    memset(&e->ng, 0, sizeof(e->ng));
    e->ng.ng_VisualInfo = e->g->vi;
    e->ng.ng_TextAttr = e->font;
    e->dry = FALSE;
    e->prev = CreateContext(&e->gd.list);
    cw = (WORD)(iw - 2 * pad);
    by = (WORD)(y + wmax(ih, nh) - pad - e->bh);         /* Save / Cancel at the bottom */
    x += pad;
    y += pad;
    if (e->paged) {
        ed_mk(e, CYCLE_KIND, NULL, EID_PAGE, 0, x, y, cw, e->bh, GTCY_Labels, (IPTR)e->pagel, GTCY_Active, e->page);
        y += e->bh + pad;
        switch (e->page) {
        case 0:
            e->dry = TRUE;
            listh = (WORD)(by - (ed_sec_files(e, x, y, cw, rows3) - rows3));
            e->dry = FALSE;
            ed_sec_files(e, x, y, cw, listh);
            break;
        case 1:  ed_sec_skip(e, x, ed_sec_options(e, x, y, cw), cw); break;
        case 2:  ed_sec_sched(e, x, y, cw); break;
        default: ed_sec_scripts(e, x, y, cw); break;
        }
    } else {
        WORD l, r, sy, spare;
        ed_colwidths(e, &l, &r);
        spare = (WORD)(cw - 3 * pad - l - r);
        l += spare / 2;
        r = (WORD)(cw - 3 * pad - l);
        e->dry = TRUE;
        sy = (WORD)(by - ed_sec_scripts(e, x, 0, cw));      /* the scripts just above the buttons */
        listh = (WORD)(sy - pad - (ed_sec_options(e, x, ed_sec_files(e, x, y, l, rows3), l) - rows3));
        e->dry = FALSE;
        ed_sec_options(e, x, ed_sec_files(e, x, y, l, listh), l);
        ed_sec_skip(e, x + l + 3 * pad, ed_sec_sched(e, x + l + 3 * pad, y, r), r);
        ed_sec_scripts(e, x, sy, cw);
    }
    bw = (WORD)(wmax(ed_tw(e, GS(MSG_BTN_SAVE)), ed_tw(e, GS(MSG_BTN_CANCEL))) + 4 * e->cw);
    ed_btn(e, MSG_BTN_SAVE, EID_SAVE, x, by, bw);
    ed_btn(e, MSG_BTN_CANCEL, EID_CANCEL, x + cw - bw, by, bw);
    if (!e->prev) {
        if (e->gd.list) FreeGadgets(e->gd.list);
        e->gd = old;
        return FALSE;
    }

    if (swap_gads(w, old.list, e->gd.list, 0) & SEEN_CLOSE) *closed = TRUE;
    return TRUE;
}

/* Open the editor window: the size the user gave it last, or one that
 * suits the font; never larger than the screen. */
static struct Window *ed_open(Ed *e, const char *title)
{
    struct Gui *g = e->g;
    struct Window *w;
    WORD bx = (WORD)(g->bor_l + g->bor_r), by = (WORD)(g->bor_t + wmax(g->bor_b, 10)), nw, nh, ww, wh, pad;
    WORD sw = g->scr->Width, sh = g->scr->Height;

    e->font = g->font; e->fh = g->fh; e->cw = g->cw;
    if (!ed_fit(e, FALSE, sw - bx, sh - by) && !ed_fit(e, TRUE, sw - bx, sh - by)) {
        e->topaz = TRUE;
        e->font = &topaz8; e->fh = 8; e->cw = 8;
    }
    pad = ed_fit(e, FALSE, sw - bx, sh - by);
    ed_need(e, pad == 0, pad ? pad : 4, 6, &nw, &nh);
    ww = wmax(nw + nw / 8 + bx, 640);
    wh = (WORD)(nh + by);
    if (g->ed_w) { ww = g->ed_w; wh = g->ed_h; }
    w = open_win_size(g, title, ww, wh);
    if (!w) return NULL;
    ed_need(e, TRUE, 2, 3, &nw, &nh);
    set_limits(w, nw, nh);
    return w;
}

/* Returns TRUE if the job was saved. */
static BOOL edit_job(struct Gui *g, const char *name)
{
    Ed *e = (Ed *)AllocVec(sizeof(Ed), MEMF_PUBLIC | MEMF_CLEAR);
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    struct Window *w = NULL;
    char oldname[32];
    BOOL saved = FALSE, done = FALSE;
    LONG i;

    if (!e || !j) goto out;
    e->g = g;
    if (name) { if (!job_load_named(j, name)) { tell(g->win, GS(MSG_ERR_LOADJOB)); goto out; } }
    else job_init(j);
    ab_strlcpy(oldname, name ? name : "", sizeof(oldname));

    e->fulldayl[0] = (char *)GS(MSG_FULLDAY_ANY);
    for (i = 0; i < 7; i++) e->fulldayl[i + 1] = (char *)GS(ed_chks[EC_DAY0 + i].label);
    e->pagel[0] = (char *)GS(MSG_ED_PAGE1); e->pagel[1] = (char *)GS(MSG_ED_PAGE2);
    e->pagel[2] = (char *)GS(MSG_ED_PAGE3); e->pagel[3] = (char *)GS(MSG_ED_PAGE4);
    e->xpklabels[0] = GS(MSG_XPK_NONE);
    xpk_close();                          /* look again: it may be installed by now */
    e->nxpk = xpk_methods(e->xpknames, 40);
    e->noxpk = e->nxpk == 0;
    if (e->noxpk) e->xpklabels[0] = GS(MSG_XPK_NONE_NEEDS);
    {
        LONG have = -1;
        for (i = 0; i < e->nxpk; i++) { e->xpklabels[i + 1] = e->xpknames[i]; if (!ab_stricmp(e->xpknames[i], j->xpk)) have = i; }
        if (j->xpk[0] && have < 0 && e->nxpk < 40) {           /* method not installed: keep it */
            ab_strlcpy(e->xpknames[e->nxpk], j->xpk, 6);
            snprintf(e->xpkmiss, sizeof(e->xpkmiss), GS(MSG_XPK_MISSING), j->xpk);
            e->xpklabels[e->nxpk + 1] = e->xpkmiss;
            e->nxpk++;
        }
        e->xpklabels[e->nxpk + 1] = NULL;
    }
    ed_srcs(e, j);
    ed_load(e, j);
    e->onsrc = j->nsrc;
    memcpy(e->osrc, j->src, sizeof(e->osrc));

    w = ed_open(e, name ? GS(MSG_TITLE_EDIT) : GS(MSG_TITLE_NEW));
    if (!w || !ed_layout(e, w, &done)) goto out;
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
            if (cls == IDCMP_NEWSIZE) {
                g->ed_w = w->Width; g->ed_h = w->Height;
                ed_layout(e, w, &done);
                continue;
            }
            if (cls != IDCMP_GADGETUP) continue;
            switch (gad->GadgetID) {
            case EID_PAGE: {
                UWORD was = e->page;
                e->page = code < ED_PAGES ? code : 0;
                if (!ed_layout(e, w, &done)) e->page = was;
                break;
            }
            case EID_XPK:
                if (e->noxpk) tell(w, GS(MSG_XPK_NEEDED));
                break;
            case EID_DESTPICK: {
                char p[256];
                if (pick_drawer(g, GS(MSG_ASL_DEST), gad_string(e->gd.str[ES_DEST]), p, sizeof(p)))
                    tag_set(e->gd.str[ES_DEST], w, GTST_String, (IPTR)p);
                break;
            }
            case EID_SELECT: {
                TreeEnv te;
                tree_env(g, &te);
                ed_filters(e, j, w);
                if (seltree_job(&te, j)) ed_refresh_srcs(e, j, w);
                break;
            }
            case EID_SAVE: {
                char err[160];
                UWORD page;
                if (!ed_read(e, j, w, err, sizeof(err), &page)) {
                    tell(w, err);
                    if (e->paged && page != e->page) { e->page = page; ed_layout(e, w, &done); }
                    break;
                }
                if (ab_stricmp(oldname, j->name)) {
                    char p[AB_PATHLEN];
                    job_path(j->name, p, sizeof(p));
                    if (plat_exists(p)) { tell(w, GS(MSG_ERR_EXISTS)); break; }
                }
                if (oldname[0] && e->onsrc && ed_src_changed(e, j)) tell(w, GS(MSG_ED_SRCCHANGED));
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
    if (e && e->gd.list) FreeGadgets(e->gd.list);
    if (j) { if (saved) fill_jobs(g, j->name); job_free(j); FreeVec(j); }
    if (e) FreeVec(e);
    drain(g->win);
    return saved;
}

/* ------------------------------------------------------------------ */
/* restore window                                                      */
/* ------------------------------------------------------------------ */

/* Several job directories were found: which one?  Returns its number or -1. */
static LONG choose_backup(struct Gui *g, char (*path)[FOUND_PATHLEN], LONG n)
{
    struct Node *nodes = (struct Node *)AllocVec(sizeof(struct Node) * (ULONG)n, MEMF_PUBLIC | MEMF_CLEAR);
    struct Gadget *gl = NULL;
    struct Window *w;
    struct List l;
    WORD pad = 4, bh = g->fh + 4, ww, wh, lw = 0, lh = 0;
    WORD bw = (WORD)(wmax(textw(g, GS(MSG_BTN_OPENBAK)), textw(g, GS(MSG_BTN_CANCEL))) + 6 * g->cw);
    LONG i, cur = 0, res = -1;
    BOOL done = FALSE;

    if (!nodes) return -1;
    init_list(&l);
    for (i = 0; i < n; i++) { nodes[i].ln_Name = path[i]; AddTail(&l, &nodes[i]); }
    ww = wmax(500, 50 * g->cw);
    wh = (WORD)(g->bor_t + wmax(g->bor_b, 10) + 3 * pad + 8 * (g->fh + 1) + 4 + bh);
    if (g->fd_w) { ww = g->fd_w; wh = g->fd_h; }
    w = open_win_size(g, GS(MSG_FIND_FOUND), ww, wh);
    if (!w) goto out;
    set_limits(w, (WORD)(2 * bw + 3 * pad), (WORD)(3 * pad + 3 * (g->fh + 1) + 4 + bh));
    while (!done) {
        struct IntuiMessage *m;
        if (w->Width != lw || w->Height != lh) {          /* new, or resized */
            struct Gadget *ngl = NULL, *p, *list;
            struct NewGadget ng;
            WORD x = (WORD)(w->BorderLeft + pad), y = (WORD)(w->BorderTop + pad), cw, h;
            lw = w->Width; lh = w->Height;
            cw = (WORD)(lw - w->BorderLeft - w->BorderRight - 2 * pad);
            h = (WORD)(lh - w->BorderTop - w->BorderBottom - 3 * pad - bh);
            p = CreateContext(&ngl);
            memset(&ng, 0, sizeof(ng));
            ng.ng_VisualInfo = g->vi;
            ng.ng_TextAttr = g->font;
            p = list = mkat(p, &ng, LISTVIEW_KIND, NULL, FID_LIST, 0, x, y, cw, h, GTLV_Labels, (IPTR)&l, GTLV_ShowSelected, 0);
            y += h + pad;
            p = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_OPENBAK), FID_OPEN, PLACETEXT_IN, x, y, bw, bh, 0, 0, 0, 0);
            p = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_CANCEL), FID_CANCEL, PLACETEXT_IN, x + cw - bw, y, bw, bh, 0, 0, 0, 0);
            if (!p) {                                     /* out of memory */
                if (ngl) FreeGadgets(ngl);
                if (!gl) break;
            } else {
                if (swap_gads(w, gl, ngl, 0) & SEEN_CLOSE) done = TRUE;
                gl = ngl;
                tag_set(list, w, GTLV_Selected, (IPTR)cur);
                if (done) break;
            }
        }
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) done = TRUE;
            else if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); }
            else if (cls == IDCMP_NEWSIZE) { g->fd_w = w->Width; g->fd_h = w->Height; break; }
            else if (cls == IDCMP_GADGETUP) {
                if (gad->GadgetID == FID_LIST) cur = code;
                else if (gad->GadgetID == FID_OPEN) { res = cur; done = TRUE; }
                else if (gad->GadgetID == FID_CANCEL) done = TRUE;
            }
        }
    }
out:
    if (w) CloseWindow(w);
    if (gl) FreeGadgets(gl);
    FreeVec(nodes);
    return res;
}

/* Ask for a disk or directory and find the job directory in it, for
 * backups this installation has no job for (after a reinstall, or from
 * another machine).  win: the window to put requesters on. */
#define MAXFOUND 32
static BOOL find_backup(struct Gui *g, struct Window *win, char *jobdir, ULONG size)
{
    char (*found)[FOUND_PATHLEN] = AllocVec(FOUND_PATHLEN * MAXFOUND, MEMF_PUBLIC | MEMF_CLEAR);
    char *dir = (char *)AllocVec(AB_PATHLEN, MEMF_PUBLIC | MEMF_CLEAR);
    BOOL ok = FALSE;
    while (found && dir && pick_drawer(g, GS(MSG_FIND_TITLE), dir, dir, AB_PATHLEN) && dir[0]) {
        char msg[FOUND_PATHLEN + 120];
        LONG n, i;
        if (strlen(dir) >= FOUND_PATHLEN) dir[FOUND_PATHLEN - 1] = 0;
        snprintf(msg, sizeof(msg), GS(MSG_FIND_SEARCHING), dir);
        set_status(g, msg);
        plat_quiet(TRUE);
        n = repo_search(dir, 2, found, MAXFOUND);
        plat_quiet(FALSE);
        set_status(g, "");
        if (!n) {                                        /* say so, pick again */
            snprintf(msg, sizeof(msg), GS(MSG_FIND_NONE), dir);
            tell(win, msg);
            continue;
        }
        i = n == 1 ? 0 : choose_backup(g, found, n);
        if (i >= 0) { ab_strlcpy(jobdir, found[i], size); ok = TRUE; }
        break;
    }
    if (found) FreeVec(found);
    if (dir) FreeVec(dir);
    return ok;
}

/* The restore window's gadgets, made anew when it is resized. */
struct Rest {
    struct Gui    *g;
    struct Window *w;
    struct Gadget *gl, *bak, *target, *to, *ow, *info, *check, *rest, *stp, *files, *other;
    UWORD          win_w, win_h;           /* the size they were made for */
    WORD           bar_x, bar_y, bar_w;    /* the progress bar */
    struct List   *bl;
    LONG           cur, targetv, owv;
    char           tov[256], infotext[160];
    char          *targetl[3], *owl[5];
};

static const LONG rest_labels[] = { MSG_RESTORE_TARGET, MSG_RESTORE_TO, MSG_RESTORE_OVERWRITE };
static const LONG rest_btns[] = { MSG_BTN_CHECK, MSG_BTN_DORESTORE, MSG_BTN_STOP, MSG_BTN_CLOSE };

/* the space it needs inside the borders, with a list of `rows` lines */
static void rest_need(struct Gui *g, WORD pad, WORD rows, WORD *w, WORD *h)
{
    WORD bh = g->fh + 4, rh = g->fh + 6;
    *w = (WORD)(4 * (labelw(g, rest_btns, 4) + 4) + 3 * pad);
    *w = wmax(*w, labelw(g, rest_labels, 3) + 22 * g->cw + textw(g, GS(MSG_BTN_PICK)) + 2 * g->cw + pad);
    *w = wmax(*w, textw(g, GS(MSG_BTN_FILES)) + textw(g, GS(MSG_BTN_OTHERBAK)) + 4 * g->cw + pad);
    *w += 2 * pad;
    *h = (WORD)(pad + g->fh + 2 + rows * (g->fh + 1) + 4 + pad + 6 * (bh + pad) + rh + pad);
}

static void rest_bar(struct Rest *r)
{
    struct Gui *g = r->g;
    prog_bar(r->w, r->bar_x, r->bar_y, r->bar_w, (WORD)g->fh, (WORD)g->baseline, g->permille, g->pfile);
}

/* what the progress and busy() need to know of the gadgets */
static void rest_busygads(struct Rest *r)
{
    struct Gui *g = r->g;
    g->busyinfo = r->info;
    g->busygads[0] = r->stp; g->busygads[1] = r->check; g->busygads[2] = r->rest; g->busygads[3] = r->files; g->busygads[4] = r->other;
}

/* Make the gadgets for the window's present size, unless they are.  Any
 * extra height goes to the list.  Returns swap_gads' SEEN_ bits. */
static ULONG rest_fit(struct Rest *r)
{
    struct Gui *g = r->g;
    struct Window *w = r->w;
    struct Rest n = *r;
    struct Gadget *p;
    struct NewGadget ng;
    WORD bh = g->fh + 4, rh = g->fh + 6, pad, nw, nh, iw, ih, x, y, cw, lbl, listh, b, owcw, off = g->busy;
    ULONG seen;

    if (w->Width == r->win_w && w->Height == r->win_h) return 0;
    r->win_w = n.win_w = w->Width; r->win_h = n.win_h = w->Height;
    if (r->gl) {
        n.targetv = r->targetv = gad_cycle(r->target, w);
        n.owv = r->owv = gad_cycle(r->ow, w);
        ab_strlcpy(r->tov, gad_string(r->to), sizeof(r->tov));
    }
    iw = (WORD)(w->Width - w->BorderLeft - w->BorderRight);
    ih = (WORD)(w->Height - w->BorderTop - w->BorderBottom);
    for (pad = g->fh >= 12 ? 6 : 4; ; pad -= 2) {
        rest_need(g, pad, 3, &nw, &nh);
        if (pad == 2 || (nw <= iw && nh <= ih)) break;
    }
    listh = (WORD)(3 * (g->fh + 1) + 4 + wmax(ih - nh, 0));
    x = (WORD)(w->BorderLeft + pad);
    cw = (WORD)(iw - 2 * pad);
    lbl = labelw(g, rest_labels, 3);
    owcw = 22 * g->cw;                             /* the widest choice, and the cycle symbol */
    for (b = 0; r->owl[b]; b++) owcw = wmax(owcw, textw(g, r->owl[b]) + 4 * g->cw);
    if (owcw > cw - lbl) owcw = (WORD)(cw - lbl);
    n.gl = NULL;
    p = CreateContext(&n.gl);
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = g->vi;
    ng.ng_TextAttr = g->font;
    y = (WORD)(w->BorderTop + pad + g->fh + 2);
    p = n.bak = mkat(p, &ng, LISTVIEW_KIND, GS(MSG_RESTORE_BACKUPS), RID_BACKUPS, PLACETEXT_ABOVE, x, y, cw, listh,
                     GTLV_Labels, (IPTR)r->bl, GTLV_ShowSelected, 0);
    y += listh + pad;
    p = n.info = mkat(p, &ng, TEXT_KIND, NULL, 0, 0, x, y, cw, bh,
                      GTTX_Text, (IPTR)(g->busy ? g->ptext : r->infotext), GTTX_Border, TRUE);
    y += bh + pad;
    n.bar_x = x; n.bar_y = y; n.bar_w = cw;           /* as high as a button */
    y += bh + pad;
    b = (WORD)(textw(g, GS(MSG_BTN_FILES)) + 2 * g->cw);
    p = n.files = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_FILES), RID_FILES, PLACETEXT_IN, x, y, b, bh, GA_Disabled, off, 0, 0);
    b = (WORD)(textw(g, GS(MSG_BTN_OTHERBAK)) + 2 * g->cw);
    p = n.other = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_OTHERBAK), RID_OTHER, PLACETEXT_IN, x + cw - b, y, b, bh, GA_Disabled, off, 0, 0);
    y += bh + pad;
    p = n.target = mkat(p, &ng, CYCLE_KIND, GS(MSG_RESTORE_TARGET), RID_TARGET, PLACETEXT_LEFT, x + lbl, y, 22 * g->cw, bh,
                        GTCY_Labels, (IPTR)r->targetl, GTCY_Active, r->targetv);
    y += bh + pad;
    b = (WORD)(textw(g, GS(MSG_BTN_PICK)) + 2 * g->cw);
    p = n.to = mkat(p, &ng, STRING_KIND, GS(MSG_RESTORE_TO), RID_TO, PLACETEXT_LEFT, x + lbl, y, cw - lbl - b - pad, rh,
                    GTST_String, (IPTR)r->tov, GTST_MaxChars, 255);
    p = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_PICK), RID_TOPICK, PLACETEXT_IN, x + cw - b, y + 1, b, bh, 0, 0, 0, 0);
    y += rh + pad;
    p = n.ow = mkat(p, &ng, CYCLE_KIND, GS(MSG_RESTORE_OVERWRITE), RID_OVERWRITE, PLACETEXT_LEFT, x + lbl, y, owcw, bh,
                    GTCY_Labels, (IPTR)r->owl, GTCY_Active, r->owv);
    y += bh + pad;
    b = (WORD)((cw - 3 * pad) / 4);
    p = n.check = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_CHECK), RID_CHECK, PLACETEXT_IN, x, y, b, bh, GA_Disabled, off, 0, 0);
    p = n.rest = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_DORESTORE), RID_RESTORE, PLACETEXT_IN, x + b + pad, y, b, bh, GA_Disabled, off, 0, 0);
    p = n.stp = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_STOP), RID_STOP, PLACETEXT_IN, x + 2 * (b + pad), y, b, bh, GA_Disabled, !off, 0, 0);
    p = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_CLOSE), RID_CLOSE, PLACETEXT_IN, x + cw - b, y, b, bh, 0, 0, 0, 0);
    if (!p) {                                      /* out of memory: keep the old ones */
        if (n.gl) FreeGadgets(n.gl);
        return 0;
    }
    seen = swap_gads(w, r->gl, n.gl, RID_STOP);
    ab_strlcpy(n.tov, r->tov, sizeof(n.tov));
    *r = n;
    if (g->busy) rest_busygads(r);
    tag_set(r->bak, w, GTLV_Selected, (IPTR)r->cur);
    rest_bar(r);
    return seen;
}

/* The warning before an exact restore; TRUE: go on. */
static BOOL ask_exact(struct Window *w, const char *where, const RestoreStats *st)
{
    char *q = (char *)AllocVec(1200, MEMF_PUBLIC | MEMF_CLEAR);
    BOOL yes;
    if (!q) return FALSE;
    snprintf(q, 1200, GS(MSG_ASK_EXACT), where, st->delfiles, st->deldirs);
    yes = ask(w, q, GS(MSG_ASK_EXACT_GADGETS)) == 1;
    /* a requester of its own: together they are too high for an NTSC screen */
    if (yes && st->system) yes = ask(w, GS(MSG_ASK_EXACT_SYSTEM), GS(MSG_ASK_EXACT_CLOSED)) == 1;
    FreeVec(q);
    return yes;
}

/* The backups of a job of this installation (jobname), or those in a job
 * directory (fromdir, the job settings are not needed).  TRUE: the user
 * chose another job directory, now in fromdir (AB_PATHLEN bytes). */
static BOOL restore_window(struct Gui *g, const char *jobname, char *fromdir)
{
    BOOL other = FALSE;
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    Job *rules = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    char *jobdir = (char *)AllocVec(AB_PATHLEN * 2, MEMF_PUBLIC | MEMF_CLEAR), *catpath;
    BakList l;
    struct List bl;
    struct Node *bn = NULL;
    char (*bt)[100] = NULL;
    struct Rest *r = (struct Rest *)AllocVec(sizeof(struct Rest), MEMF_PUBLIC | MEMF_CLEAR);
    struct Window *w = NULL;
    char title[80];          /* Intuition keeps the title pointer: must outlive w */
    WORD bx = (WORD)(g->bor_l + g->bor_r), by = (WORD)(g->bor_t + wmax(g->bor_b, 10)), nw, nh, pad;
    LONG i;
    BOOL done = FALSE, listed = FALSE, def_include = TRUE;

    if (!j || !rules || !jobdir || !r) goto out;
    catpath = jobdir + AB_PATHLEN;
    if (jobname) {
        if (!job_load_named(j, jobname)) { tell(g->win, GS(MSG_ERR_LOADJOB)); goto out; }
        job_dir(j, jobdir, AB_PATHLEN);
    } else {
        job_init(j);
        ab_strlcpy(jobdir, fromdir, AB_PATHLEN);
        ab_strlcpy(j->name, ab_basename(jobdir), sizeof(j->name));
    }
    plat_quiet(TRUE);
    listed = (!jobname || plat_exists(j->dest)) && repo_list(jobdir, &l, TRUE);
    plat_quiet(FALSE);
    if (!listed || !l.n) {
        char q[300];
        snprintf(q, sizeof(q), GS(MSG_FIND_NOBACKUPS), j->name);
        if (ask(g->win, q, GS(MSG_FIND_GADGETS))) other = find_backup(g, g->win, fromdir, AB_PATHLEN);
        goto out;
    }
    job_init(rules);
    bn = (struct Node *)AllocVec(sizeof(struct Node) * (ULONG)l.n, MEMF_PUBLIC | MEMF_CLEAR);
    bt = AllocVec(100 * (ULONG)l.n, MEMF_PUBLIC | MEMF_CLEAR);
    if (!bn || !bt) goto out;
    init_list(&bl);
    for (i = l.n - 1; i >= 0; i--) {                       /* newest first */
        char d[40], s[32];
        LONG k = l.n - 1 - i;
        ab_datestr(&l.b[i].start, d, sizeof(d));
        d[16] = 0;
        ab_sizestr((ABQ)l.b[i].kb * 1024, s, sizeof(s));
        snprintf(bt[k], 100, "%s  %-11s %7lu %s %10s  %s%s", d, l.b[i].type == 'F' ? GS(MSG_FULL) : GS(MSG_INCREMENTAL),
                 l.b[i].files, GS(MSG_FILES), s, l.b[i].xpk[0] ? "XPK " : GS(MSG_RESTORE_NOTPACKED), l.b[i].xpk);
        bn[k].ln_Name = bt[k];
        AddTail(&bl, &bn[k]);
    }
    r->g = g;
    r->bl = &bl;
    r->targetl[0] = GS(MSG_TARGET_ORIGINAL); r->targetl[1] = GS(MSG_TARGET_DIR);
    r->owl[0] = GS(MSG_OW_NEVER); r->owl[1] = GS(MSG_OW_OLDER); r->owl[2] = GS(MSG_OW_ALWAYS); r->owl[3] = GS(MSG_OW_EXACT);
    r->targetv = 1;
    ab_strlcpy(r->tov, "RAM:Restored", sizeof(r->tov));
    snprintf(r->infotext, sizeof(r->infotext), "%s", GS(MSG_RESTORE_PICK));

    snprintf(title, sizeof(title), GS(MSG_TITLE_RESTORE), j->name);
    pad = g->fh >= 12 ? 6 : 4;
    rest_need(g, pad, 8, &nw, &nh);
    if (nh + by > g->scr->Height) rest_need(g, 2, 8, &nw, &nh);
    nw = wmax(wmax(nw, 72 * g->cw) + bx, 620);
    nh += by;
    if (g->rs_w) { nw = g->rs_w; nh = g->rs_h; }
    w = open_win_size(g, title, nw, nh);
    if (!w) goto out;
    rest_need(g, 2, 3, &nw, &nh);
    set_limits(w, nw, nh);
    r->w = w;
    if (g->tf || g->scr->RastPort.Font) SetFont(w->RPort, g->tf ? g->tf : g->scr->RastPort.Font);         /* the progress bar */
    g->permille = -1;
    draw_bar(g);
    rest_fit(r);
    if (!r->gl) goto out;
    g->rest = r;

    while (!done) {
        struct IntuiMessage *m;
        if (rest_fit(r) & SEEN_CLOSE) break;
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) { done = TRUE; break; }
            if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); rest_bar(r); GT_EndRefresh(w, TRUE); continue; }
            if (cls == IDCMP_NEWSIZE) { g->rs_w = w->Width; g->rs_h = w->Height; break; }      /* rest_fit() above */
            if (cls != IDCMP_GADGETUP) continue;
            switch (gad->GadgetID) {
            case RID_BACKUPS:
                if (r->cur != code) {
                    r->cur = code;
                    while (rules->nrules) job_remove_rule(rules, rules->rules[0].path);
                    def_include = TRUE;
                }
                break;
            case RID_FILES: {
                LONG bi = l.n - 1 - r->cur;
                CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
                ULONG cnt;
                if (!h || r->cur < 0) { if (h) mem_free(h); break; }
                repo_catpath(jobdir, &l.b[bi], catpath, AB_PATHLEN);
                if (cat_peek(catpath, h, &cnt)) {
                    TreeEnv te;
                    tree_env(g, &te);
                    seltree_restore(&te, catpath, h, rules, &def_include);
                    drain(w);
                    snprintf(r->infotext, sizeof(r->infotext), GS(def_include ? MSG_RESTORE_MARKED_ALL : MSG_RESTORE_MARKED), (LONG)rules->nrules);
                    tag_set(r->info, w, GTTX_Text, (IPTR)r->infotext);
                }
                mem_free(h);
                break;
            }
            case RID_TOPICK: {
                char p[256];
                if (pick_drawer(g, GS(MSG_ASL_TARGET), gad_string(r->to), p, sizeof(p))) {
                    tag_set(r->to, w, GTST_String, (IPTR)p);
                    tag_set(r->target, w, GTCY_Active, 1);
                }
                break;
            }
            case RID_CHECK:
            case RID_RESTORE: {
                RestoreOpts o;
                RestoreStats rst;
                struct GRep gr;
                BOOL exact = gad_cycle(r->ow, w) == OW_EXACT;
                LONG rc, bi = l.n - 1 - r->cur;
                char msg[300];
                BOOL original = gad_cycle(r->target, w) == 0;
                if (r->cur < 0) break;
                if (gad->GadgetID == RID_RESTORE && original && !exact) {
                    if (!ask(w, GS(MSG_ASK_ORIGINAL), GS(MSG_ASK_YESNO))) break;
                }
                memset(&o, 0, sizeof(o));
                o.jobdir = jobdir;
                o.stamp = l.b[bi].stamp;
                o.sel = rules;
                o.sel_default = def_include;
                ab_strlcpy(r->tov, gad_string(r->to), sizeof(r->tov));       /* the gadget may be made anew meanwhile */
                o.to = original ? NULL : r->tov;
                o.overwrite = gad_cycle(r->ow, w);
                o.check_only = gad->GadgetID == RID_CHECK;
                o.st = &rst;
                grep_init(&gr, g);
                rest_busygads(r);
                busy(g, w, TRUE);
                if (exact && !o.check_only) {        /* see what it would delete, and ask */
                    o.check_only = TRUE;
                    rc = restore_run(&o, &gr.r);
                    o.check_only = FALSE;
                    if (rc < RETURN_ERROR && !g->stop && !g->quit) {
                        BOOL yes;
                        busy(g, w, FALSE);
                        yes = ask_exact(w, original ? GS(MSG_TARGET_ORIGINAL) : r->tov, &rst);
                        if (!yes) {
                            g->busyinfo = NULL;
                            memset(g->busygads, 0, sizeof(g->busygads));
                            xpk_close();
                            set_status(g, "");
                            snprintf(r->infotext, sizeof(r->infotext), GS(MSG_EXACT_CHECKED), rst.delfiles, rst.deldirs);
                            tag_set(r->info, w, GTTX_Text, (IPTR)r->infotext);
                            break;
                        }
                        grep_init(&gr, g);
                        busy(g, w, TRUE);
                        rc = restore_run(&o, &gr.r);
                    }
                } else {
                    rc = restore_run(&o, &gr.r);
                }
                busy(g, w, FALSE);
                g->busyinfo = NULL;
                memset(g->busygads, 0, sizeof(g->busygads));
                xpk_close();
                if (g->stop && !g->quit) snprintf(msg, sizeof(msg), "%s", GS(MSG_DONE_STOPPED));
                else snprintf(msg, sizeof(msg), GS(rc == RETURN_OK ? MSG_DONE_OK : rc == RETURN_WARN ? MSG_DONE_WARN : MSG_DONE_ERR),
                              gr.r.warnings, gr.r.errors);
                if (exact && o.check_only && rc < RETURN_ERROR)
                    snprintf(msg, sizeof(msg), GS(MSG_EXACT_CHECKED), rst.delfiles, rst.deldirs);
                set_status(g, msg);
                ab_strlcpy(r->infotext, msg, sizeof(r->infotext));
                if (exact && !o.check_only && rst.system && rc < RETURN_ERROR)
                    ab_strlcpy(msg + strlen(msg), GS(MSG_EXACT_RESET), sizeof(msg) - strlen(msg));
                tag_set(r->info, w, GTTX_Text, (IPTR)r->infotext);
                if (g->quit) done = TRUE;
                else if (!o.check_only) tell(w, msg);
                break;
            }
            case RID_OTHER:
                if (find_backup(g, w, fromdir, AB_PATHLEN)) other = done = TRUE;
                else drain(w);
                break;
            case RID_CLOSE:
                done = TRUE;
                break;
            }
        }
    }
out:
    g->rest = NULL;
    if (w) CloseWindow(w);
    if (r && r->gl) FreeGadgets(r->gl);
    if (r) FreeVec(r);
    if (bn) FreeVec(bn);
    if (bt) FreeVec(bt);
    if (listed) repo_free(&l);
    if (j) { job_free(j); FreeVec(j); }
    if (rules) { job_free(rules); FreeVec(rules); }
    if (jobdir) FreeVec(jobdir);
    drain(g->win);
    return other;
}

/* Restore...: the selected job's backups; without a job, or when it has
 * none, those of another installation. */
static void restore(struct Gui *g)
{
    char *dir = (char *)AllocVec(AB_PATHLEN, MEMF_PUBLIC | MEMF_CLEAR), name[32];
    BOOL more;
    if (!dir) return;
    if (g->sel >= 0 && g->sel < g->njobs) {
        ab_strlcpy(name, g->jobname[g->sel], sizeof(name));
        more = restore_window(g, name, dir);
    } else {
        more = ask(g->win, GS(MSG_FIND_NOJOB), GS(MSG_FIND_GADGETS)) && find_backup(g, g->win, dir, AB_PATHLEN);
        drain(g->win);
    }
    while (more && !g->quit) more = restore_window(g, NULL, dir);
    FreeVec(dir);
}

/* ------------------------------------------------------------------ */
/* main window actions                                                 */
/* ------------------------------------------------------------------ */
/* A clock that is clearly wrong: ask before making the backup. */
static BOOL clock_ok(struct Gui *g, const Job *j)
{
    char *jobdir = (char *)AllocVec(AB_PATHLEN, MEMF_PUBLIC | MEMF_CLEAR);
    char now_s[40], last_s[40], q[400];
    BakList l;
    ABDate now;
    LONG c;
    if (!jobdir) return TRUE;
    memset(&l, 0, sizeof(l));
    job_dir(j, jobdir, AB_PATHLEN);
    plat_quiet(TRUE);
    if (plat_exists(j->dest) && plat_exists(jobdir)) repo_list(jobdir, &l, FALSE);
    plat_quiet(FALSE);
    plat_now(&now);
    c = repo_clock(&l, &now);
    ab_datestr(&now, now_s, sizeof(now_s));
    now_s[16] = 0;
    if (c == CLK_UNSET) {
        snprintf(q, sizeof(q), GS(MSG_CLOCK_UNSET), now_s);
    } else if (c == CLK_BEHIND) {
        ab_datestr(&l.b[l.n - 1].start, last_s, sizeof(last_s));
        last_s[16] = 0;
        snprintf(q, sizeof(q), GS(MSG_CLOCK_BEHIND), now_s, last_s);
    }
    repo_free(&l);
    FreeVec(jobdir);
    return c == CLK_OK || ask(g->win, q, GS(MSG_CLOCK_GADGETS));
}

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
    if (!clock_ok(g, j)) { job_free(j); FreeVec(j); return; }
    grep_init(&gr, g);
    busy(g, g->win, TRUE);
    plat_quiet(TRUE);
    rc = job_run(j, mode, &gr.r, &st);
    plat_quiet(FALSE);
    busy(g, g->win, FALSE);
    xpk_close();
    snprintf(msg, sizeof(msg), GS(rc == RETURN_OK ? MSG_DONE_OK : rc == RETURN_WARN ? MSG_DONE_WARN : MSG_DONE_ERR),
             gr.r.warnings, gr.r.errors);
    if (st.saved && rc <= RETURN_WARN) {
        char s[32];
        ab_sizestr(st.saved, s, sizeof(s));
        snprintf(msg + strlen(msg), sizeof(msg) - strlen(msg), GS(MSG_DONE_SAVED), s, st.savedpct);
    }
    set_status(g, msg);
    job_free(j);
    FreeVec(j);
    show_info(g);
}

static void run_verify(struct Gui *g)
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
    grep_init(&gr, g);
    busy(g, g->win, TRUE);
    plat_quiet(TRUE);
    rc = restore_verify(jobdir, NULL, &gr.r);
    plat_quiet(FALSE);
    busy(g, g->win, FALSE);
    xpk_close();
    snprintf(msg, sizeof(msg), GS(rc == RETURN_OK && !gr.r.errors ? MSG_DONE_OK : MSG_DONE_ERR), gr.r.warnings, gr.r.errors);
    set_status(g, msg);
    show_info(g);
    job_free(j);
    FreeVec(j);
}

/* ---- Prune...: choose backups to delete ------------------------------ */
struct Prune {
    BakList      l;
    UBYTE       *mark;                    /* one for each of l.b */
    struct Node *nodes;
    char       (*text)[100];
    struct List  list;                    /* row k is l.b[l.n - 1 - k] */
    char         info[160];
};

static void prune_free(struct Prune *p)
{
    if (p->mark) FreeVec(p->mark);
    if (p->nodes) FreeVec(p->nodes);
    if (p->text) FreeVec(p->text);
    repo_free(&p->l);
    p->mark = NULL; p->nodes = NULL; p->text = NULL;
    init_list(&p->list);
}

/* Read the backups; FALSE when there are none. */
static BOOL prune_load(struct Prune *p, const char *jobdir)
{
    LONG k;
    prune_free(p);
    plat_quiet(TRUE);
    if (!repo_list(jobdir, &p->l, TRUE)) memset(&p->l, 0, sizeof(p->l));
    plat_quiet(FALSE);
    if (!p->l.n) return FALSE;
    p->mark = (UBYTE *)AllocVec((ULONG)p->l.n, MEMF_PUBLIC | MEMF_CLEAR);
    p->nodes = (struct Node *)AllocVec(sizeof(struct Node) * (ULONG)p->l.n, MEMF_PUBLIC | MEMF_CLEAR);
    p->text = AllocVec(100 * (ULONG)p->l.n, MEMF_PUBLIC | MEMF_CLEAR);
    if (!p->mark || !p->nodes || !p->text) { prune_free(p); return FALSE; }
    for (k = 0; k < p->l.n; k++) { p->nodes[k].ln_Name = p->text[k]; AddTail(&p->list, &p->nodes[k]); }
    return TRUE;
}

/* The rows' texts, and how much is marked (count, size text). */
static LONG prune_texts(struct Prune *p, char *size, LONG sizelen)
{
    LONG k, n = 0;
    ABQ sum = 0;
    for (k = 0; k < p->l.n; k++) {
        LONG i = p->l.n - 1 - k;
        const BakInfo *b = &p->l.b[i];
        char d[40], s[32];
        ab_datestr(&b->start, d, sizeof(d));
        d[16] = 0;
        ab_sizestr((ABQ)b->kb * 1024, s, sizeof(s));
        snprintf(p->text[k], 100, "[%c] %s  %-11s %7lu %s %10s", p->mark[i] ? 'x' : ' ', d,
                 b->type == 'F' ? GS(MSG_FULL) : GS(MSG_INCREMENTAL), b->files, GS(MSG_FILES), s);
        if (p->mark[i]) { n++; sum += (ABQ)b->kb * 1024; }
    }
    ab_sizestr(sum, size, sizelen);
    if (n) snprintf(p->info, sizeof(p->info), GS(MSG_PRUNE_MARKED), n, p->l.n, size);
    else ab_strlcpy(p->info, GS(MSG_PRUNE_HINT), sizeof(p->info));
    return n;
}

static void prune_window(struct Gui *g)
{
    static const LONG btns[] = { MSG_BTN_MARKOLD, MSG_BTN_DELMARKED, MSG_BTN_CLOSE };
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    struct Prune *p = (struct Prune *)AllocVec(sizeof(struct Prune), MEMF_PUBLIC | MEMF_CLEAR);
    char *jobdir = (char *)AllocVec(AB_PATHLEN, MEMF_PUBLIC | MEMF_CLEAR);
    struct Gadget *gl = NULL, *list = NULL, *info = NULL, *old = NULL, *del = NULL, *clo = NULL;
    struct Window *w = NULL;
    char title[80], size[32];                 /* title: must outlive w */
    WORD pad = 4, bh = g->fh + 4, lw = 0, lh = 0, ww, wh, bw = labelw(g, btns, 3) + g->cw;
    LONG n;
    BOOL done = FALSE;

    if (!j || !p || !jobdir) goto out;
    init_list(&p->list);
    if (g->sel < 0 || g->sel >= g->njobs) { set_status(g, GS(MSG_STATUS_PICKJOB)); goto out; }
    if (!job_load_named(j, g->jobname[g->sel])) { tell(g->win, GS(MSG_ERR_LOADJOB)); goto out; }
    job_dir(j, jobdir, AB_PATHLEN);
    if (!prune_load(p, jobdir)) { set_status(g, GS(MSG_INFO_NONE)); goto out; }
    prune_texts(p, size, sizeof(size));

    snprintf(title, sizeof(title), GS(MSG_TITLE_PRUNE), j->name);
    ww = (WORD)(wmax(wmax(3 * bw + 4 * pad, 66 * g->cw), 560) + g->bor_l + g->bor_r);
    wh = (WORD)(g->bor_t + wmax(g->bor_b, 10) + 4 * pad + g->fh + 2 + 10 * (g->fh + 1) + 4 + 2 * bh);
    if (g->pr_w) { ww = g->pr_w; wh = g->pr_h; }
    w = open_win_size(g, title, ww, wh);
    if (!w) goto out;
    set_limits(w, (WORD)(3 * bw + 4 * pad), (WORD)(4 * pad + g->fh + 2 + 3 * (g->fh + 1) + 4 + 2 * bh));
    while (!done) {
        struct IntuiMessage *m;
        if (w->Width != lw || w->Height != lh) {          /* new, or resized */
            struct Gadget *ngl = NULL, *q, *nlist, *ninfo, *nold, *ndel, *nclo;
            struct NewGadget ng;
            WORD x = (WORD)(w->BorderLeft + pad), y = (WORD)(w->BorderTop + pad + g->fh + 2), cw, h;
            lw = w->Width; lh = w->Height;
            cw = (WORD)(lw - w->BorderLeft - w->BorderRight - 2 * pad);
            h = (WORD)(lh - y - w->BorderBottom - 3 * pad - 2 * bh);
            q = CreateContext(&ngl);
            memset(&ng, 0, sizeof(ng));
            ng.ng_VisualInfo = g->vi;
            ng.ng_TextAttr = g->font;
            q = nlist = mkat(q, &ng, LISTVIEW_KIND, GS(MSG_PRUNE_LIST), PID_LIST, PLACETEXT_ABOVE, x, y, cw, h, GTLV_Labels, (IPTR)&p->list, 0, 0);
            y += h + pad;
            q = ninfo = mkat(q, &ng, TEXT_KIND, NULL, 0, 0, x, y, cw, bh, GTTX_Text, (IPTR)p->info, GTTX_Border, TRUE);
            y += bh + pad;
            q = nold = mkat(q, &ng, BUTTON_KIND, GS(MSG_BTN_MARKOLD), PID_OLD, PLACETEXT_IN, x, y, bw, bh, GA_Disabled, !j->keepfull, 0, 0);
            q = ndel = mkat(q, &ng, BUTTON_KIND, GS(MSG_BTN_DELMARKED), PID_DELETE, PLACETEXT_IN, x + bw + pad, y, bw, bh, 0, 0, 0, 0);
            q = nclo = mkat(q, &ng, BUTTON_KIND, GS(MSG_BTN_CLOSE), PID_CLOSE, PLACETEXT_IN, x + cw - bw, y, bw, bh, 0, 0, 0, 0);
            if (!q) {                                     /* out of memory */
                if (ngl) FreeGadgets(ngl);
                if (!gl) break;
            } else {
                if (swap_gads(w, gl, ngl, 0) & SEEN_CLOSE) done = TRUE;
                gl = ngl;
                list = nlist; info = ninfo; old = nold; del = ndel; clo = nclo;
                if (done) break;
            }
        }
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class, top = 0;
            UWORD code = m->Code, id;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            struct TagItem t[3];
            const char *note = NULL;
            char msg[200];
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) { done = TRUE; break; }
            if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); continue; }
            if (cls == IDCMP_NEWSIZE) { g->pr_w = w->Width; g->pr_h = w->Height; break; }
            if (cls != IDCMP_GADGETUP) continue;
            id = gad->GadgetID;
            if (id == PID_CLOSE) { done = TRUE; break; }
            if (id != PID_LIST && id != PID_OLD && id != PID_DELETE) continue;

            if (id == PID_DELETE) {
                char q[300];
                n = prune_texts(p, size, sizeof(size));
                if (!n) continue;
                snprintf(q, sizeof(q), GS(n == p->l.n ? MSG_ASK_DELBAK_ALL : MSG_ASK_DELBAK), n, size);
                if (ask(w, q, GS(MSG_ASK_DELBAK_GADGETS)) != 1) continue;
            }
            t[0].ti_Tag = GTLV_Top; t[0].ti_Data = (IPTR)&top; t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
            GT_GetGadgetAttrsA(list, w, NULL, t);
            tag_set(list, w, GTLV_Labels, (IPTR)~0UL);    /* hands off while the rows change */
            if (id == PID_LIST) {
                LONG i = p->l.n - 1 - (LONG)code;
                if (i >= 0 && i < p->l.n) repo_mark(&p->l, p->mark, i, !p->mark[i]);
            } else if (id == PID_OLD) {
                repo_mark_old(&p->l, p->mark, j->keepfull);
                for (n = 0; n < p->l.n && !p->mark[n]; n++) ;
                if (n == p->l.n) { snprintf(msg, sizeof(msg), GS(MSG_PRUNE_NOOLD), (LONG)j->keepfull); note = msg; }
            } else {
                struct GRep gr;
                grep_init(&gr, g);
                g->busygads[1] = old; g->busygads[2] = del; g->busygads[3] = clo;
                busy(g, w, TRUE);
                plat_quiet(TRUE);
                n = repo_delete_marked(jobdir, &p->l, p->mark, &gr.r);
                plat_quiet(FALSE);
                busy(g, w, FALSE);
                memset(g->busygads, 0, sizeof(g->busygads));
                if (!j->keepfull) disable(old, w, TRUE);
                snprintf(msg, sizeof(msg), GS(MSG_PRUNE_DONE), n > 0 ? n : 0);
                note = gr.r.errors || gr.r.warnings ? GS(MSG_PRUNE_FAILED) : msg;
                set_status(g, note);
                if (g->quit || !prune_load(p, jobdir)) { done = TRUE; break; }     /* nothing left */
            }
            prune_texts(p, size, sizeof(size));
            if (note) ab_strlcpy(p->info, note, sizeof(p->info));
            t[0].ti_Tag = GTLV_Labels; t[0].ti_Data = (IPTR)&p->list;
            t[1].ti_Tag = GTLV_Top; t[1].ti_Data = top < (ULONG)p->l.n ? top : 0;
            t[2].ti_Tag = TAG_DONE; t[2].ti_Data = 0;
            GT_SetGadgetAttrsA(list, w, NULL, t);
            tag_set(info, w, GTTX_Text, (IPTR)p->info);
        }
    }
out:
    if (w) CloseWindow(w);
    if (gl) FreeGadgets(gl);
    if (p) { prune_free(p); FreeVec(p); }
    if (j) { job_free(j); FreeVec(j); }
    if (jobdir) FreeVec(jobdir);
    drain(g->win);
    if (w) show_info(g);
}

/* Import...: backups made elsewhere become a job in the list. */
static void import_job(struct Gui *g)
{
    char *dir = (char *)AllocVec(AB_PATHLEN, MEMF_PUBLIC | MEMF_CLEAR), name[32], msg[400];
    LONG rc;
    if (!dir) return;
    if (find_backup(g, g->win, dir, AB_PATHLEN)) {
        name[0] = 0;
        plat_quiet(TRUE);
        rc = job_import(dir, name);
        plat_quiet(FALSE);
        if (rc == IMP_OK || rc == IMP_EXISTS) {
            fill_jobs(g, name);
            snprintf(msg, sizeof(msg), GS(rc == IMP_OK ? MSG_IMP_DONE : MSG_IMP_EXISTS), name);
        } else if (rc == IMP_NONE) {
            snprintf(msg, sizeof(msg), GS(MSG_FIND_NONE), dir);
        } else {
            ab_strlcpy(msg, GS(rc == IMP_ROOT ? MSG_IMP_ROOT : MSG_ERR_SAVE), sizeof(msg));
        }
        tell(g->win, msg);
    }
    FreeVec(dir);
    drain(g->win);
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

/* ------------------------------------------------------------------ */
/* the job's log (<dest>/<job>/AmiBackup.log, scheduled runs included) */
/* ------------------------------------------------------------------ */
#define LOG_SHOW 65536L                 /* the newest part of the file */

static void log_add(struct List *l, LONG *n, const char *s, ULONG len, ULONG cols)
{
    BOOL first = TRUE;
    if (cols < 20) cols = 20;
    while (len > 0 || first) {
        ULONG take = len, room = first ? cols : cols - 2, ind = first ? 0 : 2;
        struct Node *nd;
        if (take > room) {
            take = room;
            while (take > room / 2 && s[take] != ' ') take--;
            if (s[take] != ' ') take = room;
        }
        nd = (struct Node *)AllocVec(sizeof(struct Node) + ind + take + 1, MEMF_PUBLIC | MEMF_CLEAR);
        if (!nd) return;
        nd->ln_Name = (char *)(nd + 1);
        if (ind) memcpy(nd->ln_Name, "  ", 2);
        memcpy(nd->ln_Name + ind, s, take);
        AddTail(l, nd);
        (*n)++;
        s += take; len -= take;
        while (len && *s == ' ') { s++; len--; }
        first = FALSE;
    }
}

/* the text as list lines of at most cols characters */
static void log_wrap(struct List *l, LONG *n, const char *buf, LONG got, BOOL cut, ULONG cols)
{
    LONG i = 0;
    init_list(l);
    *n = 0;
    if (cut) {                                            /* begin at a whole line */
        while (i < got && buf[i] != '\n') i++;
        i++;
        log_add(l, n, GS(MSG_LOG_OLDER), strlen(GS(MSG_LOG_OLDER)), cols);
    }
    while (i < got) {
        LONG e = i;
        while (e < got && buf[e] != '\n') e++;
        log_add(l, n, buf + i, (ULONG)(e - i), cols);
        i = e + 1;
    }
}

static void log_free(struct List *l)
{
    struct Node *nd, *nx;
    for (nd = l->lh_Head; (nx = nd->ln_Succ) != NULL; nd = nx) FreeVec(nd);
    init_list(l);
}

static void log_window(struct Gui *g, const char *jobname)
{
    Job *j = (Job *)AllocVec(sizeof(Job), MEMF_PUBLIC | MEMF_CLEAR);
    char *path = (char *)AllocVec(AB_PATHLEN, MEMF_PUBLIC | MEMF_CLEAR), *buf = NULL, title[80];
    struct List l[2];                                     /* the lines, and those for a new size */
    struct Gadget *gl = NULL, *g_list = NULL;
    struct Window *w = NULL;
    PFile *f = NULL;
    LONG size, got = 0, n = 0, start, vis = 0;
    WORD pad = 4, bh = g->fh + 4, lw = 0, lh = 0, bw = (WORD)(textw(g, GS(MSG_BTN_CLOSE)) + 6 * g->cw);
    WORD which = 0;
    BOOL done = FALSE;

    bw = wmax(bw, (WORD)(textw(g, GS(MSG_BTN_DELLOG)) + 2 * g->cw));
    init_list(&l[0]); init_list(&l[1]);
    if (!j || !path) goto out;
    if (!job_load_named(j, jobname)) { tell(g->win, GS(MSG_ERR_LOADJOB)); goto out; }
    job_dir(j, path, AB_PATHLEN);
    ab_join(path, AB_PATHLEN, path, "AmiBackup.log");
    plat_quiet(TRUE);
    f = pf_open(path, PF_READ);
    plat_quiet(FALSE);
    size = f ? pf_size(f) : -1;
    if (size <= 0) { tell(g->win, GS(MSG_LOG_NONE)); goto out; }
    start = size > LOG_SHOW ? size - LOG_SHOW : 0;
    buf = (char *)AllocVec((ULONG)(size - start) + 1, MEMF_PUBLIC);
    if (!buf || !pf_seek(f, start) || (got = pf_read(f, buf, size - start)) <= 0) { tell(g->win, GS(MSG_LOG_NONE)); goto out; }
    pf_close(f);                                          /* else it could not be deleted */
    f = NULL;

    snprintf(title, sizeof(title), GS(MSG_TITLE_LOG), jobname);
    w = g->lg_w ? open_win_size(g, title, g->lg_w, g->lg_h) : open_win_size(g, title, g->win->Width, g->win->Height);
    if (!w) goto out;
    set_limits(w, (WORD)wmax(30 * g->cw, 2 * bw + 3 * pad), (WORD)(3 * pad + bh + 3 * (g->fh + 1) + 4));
    while (!done) {
        struct IntuiMessage *m;
        if (w->Width != lw || w->Height != lh) {          /* new, or resized: wrap the text anew */
            struct Gadget *ngl = NULL, *p, *nlist;
            struct NewGadget ng;
            WORD iw = (WORD)(w->Width - w->BorderLeft - w->BorderRight), h;
            LONG nn, nvis, top = 0;
            lw = w->Width; lh = w->Height;
            h = (WORD)(lh - w->BorderTop - w->BorderBottom - 3 * pad - bh);
            log_wrap(&l[!which], &nn, buf, got, start > 0, (ULONG)(wmax(iw - 2 * pad - 28, g->cw) / g->cw));
            p = CreateContext(&ngl);
            memset(&ng, 0, sizeof(ng));
            ng.ng_VisualInfo = g->vi;
            ng.ng_TextAttr = g->font;
            p = nlist = mkat(p, &ng, LISTVIEW_KIND, NULL, LID_LIST, 0, w->BorderLeft + pad, w->BorderTop + pad, iw - 2 * pad, h,
                             GTLV_Labels, (IPTR)&l[!which], GTLV_ReadOnly, TRUE);
            p = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_DELLOG), LID_DELETE, PLACETEXT_IN, w->BorderLeft + pad,
                     w->BorderTop + 2 * pad + h, bw, bh, 0, 0, 0, 0);
            p = mkat(p, &ng, BUTTON_KIND, GS(MSG_BTN_CLOSE), LID_CLOSE, PLACETEXT_IN, w->BorderLeft + iw - pad - bw,
                     w->BorderTop + 2 * pad + h, bw, bh, 0, 0, 0, 0);
            if (!p) {                                     /* out of memory */
                if (ngl) FreeGadgets(ngl);
                log_free(&l[!which]);
                if (!gl) break;
            } else {
                nvis = (h - 4) / (g->fh + 1);
                if (g_list) {                             /* stay at about the same text */
                    ULONG v = 0;
                    struct TagItem t[2];
                    t[0].ti_Tag = GTLV_Top; t[0].ti_Data = (IPTR)&v;
                    t[1].ti_Tag = TAG_DONE; t[1].ti_Data = 0;
                    GT_GetGadgetAttrsA(g_list, w, NULL, t);
                    top = (LONG)v;
                }
                if (!g_list || top + vis >= n) top = nn;  /* the newest run */
                else if (nn != n) top = (LONG)((ULONG)top * (ULONG)nn / (ULONG)n);
                if (top > nn - nvis) top = nn > nvis ? nn - nvis : 0;
                if (swap_gads(w, gl, ngl, 0) & SEEN_CLOSE) done = TRUE;
                gl = ngl; g_list = nlist;
                log_free(&l[which]);
                which = !which;
                n = nn; vis = nvis;
                tag_set(g_list, w, GTLV_Top, (IPTR)top);
                if (done) break;
            }
        }
        WaitPort(w->UserPort);
        while (!done && (m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG cls = m->Class;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_CLOSEWINDOW) done = TRUE;
            else if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); }
            else if (cls == IDCMP_NEWSIZE) { g->lg_w = w->Width; g->lg_h = w->Height; break; }
            else if (cls == IDCMP_GADGETUP && gad->GadgetID == LID_CLOSE) done = TRUE;
            else if (cls == IDCMP_GADGETUP && gad->GadgetID == LID_DELETE) {
                char q[300], t[100];
                BOOL ok;
                snprintf(q, sizeof(q), GS(MSG_ASK_DELLOG), jobname);
                if (ask(w, q, GS(MSG_ASK_DELBAK_GADGETS)) != 1) continue;
                plat_quiet(TRUE);
                ok = plat_delete(path);
                plat_quiet(FALSE);
                if (ok) {
                    snprintf(q, sizeof(q), GS(MSG_LOG_DELETED), jobname);
                    set_status(g, q);
                    done = TRUE;
                } else {
                    plat_errtext(plat_ioerr(), t, sizeof(t));
                    snprintf(q, sizeof(q), GS(MSG_ERR_DELLOG), t);
                    tell(w, q);
                }
            }
        }
    }
out:
    if (w) CloseWindow(w);
    if (gl) FreeGadgets(gl);
    log_free(&l[0]); log_free(&l[1]);
    if (f) pf_close(f);
    if (buf) FreeVec(buf);
    if (path) FreeVec(path);
    if (j) { job_free(j); FreeVec(j); }
    drain(g->win);
}

static void about(struct Gui *g)
{
    char s[600];
    snprintf(s, sizeof(s), GS(MSG_ABOUT), AMIBACKUP_VERTITLE, AmiBackup_BuildStamp);
    tell(g->win, s);
}

static void handle(struct Gui *g, ULONG cls, UWORD code, struct Gadget *gad)
{
    if (cls == IDCMP_CLOSEWINDOW) { g->quit = TRUE; return; }
    if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(g->win); draw_bar(g); draw_status(g); GT_EndRefresh(g->win, TRUE); return; }
    if (cls != IDCMP_GADGETUP) return;
    switch (gad->GadgetID) {
    case GID_JOBS:    g->sel = code; show_info(g); break;
    case GID_NEW:     edit_job(g, NULL); break;
    case GID_EDIT:    if (g->sel >= 0 && g->sel < g->njobs) { char n[32]; ab_strlcpy(n, g->jobname[g->sel], sizeof(n)); edit_job(g, n); } break;
    case GID_DELETE:  delete_job(g); break;
    case GID_FULL:    run_backup(g, BK_FULL); break;
    case GID_INCR:    run_backup(g, BK_INCR); break;
    case GID_RESTORE: restore(g); break;
    case GID_IMPORT:  import_job(g); break;
    case GID_VERIFY:  run_verify(g); break;
    case GID_PRUNE:   prune_window(g); break;
    case GID_SCHED:   toggle_scheduler(g); break;
    case GID_ABOUT:   about(g); break;
    case GID_VIEWLOG: if (g->sel >= 0 && g->sel < g->njobs) { char n[32]; ab_strlcpy(n, g->jobname[g->sel], sizeof(n)); log_window(g, n); } break;
    }
}

/* ------------------------------------------------------------------ */
/* main window                                                         */
/* ------------------------------------------------------------------ */
static const LONG main_row1[6] = { MSG_BTN_NEW, MSG_BTN_EDIT, MSG_BTN_DELETE, MSG_BTN_FULL, MSG_BTN_INCR, MSG_BTN_RESTORE };
static const UWORD main_id1[6] = { GID_NEW, GID_EDIT, GID_DELETE, GID_FULL, GID_INCR, GID_RESTORE };
static const LONG main_row2[7] = { MSG_BTN_VERIFY, MSG_BTN_PRUNE, MSG_BTN_SCHED, MSG_BTN_VIEWLOG, MSG_BTN_IMPORT, MSG_BTN_ABOUT, MSG_BTN_STOP };
static const UWORD main_id2[7] = { GID_VERIFY, GID_PRUNE, GID_SCHED, GID_VIEWLOG, GID_IMPORT, GID_ABOUT, GID_STOP };

/* the space it needs inside the borders, with lists of so many lines */
static void main_need(struct Gui *g, WORD pad, WORD jobrows, WORD logrows, WORD *w, WORD *h)
{
    *w = wmax(6 * labelw(g, main_row1, 6) + 5 * pad, 7 * labelw(g, main_row2, 7) + 6 * pad) + 2 * pad;
    *h = (WORD)(pad + g->fh + 2 + (jobrows + logrows) * (g->fh + 1) + 8 + pad + 2 * (g->fh + 4 + pad) + prog_height(g->fh) + pad + g->fh + 2 * pad);
}

/* Make the gadgets for the window's present size, unless they are.  Extra
 * height goes to the log, a part to the job list.  Returns swap_gads'
 * SEEN_ bits. */
static ULONG main_fit(struct Gui *g)
{
    struct Window *w = g->win;
    struct Gadget *gl = NULL, *old = g->glist, *p, *jobs, *info[5], *stop = NULL, *sched = NULL, *log;
    struct NewGadget ng;
    WORD pad, bh = g->fh + 4, bw, iw, ih, cw, x, y, lvw, lvh, logh, nw, nh, rows = 6, th, gap, i;
    ULONG seen;

    if (w->Width == g->win_w && w->Height == g->win_h) return 0;
    g->win_w = w->Width; g->win_h = w->Height;
    iw = (WORD)(w->Width - w->BorderLeft - w->BorderRight);
    ih = (WORD)(w->Height - w->BorderTop - w->BorderBottom);
    for (pad = g->fh >= 12 ? 6 : 4; ; pad -= 2) {
        main_need(g, pad, rows, 3, &nw, &nh);
        if (pad == 2 || nh <= ih) break;
    }
    if (nh > ih) { rows = 5; main_need(g, pad, rows, 3, &nw, &nh); }
    if (ih > nh) rows += (ih - nh) / (4 * (g->fh + 1));
    cw = (WORD)(iw - 2 * pad);
    x = (WORD)(w->BorderLeft + pad);
    lvw = (WORD)((cw - pad) / 3);
    lvh = (WORD)(rows * (g->fh + 1) + 4);

    p = CreateContext(&gl);
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = g->vi;
    ng.ng_TextAttr = g->font;
    y = (WORD)(w->BorderTop + pad + g->fh + 2);
    p = jobs = mkat(p, &ng, LISTVIEW_KIND, GS(MSG_MAIN_JOBS), GID_JOBS, PLACETEXT_ABOVE, x, y, lvw, lvh,
                    GTLV_Labels, (IPTR)&g->jobl, GTLV_ShowSelected, 0);
    th = g->fh + 2; gap = (WORD)((lvh - 5 * th) / 4);
    if (gap < 0) { th = g->fh; gap = (WORD)(wmax(lvh - 5 * th, 0) / 4); }
    if (gap > 6) gap = 6;
    for (i = 0; i < 5; i++)
        p = info[i] = mkat(p, &ng, TEXT_KIND, NULL, GID_INFO, 0, x + lvw + pad, y + i * (th + gap), cw - lvw - pad, th,
                           GTTX_Text, (IPTR)g->info[i], 0, 0);
    y += lvh + pad;
    bw = (WORD)((cw - 5 * pad) / 6);
    for (i = 0; i < 6; i++)
        p = mkat(p, &ng, BUTTON_KIND, GS(main_row1[i]), main_id1[i], PLACETEXT_IN, x + i * (bw + pad), y, bw, bh, GA_Disabled, g->busy, 0, 0);
    y += bh + pad;
    bw = (WORD)((cw - 6 * pad) / 7);
    for (i = 0; i < 7; i++) {
        UWORD id = main_id2[i];
        p = mkat(p, &ng, BUTTON_KIND, GS(main_row2[i]), id, PLACETEXT_IN, x + i * (bw + pad), y, bw, bh,
                 GA_Disabled, id == GID_STOP ? !g->busy : id == GID_ABOUT ? FALSE : g->busy, 0, 0);
        if (id == GID_STOP) stop = p;
        if (id == GID_SCHED) sched = p;
    }
    y += bh + pad;
    logh = (WORD)(w->BorderTop + ih - 3 * pad - g->fh - prog_height(g->fh) - y);
    logh = wmax(logh, 2 * (g->fh + 1) + 4);
    p = log = mkat(p, &ng, LISTVIEW_KIND, NULL, GID_LOG, 0, x, y, cw, logh, GTLV_Labels, (IPTR)&g->lines, GTLV_ReadOnly, TRUE);
    if (!p) {                                      /* out of memory: keep the old ones */
        if (gl) FreeGadgets(gl);
        return 0;
    }
    seen = swap_gads(w, old, gl, GID_STOP);
    g->glist = gl; g->g_jobs = jobs; g->g_stop = stop; g->g_sched = sched; g->g_log = log;
    for (i = 0; i < 5; i++) g->g_info[i] = info[i];
    g->log_cols = (UWORD)(wmax(cw - 28, 20 * g->cw) / g->cw);
    g->log_vis = (UWORD)((logh - 4) / (g->fh + 1));
    g->status_y = (UWORD)(w->BorderTop + ih - pad - g->fh);
    g->bar_y = (UWORD)(g->status_y - pad - prog_height(g->fh));
    if (g->sel >= 0) tag_set(g->g_jobs, w, GTLV_Selected, (IPTR)g->sel);
    lines_attach(g);
    draw_bar(g);
    draw_status(g);
    return seen;
}

static BOOL open_main(struct Gui *g)
{
    WORD bx = (WORD)(g->bor_l + g->bor_r), by = (WORD)(g->bor_t + wmax(g->bor_b, 10)), nw, nh, rw, rh;
    main_need(g, 2, 5, 2, &nw, &nh);
    rest_need(g, 2, 3, &rw, &rh);
    if ((wmax(nw, rw) + bx > g->scr->Width || wmax(nh, rh) + by > g->scr->Height) && g->fh > 8 &&
        (g->tf = OpenFont(&topaz8)) != NULL) {
        g->font = &topaz8; g->fh = 8; g->cw = 8; g->baseline = g->tf->tf_Baseline;
    }
    main_need(g, g->fh >= 12 ? 6 : 4, 6, 10, &nw, &nh);
    g->win = open_win_size(g, AMIBACKUP_VERTITLE, (UWORD)wmax(nw + bx, 640), (UWORD)wmax(nh + by, 400));
    if (!g->win) return FALSE;
    if (g->tf || g->scr->RastPort.Font) SetFont(g->win->RPort, g->tf ? g->tf : g->scr->RastPort.Font);      /* the status line */
    main_need(g, 2, 5, 2, &nw, &nh);
    set_limits(g->win, nw, nh);
    main_fit(g);
    return g->glist != NULL;
}

int gui_run(void)
{
    struct Gui *g = (struct Gui *)AllocVec(sizeof(*g), MEMF_PUBLIC | MEMF_CLEAR);
    int rc = 0;
    if (!g) return 20;
    init_list(&g->lines);
    g->sel = g->permille = -1;
    g->scr = LockPubScreen(NULL);
    if (!g->scr) { FreeVec(g); return 20; }
    g->vi = GetVisualInfoA(g->scr, NULL);
    if (!g->vi) { rc = 20; goto done; }
    font_sizes(g);
    g->bor_l = g->scr->WBorLeft;
    g->bor_t = (UWORD)(g->scr->WBorTop + g->fh + 1);
    g->bor_r = g->scr->WBorRight;
    g->bor_b = g->scr->WBorBottom;

    fill_jobs(g, NULL);
    if (!open_main(g)) { rc = 20; goto done; }
    fill_jobs(g, NULL);
    update_sched_button(g);
    add_line(g, GS(MSG_WELCOME));

    while (!g->quit) {
        struct IntuiMessage *m;
        if (main_fit(g) & SEEN_CLOSE) break;
        WaitPort(g->win->UserPort);
        while ((m = GT_GetIMsg(g->win->UserPort)) != NULL) {
            ULONG cls = m->Class;
            UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            handle(g, cls, code, gad);
            if (g->quit || cls == IDCMP_NEWSIZE) break;           /* main_fit() above */
        }
    }
done:
    if (g->win) {
        struct Node *n, *next;
        if (g->glist) lines_detach(g);
        for (n = g->lines.lh_Head; (next = n->ln_Succ) != NULL; n = next) FreeVec(n);
        CloseWindow(g->win);
    }
    if (g->glist) FreeGadgets(g->glist);
    if (g->tf) CloseFont(g->tf);
    if (g->vi) FreeVisualInfo(g->vi);
    UnlockPubScreen(NULL, g->scr);
    FreeVec(g);
    return rc;
}

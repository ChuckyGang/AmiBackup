/*
 * schedui.c - the scheduler as a commodity, with a status window.
 *
 * Exchange lists it as "AmiBackup": Show/Hide open and close the status
 * window, Disable stops new jobs from starting, Kill stops the scheduler.
 * The hotkey (CX_POPKEY, "ctrl alt b" by default) shows the window too.
 *
 * The window shows what runs (job, file, files and bytes so far) or which
 * job comes next, with Pause/Resume, Stop job and Hide.  While a job is
 * paused the scheduler waits inside the job's Stop check, so nothing is
 * left half open for longer than the pause.
 *
 * On the host (AMIBACKUP_HOST) there is no Exchange: a stand-in reads
 * commands from the file $AMIBACKUP_SCHED_CTL (pause, resume, cancel,
 * quit, one a line) and appends what it would show to <that file>.status,
 * so the tests can drive the scheduler.
 */
#include "ab.h"

#ifdef AMIBACKUP_HOST
/* ------------------------------------------------------------------ */
/* host stand-in                                                       */
/* ------------------------------------------------------------------ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct SchedUI {
    char ctl[512], status[520];
    BOOL paused;
};

static void st_line(SchedUI *u, const char *a, const char *b)
{
    FILE *f = fopen(u->status, "a");
    if (f) { fprintf(f, "%s %s\n", a, b ? b : "-"); fclose(f); }
}

SchedUI *sui_open(const char *popkey, BOOL popup)
{
    const char *c = getenv("AMIBACKUP_SCHED_CTL");
    SchedUI *u;
    (void)popkey; (void)popup;
    if (!c || !c[0]) return NULL;
    u = (SchedUI *)mem_alloc(sizeof(SchedUI));
    if (!u) return NULL;
    ab_strlcpy(u->ctl, c, sizeof(u->ctl));
    snprintf(u->status, sizeof(u->status), "%s.status", c);
    st_line(u, "open", NULL);
    return u;
}

void sui_close(SchedUI *u)
{
    if (!u) return;
    st_line(u, "close", NULL);
    mem_free(u);
}

LONG sui_poll(SchedUI *u, ULONG ticks)
{
    LONG e = SUI_NONE;
    FILE *f;
    if (u && (f = fopen(u->ctl, "r")) != NULL) {
        char line[64];
        while (fgets(line, sizeof(line), f)) {
            ab_trim(line);
            if (!strcmp(line, "pause")) { u->paused = TRUE; st_line(u, "paused", NULL); }
            else if (!strcmp(line, "resume")) { u->paused = FALSE; if (e == SUI_NONE) e = SUI_WAKE; st_line(u, "resumed", NULL); }
            else if (!strcmp(line, "cancel")) { if (e != SUI_QUIT) e = SUI_CANCEL; }
            else if (!strcmp(line, "quit")) e = SUI_QUIT;
        }
        fclose(f);
        unlink(u->ctl);
    }
    if (e == SUI_NONE && ticks) plat_delay(ticks);
    return e;
}

BOOL sui_paused(SchedUI *u) { return u && u->paused; }
BOOL sui_disabled(SchedUI *u) { (void)u; return FALSE; }

void sui_job(SchedUI *u, const char *job, LONG mode)
{
    (void)mode;
    if (u) st_line(u, "job", job);
}

void sui_progress(SchedUI *u, const char *what, ULONG files, ABQ bytes)
{
    (void)u; (void)what; (void)files; (void)bytes;
}

void sui_next(SchedUI *u, const char *job, const ABDate *when)
{
    char d[40];
    if (!u) return;
    if (job) { ab_datestr(when, d, sizeof(d)); st_line(u, "next", job); }
    else st_line(u, "next", NULL);
}

#else
/* ------------------------------------------------------------------ */
/* AmigaOS: commodity + GadTools window                                */
/* ------------------------------------------------------------------ */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <libraries/gadtools.h>
#include <libraries/commodities.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/commodities.h>
#include "gt_compat.h"
#include "version.h"
#include "locale_support.h"

extern struct IntuitionBase *IntuitionBase;
extern struct GfxBase       *GfxBase;
extern struct Library       *GadToolsBase;
struct Library *CxBase = NULL;

#define EVT_HOTKEY 1

enum { SID_STATE = 1, SID_FILE, SID_DONE, SID_NEXT, SID_PAUSE, SID_STOP, SID_HIDE };

struct SchedUI {
    BOOL            own_int, own_gfx, own_gt;       /* libraries we opened */
    struct MsgPort *cxport;
    CxObj          *broker;
    struct MsgPort *tport;
    struct timerequest *treq;
    BOOL            tpending;

    struct Screen  *scr;
    APTR            vi;
    struct Window  *win;
    struct Gadget  *glist, *g_state, *g_file, *g_done, *g_next, *g_pause, *g_stop;
    WORD            winx, winy;                     /* where it was, for the next Show */

    BOOL            paused, disabled, running;
    char            job[32];
    LONG            mode;
    ULONG           files;
    ABQ             bytes;
    ULONG           lastdraw;                       /* ticks, to draw progress twice a second */
    char            t_state[80], t_file[AB_PATHLEN], t_done[64], t_next[80];
};

static ULONG now_ticks(void)
{
    ABDate d;
    plat_now(&d);
    return (d.days * 1440UL + d.mins) * 3000UL + d.ticks;
}

static void set_text(SchedUI *u, struct Gadget *g, const char *s)
{
    struct TagItem t[2];
    if (!u->win || !g) return;
    t[0].ti_Tag = GTTX_Text; t[0].ti_Data = (ULONG)s;
    t[1].ti_Tag = TAG_DONE;  t[1].ti_Data = 0;
    GT_SetGadgetAttrsA(g, u->win, NULL, t);
}

static void ghost(SchedUI *u, struct Gadget *g, BOOL off)
{
    struct TagItem t[2];
    if (!u->win || !g) return;
    t[0].ti_Tag = GA_Disabled; t[0].ti_Data = off;
    t[1].ti_Tag = TAG_DONE;    t[1].ti_Data = 0;
    GT_SetGadgetAttrsA(g, u->win, NULL, t);
}

/* the texts from the state */
static void make_texts(SchedUI *u)
{
    if (u->running)
        snprintf(u->t_state, sizeof(u->t_state), GS(u->paused ? MSG_SUI_PAUSEDJOB : MSG_SUI_RUNNING), u->job);
    else if (u->disabled)
        ab_strlcpy(u->t_state, GS(MSG_SUI_DISABLED), sizeof(u->t_state));
    else if (u->paused)
        ab_strlcpy(u->t_state, GS(MSG_SUI_PAUSED), sizeof(u->t_state));
    else
        ab_strlcpy(u->t_state, GS(MSG_SUI_WAITING), sizeof(u->t_state));
    if (u->running) {
        char sz[24];
        ab_sizestr(u->bytes, sz, sizeof(sz));
        snprintf(u->t_done, sizeof(u->t_done), GS(MSG_SUI_DONE), u->files, sz);
    } else {
        u->t_done[0] = 0;
        u->t_file[0] = 0;
    }
}

static void draw_all(SchedUI *u)
{
    make_texts(u);
    set_text(u, u->g_state, u->t_state);
    set_text(u, u->g_file, u->t_file);
    set_text(u, u->g_done, u->t_done);
    set_text(u, u->g_next, u->t_next);
    ghost(u, u->g_stop, !u->running);
    u->lastdraw = now_ticks();
}

static struct Gadget *mk(struct Gadget *prev, struct NewGadget *ng, ULONG kind, const char *label, UWORD id,
                         ULONG flags, ULONG t1, ULONG d1, ULONG t2, ULONG d2)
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

static void win_close(SchedUI *u)
{
    if (u->win) {
        u->winx = u->win->LeftEdge;
        u->winy = u->win->TopEdge;
        CloseWindow(u->win);
        u->win = NULL;
    }
    if (u->glist) { FreeGadgets(u->glist); u->glist = NULL; }
    if (u->vi) { FreeVisualInfo(u->vi); u->vi = NULL; }
    if (u->scr) { UnlockPubScreen(NULL, u->scr); u->scr = NULL; }
    u->g_state = u->g_file = u->g_done = u->g_next = u->g_pause = u->g_stop = NULL;
}

static BOOL win_open(SchedUI *u)
{
    struct NewGadget ng;
    struct Gadget *prev;
    struct TagItem wt[12];
    UWORD fh, cw, bl, bt, br, bb, lbl = 0, w, h, iw, pad = 4, rh, bw, y;
    static const LONG labels[] = { MSG_SUI_L_STATE, MSG_SUI_L_FILE, MSG_SUI_L_DONE, MSG_SUI_L_NEXT };
    LONG i;
    if (u->win) { WindowToFront(u->win); ActivateWindow(u->win); return TRUE; }
    u->scr = LockPubScreen(NULL);
    if (!u->scr) return FALSE;
    u->vi = GetVisualInfoA(u->scr, NULL);
    if (!u->vi) { win_close(u); return FALSE; }
    fh = u->scr->Font->ta_YSize;
    cw = u->scr->RastPort.Font && u->scr->RastPort.Font->tf_XSize ? u->scr->RastPort.Font->tf_XSize : 8;
    bl = u->scr->WBorLeft; br = u->scr->WBorRight; bb = u->scr->WBorBottom;
    bt = (UWORD)(u->scr->WBorTop + fh + 1);
    for (i = 0; i < 4; i++) {
        const char *s = GS(labels[i]);
        UWORD tw = (UWORD)TextLength(&u->scr->RastPort, (CONST_STRPTR)s, strlen(s));
        if (tw > lbl) lbl = tw;
    }
    lbl += 8;
    rh = (UWORD)(fh + 6);
    w = (UWORD)(bl + br + pad * 2 + lbl + 46 * cw);
    if (w > u->scr->Width) w = u->scr->Width;
    iw = (UWORD)(w - bl - br);
    bw = (UWORD)((iw - pad * 4) / 3);

    if (!CreateContext(&u->glist)) { win_close(u); return FALSE; }
    prev = u->glist;
    memset(&ng, 0, sizeof(ng));
    ng.ng_VisualInfo = u->vi;
    ng.ng_TextAttr = u->scr->Font;
    ng.ng_LeftEdge = bl + pad + lbl;
    ng.ng_Width = iw - pad * 2 - lbl;
    ng.ng_Height = rh;
    y = bt + pad;
    ng.ng_TopEdge = y;
    prev = u->g_state = mk(prev, &ng, TEXT_KIND, GS(MSG_SUI_L_STATE), SID_STATE, PLACETEXT_LEFT, GTTX_Border, TRUE, 0, 0);
    y += rh + pad; ng.ng_TopEdge = y;
    prev = u->g_file = mk(prev, &ng, TEXT_KIND, GS(MSG_SUI_L_FILE), SID_FILE, PLACETEXT_LEFT, GTTX_Border, TRUE, 0, 0);
    y += rh + pad; ng.ng_TopEdge = y;
    prev = u->g_done = mk(prev, &ng, TEXT_KIND, GS(MSG_SUI_L_DONE), SID_DONE, PLACETEXT_LEFT, GTTX_Border, TRUE, 0, 0);
    y += rh + pad; ng.ng_TopEdge = y;
    prev = u->g_next = mk(prev, &ng, TEXT_KIND, GS(MSG_SUI_L_NEXT), SID_NEXT, PLACETEXT_LEFT, GTTX_Border, TRUE, 0, 0);
    y += rh + pad * 2;
    ng.ng_TopEdge = y; ng.ng_Height = (UWORD)(fh + 4); ng.ng_Width = bw;
    ng.ng_LeftEdge = bl + pad;
    prev = u->g_pause = mk(prev, &ng, BUTTON_KIND, GS(u->paused ? MSG_SUI_RESUME : MSG_SUI_PAUSE), SID_PAUSE, PLACETEXT_IN, 0, 0, 0, 0);
    ng.ng_LeftEdge = (UWORD)(bl + pad * 2 + bw);
    prev = u->g_stop = mk(prev, &ng, BUTTON_KIND, GS(MSG_SUI_STOP), SID_STOP, PLACETEXT_IN, GA_Disabled, !u->running, 0, 0);
    ng.ng_LeftEdge = (UWORD)(bl + iw - pad - bw);
    prev = mk(prev, &ng, BUTTON_KIND, GS(MSG_SUI_HIDE), SID_HIDE, PLACETEXT_IN, 0, 0, 0, 0);
    if (!prev) { win_close(u); return FALSE; }
    h = (UWORD)(y + fh + 4 + pad + bb);

    i = 0;
    wt[i].ti_Tag = WA_Left;      wt[i++].ti_Data = u->winx >= 0 ? (ULONG)u->winx : (ULONG)((u->scr->Width - w) / 2);
    wt[i].ti_Tag = WA_Top;       wt[i++].ti_Data = u->winy >= 0 ? (ULONG)u->winy : (ULONG)((u->scr->Height - h) / 2);
    wt[i].ti_Tag = WA_Width;     wt[i++].ti_Data = w;
    wt[i].ti_Tag = WA_Height;    wt[i++].ti_Data = h;
    wt[i].ti_Tag = WA_Title;     wt[i++].ti_Data = (ULONG)GS(MSG_SUI_TITLE);
    wt[i].ti_Tag = WA_Gadgets;   wt[i++].ti_Data = (ULONG)u->glist;
    wt[i].ti_Tag = WA_PubScreen; wt[i++].ti_Data = (ULONG)u->scr;
    wt[i].ti_Tag = WA_IDCMP;     wt[i++].ti_Data = IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_REFRESHWINDOW | BUTTONIDCMP;
    wt[i].ti_Tag = WA_Flags;     wt[i++].ti_Data = WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
                                                   WFLG_ACTIVATE | WFLG_SMART_REFRESH;
    wt[i].ti_Tag = TAG_DONE;     wt[i].ti_Data = 0;
    u->win = OpenWindowTagList(NULL, wt);
    if (!u->win) { win_close(u); return FALSE; }
    GT_RefreshWindow(u->win, NULL);
    draw_all(u);
    return TRUE;
}

static void timer_start(SchedUI *u, ULONG ticks)
{
    if (!u->treq || u->tpending || !ticks) return;
    u->treq->tr_node.io_Command = TR_ADDREQUEST;
    u->treq->tr_time.tv_secs = ticks / 50;
    u->treq->tr_time.tv_micro = (ticks % 50) * 20000UL;
    SendIO((struct IORequest *)u->treq);
    u->tpending = TRUE;
}

static void timer_stop(SchedUI *u)
{
    if (!u->tpending) return;
    if (!CheckIO((struct IORequest *)u->treq)) AbortIO((struct IORequest *)u->treq);
    WaitIO((struct IORequest *)u->treq);
    u->tpending = FALSE;
}

SchedUI *sui_open(const char *popkey, BOOL popup)
{
    SchedUI *u = (SchedUI *)mem_alloc(sizeof(SchedUI));
    struct NewBroker nb;
    if (!u) return NULL;
    u->winx = u->winy = -1;
    if (!IntuitionBase) { IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37); u->own_int = TRUE; }
    if (!GfxBase) { GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 37); u->own_gfx = TRUE; }
    if (!GadToolsBase) { GadToolsBase = OpenLibrary("gadtools.library", 37); u->own_gt = TRUE; }
    CxBase = OpenLibrary("commodities.library", 37);

    u->tport = CreateMsgPort();
    if (u->tport) {
        u->treq = (struct timerequest *)CreateIORequest(u->tport, sizeof(struct timerequest));
        if (u->treq && OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)u->treq, 0)) {
            DeleteIORequest((struct IORequest *)u->treq);
            u->treq = NULL;
        }
    }

    if (CxBase && (u->cxport = CreateMsgPort()) != NULL) {
        memset(&nb, 0, sizeof(nb));
        nb.nb_Version = NB_VERSION;
        nb.nb_Name = (STRPTR)"AmiBackup";
        nb.nb_Title = (STRPTR)AMIBACKUP_VERTITLE;
        nb.nb_Descr = (STRPTR)GS(MSG_SUI_DESCR);
        nb.nb_Unique = NBU_UNIQUE | NBU_NOTIFY;
        nb.nb_Flags = COF_SHOW_HIDE;
        nb.nb_Port = u->cxport;
        u->broker = CxBroker(&nb, NULL);
        if (u->broker) {
            if (popkey && popkey[0]) {
                CxObj *filter = CreateCxObj(CX_FILTER, (LONG)popkey, 0);
                if (filter) {
                    AttachCxObj(filter, CreateCxObj(CX_SEND, (LONG)u->cxport, EVT_HOTKEY));
                    AttachCxObj(filter, CreateCxObj(CX_TRANSLATE, 0, 0));
                    if (CxObjError(filter)) DeleteCxObjAll(filter);      /* a bad hotkey: none */
                    else AttachCxObj(u->broker, filter);
                }
            }
            ActivateCxObj(u->broker, 1);
        }
    }
    make_texts(u);
    ab_strlcpy(u->t_next, GS(MSG_SUI_NONEXT), sizeof(u->t_next));
    if (popup && IntuitionBase && GadToolsBase && GfxBase) win_open(u);
    return u;
}

void sui_close(SchedUI *u)
{
    if (!u) return;
    win_close(u);
    if (u->broker) DeleteCxObjAll(u->broker);
    if (u->cxport) {
        struct Message *m;
        while ((m = GetMsg(u->cxport)) != NULL) ReplyMsg(m);
        DeleteMsgPort(u->cxport);
    }
    if (u->treq) { timer_stop(u); CloseDevice((struct IORequest *)u->treq); DeleteIORequest((struct IORequest *)u->treq); }
    if (u->tport) DeleteMsgPort(u->tport);
    if (CxBase) { CloseLibrary(CxBase); CxBase = NULL; }
    if (u->own_gt && GadToolsBase) { CloseLibrary(GadToolsBase); GadToolsBase = NULL; }
    if (u->own_gfx && GfxBase) { CloseLibrary((struct Library *)GfxBase); GfxBase = NULL; }
    if (u->own_int && IntuitionBase) { CloseLibrary((struct Library *)IntuitionBase); IntuitionBase = NULL; }
    mem_free(u);
}

/* The Pause button's text changes: GadTools has no way to relabel a
 * button, so the window is made again in the same place. */
static void remake(SchedUI *u)
{
    if (!u->win) return;
    win_close(u);
    win_open(u);
}

static LONG serve(SchedUI *u)
{
    LONG e = SUI_NONE;
    if (u->cxport) {
        CxMsg *m;
        while ((m = (CxMsg *)GetMsg(u->cxport)) != NULL) {
            ULONG type = CxMsgType(m), id = (ULONG)CxMsgID(m);
            ReplyMsg((struct Message *)m);
            if (type == CXM_IEVENT && id == EVT_HOTKEY) win_open(u);
            else if (type == CXM_COMMAND) {
                switch (id) {
                case CXCMD_APPEAR: case CXCMD_UNIQUE: win_open(u); break;
                case CXCMD_DISAPPEAR: win_close(u); break;
                case CXCMD_DISABLE: ActivateCxObj(u->broker, 0); u->disabled = TRUE; draw_all(u); break;
                case CXCMD_ENABLE: ActivateCxObj(u->broker, 1); u->disabled = FALSE; draw_all(u); if (e == SUI_NONE) e = SUI_WAKE; break;
                case CXCMD_KILL: e = SUI_QUIT; break;
                }
            }
        }
    }
    while (u->win) {
        struct IntuiMessage *im = GT_GetIMsg(u->win->UserPort);
        ULONG cls;
        UWORD id;
        if (!im) break;
        cls = im->Class;
        id = (cls == IDCMP_GADGETUP) ? ((struct Gadget *)im->IAddress)->GadgetID : 0;
        GT_ReplyIMsg(im);
        if (cls == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(u->win); GT_EndRefresh(u->win, TRUE); }
        else if (cls == IDCMP_CLOSEWINDOW || id == SID_HIDE) { win_close(u); break; }
        else if (id == SID_PAUSE) {
            u->paused = !u->paused;
            if (!u->paused && e == SUI_NONE) e = SUI_WAKE;
            remake(u);
            break;                          /* the old port is gone */
        } else if (id == SID_STOP && u->running) {
            struct EasyStruct es;
            ULONG arg;
            memset(&es, 0, sizeof(es));
            es.es_StructSize = sizeof(es);
            es.es_Title = (UBYTE *)GS(MSG_SUI_TITLE);
            es.es_TextFormat = (UBYTE *)GS(MSG_SUI_ASKSTOP);
            es.es_GadgetFormat = (UBYTE *)GS(MSG_ASK_YESNO);
            arg = (ULONG)u->job;                        /* the argument array: one %s */
            if (EasyRequestArgs(u->win, &es, NULL, (APTR)&arg) == 1) e = SUI_CANCEL;
        }
    }
    return e;
}

LONG sui_poll(SchedUI *u, ULONG ticks)
{
    LONG e;
    if (!u) { if (ticks) plat_delay(ticks); return SUI_NONE; }
    e = serve(u);
    if (e != SUI_NONE || !ticks) return e;
    if (!u->treq) { plat_delay(ticks); return serve(u); }
    timer_start(u, ticks);
    {
        ULONG sigs = SIGBREAKF_CTRL_C | (1UL << u->tport->mp_SigBit);
        ULONG got;
        if (u->cxport) sigs |= 1UL << u->cxport->mp_SigBit;
        if (u->win) sigs |= 1UL << u->win->UserPort->mp_SigBit;
        got = Wait(sigs);
        if (got & SIGBREAKF_CTRL_C) e = SUI_QUIT;
        if (!(got & (1UL << u->tport->mp_SigBit))) timer_stop(u);
        else { WaitIO((struct IORequest *)u->treq); u->tpending = FALSE; }
    }
    if (e == SUI_NONE) e = serve(u);
    return e;
}

BOOL sui_paused(SchedUI *u) { return u && u->paused; }
BOOL sui_disabled(SchedUI *u) { return u && u->disabled; }

void sui_job(SchedUI *u, const char *job, LONG mode)
{
    if (!u) return;
    u->running = job != NULL;
    ab_strlcpy(u->job, job ? job : "", sizeof(u->job));
    u->mode = mode;
    u->files = 0;
    u->bytes = 0;
    u->t_file[0] = 0;
    draw_all(u);
}

void sui_progress(SchedUI *u, const char *what, ULONG files, ABQ bytes)
{
    ULONG t;
    if (!u) return;
    u->files = files;
    u->bytes = bytes;
    if (what) ab_strlcpy(u->t_file, what, sizeof(u->t_file));
    if (!u->win) return;
    t = now_ticks();
    if (t - u->lastdraw < 25) return;          /* twice a second is enough */
    draw_all(u);
}

void sui_next(SchedUI *u, const char *job, const ABDate *when)
{
    char d[40];
    if (!u) return;
    if (job) {
        ab_datestr(when, d, sizeof(d));
        if (strlen(d) > 16) d[16] = 0;          /* no seconds */
        snprintf(u->t_next, sizeof(u->t_next), "%s, %s", job, d);
    } else ab_strlcpy(u->t_next, GS(MSG_SUI_NONEXT), sizeof(u->t_next));
    draw_all(u);
}
#endif

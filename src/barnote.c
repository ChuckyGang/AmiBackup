/*
 * barnote.c - "Backup 43%" at the right end of the Workbench title bar
 * while a job with TitleBar=Yes runs.
 *
 * A window without borders or gadgets, as high as the title bar and in its
 * colours, just left of the screen's depth gadget.  It is never made
 * active and asks for no messages.  Without a Workbench screen (a job at
 * boot time) it appears as soon as there is one.
 */
#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <intuition/imageclass.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>

#include "ab.h"
#include "locale_support.h"

extern struct IntuitionBase *IntuitionBase;
extern struct GfxBase       *GfxBase;

static struct Window *win;
static BOOL  wanted;
static UWORD textpen, backpen;
static WORD  base;                       /* of the text */
static LONG  shown;                      /* per cent, -1 = none, -2 = nothing drawn yet */

/* the width of the screen's depth gadget */
static WORD depth_width(struct DrawInfo *dri)
{
    struct TagItem t[3];
    APTR im;
    WORD w = 24;
    t[0].ti_Tag = SYSIA_DrawInfo; t[0].ti_Data = (ULONG)dri;
    t[1].ti_Tag = SYSIA_Which;    t[1].ti_Data = SDEPTHIMAGE;
    t[2].ti_Tag = TAG_DONE;       t[2].ti_Data = 0;
    im = NewObjectA(NULL, (CONST_STRPTR)"sysiclass", t);
    if (im) { w = ((struct Image *)im)->Width; DisposeObject(im); }
    return w;
}

static void open_note(void)
{
    struct Screen *scr = LockPubScreen((CONST_STRPTR)"Workbench");
    struct DrawInfo *dri;
    if (!scr) return;
    dri = GetScreenDrawInfo(scr);
    if (dri) {
        struct TagItem t[12];
        struct RastPort rp;
        char s[60];
        WORD w, i = 0;
        InitRastPort(&rp);
        SetFont(&rp, dri->dri_Font);
        snprintf(s, sizeof(s), GS(MSG_BAR_PERCENT), 100L);
        w = (WORD)(TextLength(&rp, (CONST_STRPTR)s, strlen(s)) + 12);
        textpen = dri->dri_Pens[dri->dri_NumPens > BARDETAILPEN ? BARDETAILPEN : DETAILPEN];
        backpen = dri->dri_Pens[dri->dri_NumPens > BARBLOCKPEN ? BARBLOCKPEN : BLOCKPEN];
        base = (WORD)(scr->BarVBorder + dri->dri_Font->tf_Baseline);
        t[i].ti_Tag = WA_PubScreen;     t[i++].ti_Data = (ULONG)scr;
        t[i].ti_Tag = WA_Left;          t[i++].ti_Data = (ULONG)(scr->Width - depth_width(dri) - w - 4);
        t[i].ti_Tag = WA_Top;           t[i++].ti_Data = 0;
        t[i].ti_Tag = WA_Width;         t[i++].ti_Data = (ULONG)w;
        t[i].ti_Tag = WA_Height;        t[i++].ti_Data = (ULONG)scr->BarHeight;    /* its bottom line stays */
        t[i].ti_Tag = WA_Borderless;    t[i++].ti_Data = TRUE;
        t[i].ti_Tag = WA_Activate;      t[i++].ti_Data = FALSE;
        t[i].ti_Tag = WA_SmartRefresh;  t[i++].ti_Data = TRUE;
        t[i].ti_Tag = WA_NoCareRefresh; t[i++].ti_Data = TRUE;
        t[i].ti_Tag = TAG_DONE;         t[i].ti_Data = 0;
        win = OpenWindowTagList(NULL, t);
        if (win) SetFont(win->RPort, dri->dri_Font);
        shown = -2;
        FreeScreenDrawInfo(scr, dri);
    }
    UnlockPubScreen(NULL, scr);
}

void plat_bar_begin(void)
{
    if (!IntuitionBase) IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    if (!GfxBase) GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 37);   /* main() closes them */
    wanted = IntuitionBase && GfxBase;
    plat_bar_show(-1);
}

void plat_bar_show(LONG permille)
{
    char s[60];
    LONG pct = permille < 0 ? -1 : permille / 10;
    WORD len, x;
    if (!wanted) return;
    if (!win) open_note();
    if (!win || pct == shown) return;
    shown = pct;
    if (pct < 0) ab_strlcpy(s, GS(MSG_BAR_BUSY), sizeof(s));
    else snprintf(s, sizeof(s), GS(MSG_BAR_PERCENT), pct);
    len = (WORD)strlen(s);
    while (len && TextLength(win->RPort, (CONST_STRPTR)s, len) > win->Width - 4) len--;
    x = (WORD)((win->Width - TextLength(win->RPort, (CONST_STRPTR)s, len)) / 2);
    SetAPen(win->RPort, backpen);
    RectFill(win->RPort, 0, 0, win->Width - 1, win->Height - 1);
    SetAPen(win->RPort, textpen);
    SetDrMd(win->RPort, JAM1);
    Move(win->RPort, x, base);
    Text(win->RPort, (CONST_STRPTR)s, len);
}

void plat_bar_end(void)
{
    if (win) CloseWindow(win);
    win = NULL;
    wanted = FALSE;
}

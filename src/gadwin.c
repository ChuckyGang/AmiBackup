/*
 * gadwin.c - what the windows share (see gadwin.h).
 */
#ifdef AMIBACKUP_HOST
#include "amiga_compat.h"
#endif
#include <exec/types.h>
#include <intuition/intuition.h>
#include <graphics/rastport.h>
#include <libraries/gadtools.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include "gt_compat.h"
#include "gadwin.h"
#include "locale_support.h"

ULONG swap_gads(struct Window *w, struct Gadget *old, struct Gadget *gl, UWORD stopid)
{
    ULONG seen = 0;
    if (old) {
        struct IntuiMessage *m;
        WORD x1 = (WORD)(w->Width - w->BorderRight - 1), y1 = (WORD)(w->Height - w->BorderBottom - 1);
        RemoveGList(w, old, -1);
        while ((m = GT_GetIMsg(w->UserPort)) != NULL) {
            ULONG c = m->Class;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            if (c == IDCMP_GADGETUP && stopid && gad->GadgetID == stopid) seen |= SEEN_STOP;
            GT_ReplyIMsg(m);
            if (c == IDCMP_REFRESHWINDOW) { GT_BeginRefresh(w); GT_EndRefresh(w, TRUE); }
            else if (c == IDCMP_CLOSEWINDOW) seen |= SEEN_CLOSE;
        }
        FreeGadgets(old);
        SetAPen(w->RPort, 0);
        SetDrMd(w->RPort, JAM1);
        if (x1 >= w->BorderLeft && y1 >= w->BorderTop) RectFill(w->RPort, w->BorderLeft, w->BorderTop, x1, y1);
        RefreshWindowFrame(w);
    }
    AddGList(w, gl, (UWORD)~0, -1, NULL);
    RefreshGList(gl, w, NULL, -1);
    GT_RefreshWindow(w, NULL);
    return seen;
}

void set_limits(struct Window *w, WORD iw, WORD ih)
{
    iw += w->BorderLeft + w->BorderRight;
    ih += w->BorderTop + w->BorderBottom;
    WindowLimits(w, iw < w->Width ? iw : w->Width, ih < w->Height ? ih : w->Height, (ULONG)~0, (ULONG)~0);
}

void prog_text(const Progress *p, char *buf, ULONG size)
{
    char b[24], s[24], v[24];
    ab_sizestr(p->bytes, b, sizeof(b));
    ab_sizestr(p->skipbytes, s, sizeof(s));
    switch (p->phase) {
    case PRG_COUNT:   snprintf(buf, size, GS(MSG_PRG_COUNT), p->files, b); return;
    case PRG_VERIFY:  snprintf(buf, size, GS(MSG_PRG_VERIFY), p->files, b); break;
    case PRG_RESTORE: snprintf(buf, size, GS(MSG_PRG_RESTORE), p->files, b, p->skipped, s); break;
    default:          snprintf(buf, size, GS(MSG_PRG_BACKUP), p->files, b, p->skipped, s); break;
    }
    if (p->speed) {
        ab_sizestr(p->speed, v, sizeof(v));
        ab_strlcat(buf, "  ", size);
        ab_strlcat(buf, v, size);
        ab_strlcat(buf, GS(MSG_PRG_PERSEC), size);
    }
}

void prog_bar(struct Window *w, WORD x, WORD y, WORD cw, WORD fh, WORD baseline, LONG permille, const char *file)
{
    struct RastPort *rp = w->RPort;
    struct DrawInfo *dri = GetScreenDrawInfo(w->WScreen);
    const UWORD *pen;
    char t[AB_NAMELEN + 12];
    WORD pw = (WORD)TextLength(rp, (CONST_STRPTR)"100%", 4), bw, x1, y1 = (WORD)(y + prog_height(fh) - 1), fill, tx, room;
    ULONG len;
    if (!dri) return;
    pen = dri->dri_Pens;
    bw = file ? (WORD)(cw / 2) : (WORD)(cw - pw - 8);
    if (bw < 20) goto out;
    x1 = (WORD)(x + bw - 1);
    SetDrMd(rp, JAM1);
    SetAPen(rp, pen[SHADOWPEN]);                          /* a recessed frame */
    RectFill(rp, x, y, x1, y);
    RectFill(rp, x, y, x, y1);
    SetAPen(rp, pen[SHINEPEN]);
    RectFill(rp, x + 1, y1, x1, y1);
    RectFill(rp, x1, y + 1, x1, y1);
    fill = permille > 0 ? (WORD)((LONG)(bw - 4) * permille / 1000) : 0;
    if (fill) {
        SetAPen(rp, pen[FILLPEN]);
        RectFill(rp, x + 2, y + 2, x + 1 + fill, y1 - 2);
    }
    SetAPen(rp, pen[BACKGROUNDPEN]);
    if (fill < bw - 4) RectFill(rp, x + 2 + fill, y + 2, x1 - 2, y1 - 2);

    tx = (WORD)(x1 + 1 + 8);
    room = (WORD)(x + cw - tx);
    if (permille >= 0) snprintf(t, sizeof(t), "%3ld%%", permille / 10);
    else ab_strlcpy(t, file && file[0] ? "    " : "", sizeof(t));
    if (file && file[0]) { ab_strlcat(t, "  ", sizeof(t)); ab_strlcat(t, file, sizeof(t)); }
    len = strlen(t);
    while (len && TextLength(rp, (CONST_STRPTR)t, len) > room) len--;
    pw = len ? (WORD)TextLength(rp, (CONST_STRPTR)t, len) : 0;
    if (pw < room) RectFill(rp, tx + pw, y + 2, tx + room - 1, y + 1 + fh);
    SetAPen(rp, pen[TEXTPEN]);
    SetBPen(rp, pen[BACKGROUNDPEN]);
    SetDrMd(rp, JAM2);                                    /* over the old text: no flicker */
    Move(rp, tx, y + 2 + baseline);
    if (len) Text(rp, (CONST_STRPTR)t, len);
    SetDrMd(rp, JAM1);
out:
    FreeScreenDrawInfo(w->WScreen, dri);
}

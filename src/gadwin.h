#ifndef GADWIN_H
#define GADWIN_H
/*
 * gadwin.c - what the resizable windows share.  Such a window is opened
 * with a size gadget and without gadgets; these are made for its size once
 * it is open, and again when the size changed.
 */
#include <exec/types.h>
#include <intuition/intuition.h>
#include "ab.h"

#define SEEN_CLOSE 1
#define SEEN_STOP  2

/* Put new gadgets in a window in place of the old ones (NULL: none yet),
 * and free those.  Messages still waiting may point to the old gadgets, so
 * they are thrown away; returns what must not get lost of them: SEEN_CLOSE,
 * and SEEN_STOP for a click on the gadget stopid (0: none). */
ULONG swap_gads(struct Window *w, struct Gadget *old, struct Gadget *gl, UWORD stopid);

/* The smallest size (inside the borders) the user may give a window. */
void set_limits(struct Window *w, WORD iw, WORD ih);

/* "Files: 12 written (3.4 MB), 80 skipped (20.1 MB)  512.0 KB/s" */
void prog_text(const Progress *p, char *buf, ULONG size);

/* The progress bar in the window's font, cw pixels wide and prog_height()
 * high: the bar, the percentage and, unless it is NULL, the file's name.
 * permille -1: not known, an empty bar. */
#define prog_height(fh) ((WORD)((fh) + 4))
void prog_bar(struct Window *w, WORD x, WORD y, WORD cw, WORD fh, WORD baseline, LONG permille, const char *file);

#endif

#ifndef SELTREE_H
#define SELTREE_H
/*
 * seltree.c - the tree of volumes, directories and files with a check box
 * on every line: what a job backs up, or what a restore takes.
 */
#include "ab.h"

/* What the window needs from its owner. */
typedef struct {
    struct Screen *scr;
    APTR           vi;
    UWORD          fh, cw, baseline, bor_l, bor_t, bor_r, bor_b;
} TreeEnv;

/* Edit a job's sources and Include/Exclude rules on the mounted volumes;
 * entries its filters (pattern, size, types) skip are drawn grey.
 * TRUE: Done (j changed); FALSE: Cancel (j as it was). */
BOOL seltree_job(const TreeEnv *e, Job *j);

/* Mark what to restore from one backup.  rules/def_include are the
 * selection restore_run takes (RestoreOpts.sel / sel_default). */
BOOL seltree_restore(const TreeEnv *e, const char *catpath, const CatHdr *h, Job *rules, BOOL *def_include);

/* Pick one directory (the tree without boxes, directories only, with a
 * path field and "New drawer").  TRUE: out holds the path. */
BOOL seltree_pick(const TreeEnv *e, const char *title, const char *initial, char *out, ULONG size);

#endif

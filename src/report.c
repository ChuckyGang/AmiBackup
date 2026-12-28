/*
 * report.c - messages and progress.  Every message also goes to the job
 * log when one is open; warnings and errors are counted.
 */
#include "ab.h"

void rep_msg(Report *r, LONG level, const char *fmt, ...)
{
    char buf[AB_PATHLEN + 200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (!r) { plat_puts(buf); plat_puts("\n"); return; }
    if (level == RL_DEBUG && !r->verbose) return;
    if (level == RL_WARN) r->warnings++;
    if (level == RL_ERROR) r->errors++;
    if (r->log && level != RL_DEBUG) {
        const char *pfx = level == RL_WARN ? "WARNING: " : level == RL_ERROR ? "ERROR: " : "";
        pf_write(r->log, pfx, (LONG)strlen(pfx));
        pf_write(r->log, buf, (LONG)strlen(buf));
        pf_write(r->log, "\n", 1);
    }
    if (r->msg) r->msg(r, level, buf);
}

void rep_divider(Report *r)
{
    if (r && r->divided) return;
    rep_msg(r, RL_INFO, "");
    rep_msg(r, RL_INFO, "--------------------------------------------------");
}

/* ---- progress --------------------------------------------------------- */
#define SHOW_TICKS  10          /* between two calls of the callback      */
#define SPEED_TICKS 150         /* the speed is measured over 3 seconds   */
#define OBJ_KB      4           /* an object costs as much as 4 KB of data */

static LONG permille(const Progress *p)
{
    ULONG t, d;
    if (p->phase == PRG_COUNT || !p->tobj) return -1;
    t = p->tobj; d = p->objs;
    if (!p->byobj) {
        t = t * OBJ_KB + (ULONG)(p->tbytes >> 10);
        d = d * OBJ_KB + (ULONG)((p->base + (p->cur < p->cursize ? p->cur : p->cursize)) >> 10);
    }
    while (t > 4000000UL) { t >>= 1; d >>= 1; }
    if (d >= t) return 999;                      /* 1000 is for rep_finish */
    return (LONG)(d * 1000UL / t);
}

/* bytes in so many ticks, per second (without 64-bit division) */
static ULONG rate(ABQ bytes, ULONG ticks)
{
    if (!ticks) return 0;
    if (bytes < 80000000UL) return (ULONG)bytes * 50UL / ticks;
    bytes >>= 10;
    if (ticks < 50) ticks = 50;
    return ((ULONG)bytes / (ticks / 50)) << 10;
}

static void show(Report *r, BOOL force)
{
    Progress *p = &r->prog;
    ULONG now, w;
    if (!r->progress && !r->bar) return;
    now = ab_ticks();
    if (!force && now - p->tshow < SHOW_TICKS) return;
    p->tshow = now;
    w = now - p->twin;
    if (w >= SPEED_TICKS) {
        ULONG s = rate(p->bytes - p->bwin, w);
        p->speed = s && p->speed ? p->speed / 2 + s / 2 : s;
        p->twin = now;
        p->bwin = p->bytes;
    }
    p->permille = permille(p);
    if (r->bar) plat_bar_show(p->permille);
    if (r->progress) r->progress(r, p);
}

void rep_begin(Report *r)
{
    if (!r) return;
    memset(&r->prog, 0, sizeof(r->prog));
    r->prog.permille = -1;
    r->prog.what = "";
    r->prog.t0 = r->prog.twin = ab_ticks();
    r->prog.tshow = r->prog.t0 - SHOW_TICKS;
}

void rep_count(Report *r, const char *what, BOOL file, ULONG size)
{
    if (!r) return;
    r->prog.tobj++;
    r->prog.tbytes += size;
    if (file) { r->prog.files++; r->prog.bytes += size; }
    r->prog.what = what;
    show(r, FALSE);
    r->prog.what = "";
}

void rep_total(Report *r, ULONG objects)
{
    if (!r) return;
    r->prog.tobj = objects;
    r->prog.byobj = TRUE;
}

void rep_run(Report *r, LONG phase)
{
    Progress *p;
    if (!r) return;
    p = &r->prog;
    p->phase = phase;
    p->files = 0;
    p->bytes = p->bwin = 0;
    p->speed = 0;
    p->t0 = p->twin = ab_ticks();
    show(r, TRUE);
}

void rep_file(Report *r, const char *what, ULONG size)
{
    if (!r) return;
    r->prog.what = what;
    r->prog.cur = 0;
    r->prog.cursize = size;
    show(r, FALSE);
}

void rep_data(Report *r, ULONG n)
{
    if (!r) return;
    r->prog.cur += n;
    r->prog.bytes += n;
    show(r, FALSE);
}

void rep_end(Report *r, LONG how, ULONG size)
{
    Progress *p;
    if (!r) return;
    p = &r->prog;
    p->objs++;
    p->base += size;
    p->cur = p->cursize = 0;
    if (how == RP_DONE) p->files++;
    if (how == RP_SKIP) { p->skipped++; p->skipbytes += size; }
    show(r, FALSE);
    p->what = "";                                /* the caller's buffer may go away */
}

void rep_filtered(Report *r, ULONG size)
{
    if (!r) return;
    r->prog.skipped++;
    r->prog.skipbytes += size;
}

void rep_finish(Report *r)
{
    Progress *p;
    ULONG t;
    if (!r) return;
    p = &r->prog;
    p->what = "";
    t = ab_ticks() - p->t0;
    if (t >= 50 && p->bytes) {
        char s[32];
        ab_sizestr(rate(p->bytes, t), s, sizeof(s));
        t /= 50;
        rep_msg(r, RL_INFO, "Time %lu:%02lu:%02lu, %s per second on average", t / 3600, t / 60 % 60, t % 60, s);
    }
    p->tshow = ab_ticks();
    p->permille = 1000;
    if (r->progress) r->progress(r, p);
}

void rep_paused(Report *r, ULONG ticks)
{
    if (!r) return;
    r->prog.t0 += ticks;
    r->prog.twin += ticks;
}

BOOL rep_aborted(Report *r)
{
    BOOL a = (r && r->aborted) ? r->aborted(r) : plat_break();
    if (a && r) r->stopped = TRUE;
    return a;
}

static void con_msg(Report *r, LONG level, const char *text)
{
    if (level == RL_INFO && r->quiet) return;
    if (level == RL_WARN) plat_puts("Warning: ");
    if (level == RL_ERROR) plat_puts("Error: ");
    plat_puts(text);
    plat_puts("\n");
}

static BOOL con_aborted(Report *r) { (void)r; return plat_break(); }

void rep_console(Report *r)
{
    memset(r, 0, sizeof(*r));
    r->msg = con_msg;
    r->aborted = con_aborted;
}

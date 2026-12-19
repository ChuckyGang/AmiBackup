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

void rep_progress(Report *r, const char *what, ULONG files, ABQ bytes)
{
    if (r && r->progress) r->progress(r, what, files, bytes);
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

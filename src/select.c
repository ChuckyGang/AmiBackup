/*
 * select.c - which objects a job (or a restore) takes.
 *
 * Path rules: an Include or Exclude path applies to itself and everything
 * below it; the longest matching rule wins; what no rule covers gets the
 * default.  After that the pattern, size and DataTypes filters apply,
 * except to an object that has an Include rule of its own (the window's
 * way to keep one file the filters would skip).
 */
#include "ab.h"

void sel_init(Select *s, const Job *j, BOOL def_include)
{
    memset(s, 0, sizeof(*s));
    s->job = j;
    s->def_include = def_include;
}

/* Length of a rule path without a trailing '/' (but "DH0:" stays). */
static ULONG rule_len(const char *r)
{
    ULONG l = strlen(r);
    while (l > 1 && r[l - 1] == '/') l--;
    return l;
}

/* Does the rule (length l) cover path? */
static BOOL covers(const char *rule, ULONG l, const char *path)
{
    if (ab_strnicmp(rule, path, l)) return FALSE;
    return path[l] == 0 || path[l] == '/' || rule[l - 1] == ':' || rule[l - 1] == '/';
}

BOOL sel_covers(const char *rule, const char *path)
{
    return covers(rule, rule_len(rule), path);
}

LONG sel_path(const Select *s, const char *full, BOOL *below)
{
    const Job *j = s->job;
    LONG best = -1, dec = s->def_include ? SEL_INCLUDE : SEL_EXCLUDE;
    ULONG fl = strlen(full);
    UWORD i;
    if (below) *below = FALSE;
    if (!j) return dec;
    for (i = 0; i < j->nrules; i++) {
        const char *r = j->rules[i].path;
        ULONG l = rule_len(r);
        if (covers(r, l, full)) {
            if ((LONG)l > best) { best = (LONG)l; dec = j->rules[i].include ? SEL_INCLUDE : SEL_EXCLUDE; }
        } else if (below && j->rules[i].include && l > fl && covers(full, fl, r)) {
            *below = TRUE;
        }
    }
    return dec;
}

LONG sel_filter_reason(const Select *s, const char *full, const PInfo *pi)
{
    const Job *j = s->job;
    if (!j) return SKIP_NONE;
    if (j->pattern[0] && pat_match(j->pattern, pi->name)) return SKIP_PATTERN;
    if (pi->type == REC_FILE || pi->type == REC_HARDFILE) {
        if (j->maxkb && pi->size / 1024 >= j->maxkb && pi->size > j->maxkb * 1024) return SKIP_SIZE;
        if (j->types) {
            ULONG g = plat_dtgroup(full);
            LONG i;
            if (g)
                for (i = 0; i < DT_COUNT; i++)
                    if ((j->types & (1UL << i)) && g == ab_dtgids[i]) return SKIP_TYPE + i;
        }
    }
    return SKIP_NONE;
}

BOOL sel_filtered(const Select *s, const char *full, const PInfo *pi)
{
    LONG r;
    if (!s->job) return FALSE;
    r = job_find_rule(s->job, full);
    if (r >= 0 && s->job->rules[r].include) return FALSE;      /* kept on purpose */
    return sel_filter_reason(s, full, pi) != SKIP_NONE;
}

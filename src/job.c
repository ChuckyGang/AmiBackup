/*
 * job.c - job settings: defaults, the text file (docs/FORMAT.md 6),
 * the path rules.
 */
#include "ab.h"


static const char *const daynames[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

void job_init(Job *j)
{
    memset(j, 0, sizeof(*j));
    j->splitmb = 2047;
    j->fullevery = 7;
    j->fullday = -1;
    j->keepfull = 4;
    j->days = 0x7F;
    j->time = 3 * 60;
    j->catchup = TRUE;
}

void job_free(Job *j)
{
    UWORD i;
    for (i = 0; i < j->nrules; i++) mem_free(j->rules[i].path);
    if (j->rules) mem_free(j->rules);
    j->rules = NULL;
    j->nrules = j->maxrules = 0;
}

BOOL job_copy(Job *dst, const Job *src)
{
    UWORD i;
    *dst = *src;
    dst->rules = NULL;
    dst->nrules = dst->maxrules = 0;
    for (i = 0; i < src->nrules; i++)
        if (!job_add_rule(dst, src->rules[i].path, src->rules[i].include)) return FALSE;
    return TRUE;
}

BOOL job_valid_name(const char *n)
{
    ULONG l = strlen(n);
    if (!l || l > 30) return FALSE;
    for (; *n; n++)
        if (*n == '/' || *n == ':' || *n == '"' || *n == '*' || *n == '?' || *n == '#' || (UBYTE)*n < 32)
            return FALSE;
    return TRUE;
}

LONG job_find_rule(const Job *j, const char *path)
{
    UWORD i;
    for (i = 0; i < j->nrules; i++)
        if (!ab_stricmp(j->rules[i].path, path)) return i;
    return -1;
}

BOOL job_add_rule(Job *j, const char *path, BOOL include)
{
    LONG i = job_find_rule(j, path);
    if (i >= 0) { j->rules[i].include = include; return TRUE; }
    if (j->nrules == j->maxrules) {
        UWORD nm = j->maxrules ? j->maxrules * 2 : 16;
        Rule *n = (Rule *)mem_alloc(sizeof(Rule) * nm);
        if (!n) return FALSE;
        if (j->rules) { memcpy(n, j->rules, sizeof(Rule) * j->nrules); mem_free(j->rules); }
        j->rules = n;
        j->maxrules = nm;
    }
    j->rules[j->nrules].path = ab_strdup(path);
    if (!j->rules[j->nrules].path) return FALSE;
    j->rules[j->nrules].include = include;
    j->nrules++;
    return TRUE;
}

BOOL job_remove_rule(Job *j, const char *path)
{
    LONG i = job_find_rule(j, path);
    if (i < 0) return FALSE;
    mem_free(j->rules[i].path);
    memmove(&j->rules[i], &j->rules[i + 1], sizeof(Rule) * (j->nrules - i - 1));
    j->nrules--;
    return TRUE;
}

static BOOL yes(const char *v) { return ab_stricmp(v, "yes") == 0 || ab_stricmp(v, "on") == 0 || !strcmp(v, "1"); }

static LONG parse_day(const char *v)
{
    LONG i;
    for (i = 0; i < 7; i++) if (!ab_strnicmp(v, daynames[i], 3)) return i;
    return -1;
}

static void parse_list(const char *v, void (*fn)(void *ud, const char *item), void *ud)
{
    char item[64];
    while (*v) {
        ULONG k = 0;
        v = ab_skipws(v);
        while (*v && *v != ',' && k + 1 < sizeof(item)) item[k++] = *v++;
        item[k] = 0;
        ab_trim(item);
        if (item[0]) fn(ud, item);
        while (*v && *v != ',') v++;
        if (*v == ',') v++;
    }
}

static void add_day(void *ud, const char *item)
{
    LONG d = parse_day(item);
    if (d >= 0) ((Job *)ud)->days |= (UBYTE)(1 << d);
}

static BOOL parse_line(Job *j, char *line)
{
    char *eq, *key, *val;
    ab_trim(line);
    if (!line[0] || line[0] == ';' || line[0] == '#') return TRUE;
    eq = ab_strchr(line, '=');
    if (!eq) return TRUE;
    *eq = 0;
    key = line; val = eq + 1;
    ab_trim(key); ab_trim(val);
    if (!ab_stricmp(key, "Name")) ab_strlcpy(j->name, val, sizeof(j->name));
    else if (!ab_stricmp(key, "Destination")) ab_strlcpy(j->dest, val, sizeof(j->dest));
    else if (!ab_stricmp(key, "Directory")) ab_strlcpy(j->dir, val, sizeof(j->dir));
    else if (!ab_stricmp(key, "Source")) {
        if (j->nsrc < AB_MAXSRC && val[0]) ab_strlcpy(j->src[j->nsrc++], val, sizeof(j->src[0]));
    }
    else if (!ab_stricmp(key, "Include")) { if (val[0]) return job_add_rule(j, val, TRUE); }
    else if (!ab_stricmp(key, "Exclude")) { if (val[0]) return job_add_rule(j, val, FALSE); }
    else if ((!ab_stricmp(key, "SkipFiles") || !ab_stricmp(key, "ExcludePattern")) && val[0]) {
        /* ExcludePattern: older jobs' one pattern, which joins the list */
        if (j->skip[0]) ab_strlcat(j->skip, ", ", sizeof(j->skip));
        ab_strlcat(j->skip, val, sizeof(j->skip));
    }
    else if (!ab_stricmp(key, "MaxFileSize")) j->maxkb = strtoul(val, NULL, 10);
    else if (!ab_stricmp(key, "Compression")) {
        ab_strlcpy(j->xpk, val, sizeof(j->xpk));
        if (!ab_stricmp(j->xpk, "none")) j->xpk[0] = 0;
    }
    else if (!ab_stricmp(key, "SplitSize")) j->splitmb = strtoul(val, NULL, 10);
    else if (!ab_stricmp(key, "CheckContents")) j->check = yes(val);
    else if (!ab_stricmp(key, "FullEvery")) j->fullevery = (UWORD)strtoul(val, NULL, 10);
    else if (!ab_stricmp(key, "FullDay")) j->fullday = (WORD)parse_day(val);
    else if (!ab_stricmp(key, "KeepFull")) j->keepfull = (UWORD)strtoul(val, NULL, 10);
    else if (!ab_stricmp(key, "Schedule")) j->sched = yes(val);
    else if (!ab_stricmp(key, "Days")) { j->days = 0; parse_list(val, add_day, j); }
    else if (!ab_stricmp(key, "Time")) {
        ULONG h = strtoul(val, &eq, 10), m = 0;
        if (*eq == ':') m = strtoul(eq + 1, NULL, 10);
        if (h < 24 && m < 60) j->time = (UWORD)(h * 60 + m);
    }
    else if (!ab_stricmp(key, "CatchUp")) j->catchup = yes(val);
    else if (!ab_stricmp(key, "ScriptBefore")) ab_strlcpy(j->before, val, sizeof(j->before));
    else if (!ab_stricmp(key, "ScriptAfter")) ab_strlcpy(j->after, val, sizeof(j->after));
    else if (!ab_stricmp(key, "TitleBar")) j->titlebar = yes(val);
    else if (!ab_stricmp(key, "ScriptAfterAlways")) j->afteralways = yes(val);
    if (j->splitmb < 1) j->splitmb = 1;
    if (j->splitmb > 2047) j->splitmb = 2047;
    return TRUE;
}

BOOL job_load(Job *j, const char *path)
{
    BFile b;
    char line[600];
    ULONG k = 0;
    job_init(j);
    if (!bf_open(&b, path, PF_READ, 4096)) return FALSE;
    b.nocrc = TRUE;
    for (;;) {
        UBYTE c;
        BOOL end = !bf_get(&b, &c, 1);
        if (end || c == '\n') {
            line[k] = 0;
            if (!parse_line(j, line)) { bf_close(&b); return FALSE; }
            k = 0;
            if (end) break;
        } else if (c && c != '\r' && k + 1 < sizeof(line)) {    /* NUL/CR: skip */
            line[k++] = (char)c;
        }
    }
    bf_close(&b);
    return j->name[0] != 0;
}

static void putl(BFile *b, const char *key, const char *val)
{
    bf_put(b, key, strlen(key));
    bf_put(b, "=", 1);
    bf_put(b, val, strlen(val));
    bf_put(b, "\n", 1);
}

BOOL job_save(const Job *j, const char *path)
{
    BFile b;
    char v[300];
    UWORD i;
    if (!bf_open(&b, path, PF_WRITE, 4096)) return FALSE;
    b.nocrc = TRUE;
    {
        static const char head[] = "; AmiBackup job - see docs/FORMAT.md\n";
        bf_put(&b, head, sizeof(head) - 1);
    }
    putl(&b, "Name", j->name);
    putl(&b, "Destination", j->dest);
    if (j->dir[0]) putl(&b, "Directory", j->dir);
    for (i = 0; i < j->nsrc; i++) putl(&b, "Source", j->src[i]);
    for (i = 0; i < j->nrules; i++) putl(&b, j->rules[i].include ? "Include" : "Exclude", j->rules[i].path);
    putl(&b, "SkipFiles", j->skip);
    snprintf(v, sizeof(v), "%lu", j->maxkb);                 putl(&b, "MaxFileSize", v);
    putl(&b, "Compression", j->xpk);
    snprintf(v, sizeof(v), "%lu", j->splitmb);               putl(&b, "SplitSize", v);
    putl(&b, "CheckContents", j->check ? "Yes" : "No");
    snprintf(v, sizeof(v), "%lu", (ULONG)j->fullevery);      putl(&b, "FullEvery", v);
    putl(&b, "FullDay", j->fullday >= 0 && j->fullday < 7 ? daynames[j->fullday] : "");
    snprintf(v, sizeof(v), "%lu", (ULONG)j->keepfull);       putl(&b, "KeepFull", v);
    putl(&b, "Schedule", j->sched ? "Yes" : "No");
    v[0] = 0;
    for (i = 0; i < 7; i++) {
        UWORD d = (UWORD)((i + 1) % 7);                      /* Mon first */
        if (j->days & (1 << d)) { if (v[0]) ab_strlcat(v, ",", sizeof(v)); ab_strlcat(v, daynames[d], sizeof(v)); }
    }
    putl(&b, "Days", v);
    snprintf(v, sizeof(v), "%02lu:%02lu", (ULONG)(j->time / 60), (ULONG)(j->time % 60));
    putl(&b, "Time", v);
    putl(&b, "CatchUp", j->catchup ? "Yes" : "No");
    putl(&b, "ScriptBefore", j->before);
    putl(&b, "ScriptAfter", j->after);
    putl(&b, "TitleBar", j->titlebar ? "Yes" : "No");
    putl(&b, "ScriptAfterAlways", j->afteralways ? "Yes" : "No");
    return bf_close(&b);
}

void job_path(const char *name, char *buf, ULONG size)
{
    char f[48];
    snprintf(f, sizeof(f), "%s.job", name);
    ab_join(buf, size, plat_jobdir(), f);
}

void job_dir(const Job *j, char *buf, ULONG size) { ab_join(buf, size, j->dest, j->dir[0] ? j->dir : j->name); }

BOOL job_load_named(Job *j, const char *name)
{
    char p[AB_PATHLEN];
    job_path(name, p, sizeof(p));
    return job_load(j, p);
}

BOOL job_save_named(const Job *j)
{
    char p[AB_PATHLEN];
    plat_mkdir(plat_jobdir());
    job_path(j->name, p, sizeof(p));
    return job_save(j, p);
}

BOOL job_delete_named(const char *name)
{
    char p[AB_PATHLEN];
    job_path(name, p, sizeof(p));
    return plat_delete(p);
}

typedef struct { char (*names)[32]; LONG n, max; } JL;

static BOOL jl_fn(void *ud, const PInfo *pi)
{
    JL *l = (JL *)ud;
    ULONG len = strlen(pi->name);
    if (pi->type == REC_FILE && len > 4 && len - 4 < 32 && !ab_stricmp(pi->name + len - 4, ".job") && l->n < l->max) {
        memcpy(l->names[l->n], pi->name, len - 4);
        l->names[l->n][len - 4] = 0;
        l->n++;
    }
    return TRUE;
}

LONG job_list(char names[][32], LONG max)
{
    JL l;
    LONG i, k;
    l.names = names; l.n = 0; l.max = max;
    plat_scandir(plat_jobdir(), jl_fn, &l);
    for (i = 1; i < l.n; i++)                        /* insertion sort */
        for (k = i; k > 0 && ab_stricmp(names[k - 1], names[k]) > 0; k--) {
            char t[32];
            memcpy(t, names[k], 32); memcpy(names[k], names[k - 1], 32); memcpy(names[k - 1], t, 32);
        }
    return l.n;
}

/* ---- importing --------------------------------------------------------- */

static BOOL same_dir(const char *a, const char *b)
{
    char *x;
    BOOL same = !ab_stricmp(a, b);
    if (same) return TRUE;
    x = (char *)mem_alloc(AB_PATHLEN * 2);
    if (!x) return FALSE;
    same = plat_exists(a) && plat_fullpath(a, x, AB_PATHLEN) &&
           plat_fullpath(b, x + AB_PATHLEN, AB_PATHLEN) && !ab_stricmp(x, x + AB_PATHLEN);
    mem_free(x);
    return same;
}

LONG job_import(const char *jobdir, char *name)
{
    Job *j = (Job *)mem_alloc(sizeof(Job));
    char *path = (char *)mem_alloc(AB_PATHLEN);
    char (*names)[32] = mem_alloc(32 * 64);
    const char *base = ab_basename(jobdir);
    char want[32];
    BakList l;
    LONG rc = IMP_SAVE, n, i;
    ULONG plen;

    memset(&l, 0, sizeof(l));
    if (!j || !path || !names) goto out;
    job_init(j);
    if (!repo_list(jobdir, &l, FALSE) || !l.n) { rc = IMP_NONE; goto out; }
    plen = (ULONG)(base - jobdir);
    if (!base[0] || !plen) { rc = IMP_ROOT; goto out; }

    n = job_list(names, 64);
    for (i = 0; i < n; i++) {                          /* already a job here? */
        BOOL same = FALSE;
        if (job_load_named(j, names[i])) { job_dir(j, path, AB_PATHLEN); same = same_dir(path, jobdir); }
        job_free(j);
        if (same) { ab_strlcpy(name, names[i], 32); rc = IMP_EXISTS; goto out; }
    }

    ab_join(path, AB_PATHLEN, jobdir, "Job");
    if (!job_load(j, path)) {                          /* lost: from the newest catalog */
        CatHdr *h = (CatHdr *)mem_alloc(sizeof(CatHdr));
        ULONG cnt;
        job_free(j);
        job_init(j);
        repo_catpath(jobdir, &l.b[l.n - 1], path, AB_PATHLEN);
        if (h && cat_peek(path, h, &cnt)) {
            ab_strlcpy(j->name, h->job, sizeof(j->name));
            ab_strlcpy(j->xpk, h->xpk, sizeof(j->xpk));
            for (i = 0; i < h->nsrc && i < AB_MAXSRC; i++) ab_strlcpy(j->src[j->nsrc++], h->src[i].spec, sizeof(j->src[0]));
        }
        if (h) mem_free(h);
    }
    j->sched = FALSE;                                  /* two machines must not fill one set */
    ab_strlcpy(j->dir, base, sizeof(j->dir));
    if (plen > 1 && jobdir[plen - 1] == '/') plen--;
    if (plen >= sizeof(j->dest)) goto out;
    memcpy(j->dest, jobdir, plen);
    j->dest[plen] = 0;

    if (!job_valid_name(j->name)) ab_strlcpy(j->name, base, sizeof(j->name));
    if (!job_valid_name(j->name)) ab_strlcpy(j->name, "Imported", sizeof(j->name));
    ab_strlcpy(want, j->name, sizeof(want));
    for (i = 2; i < 100; i++) {
        job_path(j->name, path, AB_PATHLEN);
        if (!plat_exists(path)) break;
        want[27] = 0;                                  /* room for the number */
        snprintf(j->name, sizeof(j->name), "%s %ld", want, i);
    }
    if (i == 100 || !job_save_named(j)) goto out;
    ab_strlcpy(name, j->name, 32);
    rc = IMP_OK;
out:
    repo_free(&l);
    if (j) { job_free(j); mem_free(j); }
    if (path) mem_free(path);
    if (names) mem_free(names);
    return rc;
}

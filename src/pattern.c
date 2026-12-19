/*
 * pattern.c - AmigaDOS wildcards, case-insensitive (Latin-1).
 *
 *   ?        any one character
 *   #x       zero or more of x (x = one character, ?, [class] or (group))
 *   *        the same as #?
 *   (a|b|c)  one of the alternatives
 *   [a-z]    a character class, [~a-z] = not in it
 *   ~x       anything the rest of the pattern does not match
 *   %        the empty string
 *   'x       x itself (escape)
 *
 * Own code rather than dos.library's MatchPatternNoCase() so that the host
 * build behaves the same and the tests cover it.
 */
#include "ab.h"

static const char *item_end(const char *p, const char *pe);

static const char *group_end(const char *p, const char *pe)  /* p at '(' -> after ')' */
{
    int depth = 0;
    for (; p < pe; p++) {
        if (*p == '\'' && p + 1 < pe) { p++; continue; }
        if (*p == '(') depth++;
        else if (*p == ')' && --depth == 0) return p + 1;
    }
    return pe;
}

static const char *class_end(const char *p, const char *pe)  /* p at '[' -> after ']' */
{
    for (p++; p < pe; p++) {
        if (*p == '\'' && p + 1 < pe) { p++; continue; }
        if (*p == ']') return p + 1;
    }
    return pe;
}

static const char *item_end(const char *p, const char *pe)
{
    if (p >= pe) return pe;
    switch (*p) {
    case '\'': return p + 2 <= pe ? p + 2 : pe;
    case '(':  return group_end(p, pe);
    case '[':  return class_end(p, pe);
    case '#':  return item_end(p + 1, pe);
    default:   return p + 1;
    }
}

static BOOL class_match(const char *p, const char *pe, UBYTE c)   /* p at '[' */
{
    BOOL neg = FALSE, hit = FALSE;
    const char *e = class_end(p, pe) - 1;    /* at ']' */
    p++;
    if (p < e && *p == '~') { neg = TRUE; p++; }
    c = ab_upper(c);
    while (p < e) {
        UBYTE lo, hi;
        if (*p == '\'' && p + 1 < e) p++;
        lo = hi = ab_upper((UBYTE)*p++);
        if (p + 1 < e && *p == '-') {
            p++;
            if (*p == '\'' && p + 1 < e) p++;
            hi = ab_upper((UBYTE)*p++);
        }
        if (c >= lo && c <= hi) hit = TRUE;
    }
    return hit != neg;
}

static BOOL m(const char *p, const char *pe, const char *s, const char *se)
{
    while (p < pe) {
        switch (*p) {
        case '%':
            p++;
            continue;
        case '?':
            if (s >= se) return FALSE;
            p++; s++;
            continue;
        case '~':
            return !m(p + 1, pe, s, se);
        case '*':
        case '#': {
            const char *it, *ie, *rest, *t;
            if (*p == '*') { it = "?"; ie = it + 1; rest = p + 1; }
            else { it = p + 1; ie = item_end(it, pe); rest = ie; }
            if (ie - it == 1 && *it == '?') {          /* #? : any tail */
                for (t = s; t <= se; t++) if (m(rest, pe, t, se)) return TRUE;
                return FALSE;
            }
            if (m(rest, pe, s, se)) return TRUE;       /* zero times */
            for (t = s + 1; t <= se; t++)
                if (m(it, ie, s, t) && m(p, pe, t, se)) return TRUE;
            return FALSE;
        }
        case '(': {
            const char *ge = group_end(p, pe), *a = p + 1, *t;
            const char *inner_end = (ge > p + 1 && ge[-1] == ')') ? ge - 1 : ge;
            for (t = s; t <= se; t++) {
                const char *alt = a, *q;
                int depth = 0;
                if (!m(ge, pe, t, se)) continue;
                for (q = a; q <= inner_end; q++) {
                    if (q < inner_end && *q == '\'' && q + 1 < inner_end) { q++; continue; }
                    if (q < inner_end && *q == '(') depth++;
                    else if (q < inner_end && *q == ')') depth--;
                    else if (q == inner_end || (*q == '|' && depth == 0)) {
                        if (m(alt, q, s, t)) return TRUE;
                        alt = q + 1;
                    }
                }
            }
            return FALSE;
        }
        case '[':
            if (s >= se || !class_match(p, pe, (UBYTE)*s)) return FALSE;
            p = class_end(p, pe); s++;
            continue;
        case '\'':
            if (p + 1 < pe) p++;
            /* fall through */
        default:
            if (s >= se || ab_upper((UBYTE)*p) != ab_upper((UBYTE)*s)) return FALSE;
            p++; s++;
            continue;
        }
    }
    return s == se;
}

BOOL pat_match(const char *pattern, const char *name)
{
    return m(pattern, pattern + strlen(pattern), name, name + strlen(name));
}

/* A job's skip list: entries separated by commas.  ".lha" is a name ending,
 * anything else an AmigaDOS pattern on the whole name (#?.bak, Thumbs.db). */
BOOL skip_match(const char *list, const char *name)
{
    ULONG nl = strlen(name);
    while (*list) {
        const char *s = list, *e;
        ULONG l;
        while (*list && *list != ',') list++;
        e = list;
        if (*list == ',') list++;
        while (s < e && (*s == ' ' || *s == '\t')) s++;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        l = (ULONG)(e - s);
        if (!l) continue;
        if (*s == '.') {
            char ending[256];
            ab_strlcpy(ending, s, l + 1 < sizeof(ending) ? l + 1 : sizeof(ending));
            if (!pat_is_wild(ending)) {
                if (nl >= l && !ab_stricmp(name + nl - l, ending)) return TRUE;
                continue;
            }
        }
        if (m(s, e, name, name + nl)) return TRUE;
    }
    return FALSE;
}

BOOL pat_is_wild(const char *s)
{
    for (; *s; s++)
        if (*s == '?' || *s == '#' || *s == '*' || *s == '(' || *s == '[' || *s == '~' || *s == '%' || *s == '|')
            return TRUE;
    return FALSE;
}

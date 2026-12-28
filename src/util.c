/*
 * util.c - CRC-32, strings, paths, the record order and date arithmetic.
 */
#include "ab.h"

/* ---- CRC-32 (zlib polynomial) ----------------------------------------- */
static ULONG crc_table[256];
static BOOL  crc_ready;

static void crc_init(void)
{
    ULONG i, j, c;
    for (i = 0; i < 256; i++) {
        c = i;
        for (j = 0; j < 8; j++) c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        crc_table[i] = c;
    }
    crc_ready = TRUE;
}

ULONG ab_crc32(ULONG crc, const void *buf, ULONG len)
{
    const UBYTE *p = (const UBYTE *)buf;
    if (!crc_ready) crc_init();
    crc = ~crc;
    while (len--) crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* ---- strings ------------------------------------------------------------ */
UBYTE ab_upper(UBYTE c)
{
    if (c >= 'a' && c <= 'z') return (UBYTE)(c - 32);
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return (UBYTE)(c - 32);
    return c;
}

int ab_stricmp(const char *a, const char *b)
{
    for (;;) {
        UBYTE x = ab_upper((UBYTE)*a++), y = ab_upper((UBYTE)*b++);
        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
    }
}

int ab_strnicmp(const char *a, const char *b, ULONG n)
{
    while (n--) {
        UBYTE x = ab_upper((UBYTE)*a++), y = ab_upper((UBYTE)*b++);
        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
    }
    return 0;
}

void ab_strlcpy(char *dst, const char *src, ULONG size)
{
    ULONG i = 0;
    if (!size) return;
    while (src && src[i] && i + 1 < size) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

void ab_strlcat(char *dst, const char *src, ULONG size)
{
    ULONG l = strlen(dst);
    if (l < size) ab_strlcpy(dst + l, src, size - l);
}

char *ab_strchr(const char *s, int c)
{
    for (; *s; s++) if (*s == (char)c) return (char *)s;
    return c ? NULL : (char *)s;
}

char *ab_strdup(const char *s)
{
    ULONG l = strlen(s) + 1;
    char *d = (char *)mem_alloc(l);
    if (d) memcpy(d, s, l);
    return d;
}

const char *ab_skipws(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

void ab_trim(char *s)
{
    const char *p = ab_skipws(s);
    ULONG l;
    if (p != s) memmove(s, p, strlen(p) + 1);
    l = strlen(s);
    while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\n' || s[l - 1] == '\r')) s[--l] = 0;
}

/* ---- paths ------------------------------------------------------------ */
void ab_join(char *buf, ULONG size, const char *base, const char *name)
{
    ULONG l;
    if (buf != base) ab_strlcpy(buf, base, size);
    l = strlen(buf);
    if (name && *name) {
        if (l && buf[l - 1] != ':' && buf[l - 1] != '/') ab_strlcat(buf, "/", size);
        ab_strlcat(buf, name, size);
    }
}

const char *ab_basename(const char *path)
{
    const char *b = path;
    for (; *path; path++) if (*path == '/' || *path == ':') b = path + 1;
    return b;
}

/* The order of FORMAT.md 4.3: upper case, '/' lowest, shorter first,
 * exact bytes break ties. */
int ab_pathcmp(const char *a, const char *b)
{
    const UBYTE *x = (const UBYTE *)a, *y = (const UBYTE *)b;
    for (;;) {
        UWORD cx, cy;
        if (!*x || !*y) {
            if (*x || *y) return *x ? 1 : -1;
            break;
        }
        cx = (*x == '/') ? 0 : (UWORD)(ab_upper(*x) + 1);
        cy = (*y == '/') ? 0 : (UWORD)(ab_upper(*y) + 1);
        if (cx != cy) return cx < cy ? -1 : 1;
        x++; y++;
    }
    for (x = (const UBYTE *)a, y = (const UBYTE *)b; *x && *x == *y; x++, y++) ;
    return (int)*x - (int)*y;
}

int ab_reccmp(UWORD srca, const char *a, UWORD srcb, const char *b)
{
    if (srca != srcb) return srca < srcb ? -1 : 1;
    return ab_pathcmp(a, b);
}

/* ---- dates ------------------------------------------------------------ */
static BOOL leap(LONG y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static const UBYTE mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

void ab_date_ymd(const ABDate *d, LONG *py, LONG *pm, LONG *pd)
{
    LONG days = (LONG)d->days, y = 1978, m = 0;
    for (;;) {
        LONG yl = leap(y) ? 366 : 365;
        if (days < yl) break;
        days -= yl; y++;
    }
    for (;;) {
        LONG ml = mdays[m] + (m == 1 && leap(y) ? 1 : 0);
        if (days < ml) break;
        days -= ml; m++;
    }
    *py = y; *pm = m + 1; *pd = days + 1;
}

LONG ab_days_from_ymd(LONG y, LONG m, LONG d)
{
    LONG days = 0, i;
    if (y < 1978 || m < 1 || m > 12 || d < 1) return -1;
    if (d > mdays[m - 1] + (m == 2 && leap(y) ? 1 : 0)) return -1;
    for (i = 1978; i < y; i++) days += leap(i) ? 366 : 365;
    for (i = 0; i < m - 1; i++) days += mdays[i] + (i == 1 && leap(y) ? 1 : 0);
    return days + d - 1;
}

LONG ab_weekday(const ABDate *d) { return (LONG)(d->days % 7); }  /* 1.1.1978 = Sunday */

LONG ab_datecmp(const ABDate *a, const ABDate *b)
{
    if (a->days != b->days) return a->days < b->days ? -1 : 1;
    if (a->mins != b->mins) return a->mins < b->mins ? -1 : 1;
    if (a->ticks / 50 != b->ticks / 50) return a->ticks < b->ticks ? -1 : 1;
    return 0;
}

static void two(char *p, LONG v) { p[0] = (char)('0' + v / 10 % 10); p[1] = (char)('0' + v % 10); }

void ab_stamp(const ABDate *d, char *s)
{
    LONG y, m, dd, secs = (LONG)(d->ticks / 50);
    ab_date_ymd(d, &y, &m, &dd);
    two(s, y / 100); two(s + 2, y % 100); two(s + 4, m); two(s + 6, dd);
    s[8] = '-';
    two(s + 9, (LONG)d->mins / 60); two(s + 11, (LONG)d->mins % 60); two(s + 13, secs);
    s[15] = 0;
}

static LONG num(const char *s, LONG n)
{
    LONG v = 0;
    while (n--) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s++ - '0');
    }
    return v;
}

BOOL ab_parse_stamp(const char *s, ABDate *d)
{
    LONG y = num(s, 4), m = num(s + 4, 2), dd = num(s + 6, 2);
    LONG hh = num(s + 9, 2), mm = num(s + 11, 2), ss = num(s + 13, 2), days;
    if (s[8] != '-' || y < 0 || m < 0 || dd < 0 || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59)
        return FALSE;
    days = ab_days_from_ymd(y, m, dd);
    if (days < 0) return FALSE;
    d->days = (ULONG)days; d->mins = (ULONG)(hh * 60 + mm); d->ticks = (ULONG)ss * 50;
    return TRUE;
}

void ab_datestr(const ABDate *d, char *buf, LONG size)
{
    LONG y, m, dd;
    ab_date_ymd(d, &y, &m, &dd);
    snprintf(buf, (size_t)size, "%04ld-%02ld-%02ld %02ld:%02ld:%02ld", y, m, dd,
             (LONG)d->mins / 60, (LONG)d->mins % 60, (LONG)(d->ticks / 50));
}

/* "2026-12-18", "2026-12-18 14:30", "2026-12-18 14:30:10" or a stamp */
BOOL ab_parse_date(const char *s, ABDate *d, BOOL end_of_day)
{
    LONG y, m, dd, hh = -1, mm = 0, ss = 0, days;
    s = ab_skipws(s);
    if (strlen(s) == 15 && s[8] == '-') return ab_parse_stamp(s, d);
    y = num(s, 4);
    if (y < 0 || s[4] != '-') return FALSE;
    m = num(s + 5, 2);
    if (m < 0 || s[7] != '-') return FALSE;
    dd = num(s + 8, 2);
    if (dd < 0) return FALSE;
    s = ab_skipws(s + 10);
    if (*s) {
        hh = num(s, 2);
        if (hh < 0 || s[2] != ':' || (mm = num(s + 3, 2)) < 0) return FALSE;
        if (s[5] == ':') { if ((ss = num(s + 6, 2)) < 0) return FALSE; }
        else if (s[5]) return FALSE;
        if (hh > 23 || mm > 59 || ss > 59) return FALSE;
    }
    days = ab_days_from_ymd(y, m, dd);
    if (days < 0) return FALSE;
    d->days = (ULONG)days;
    if (hh < 0) {
        d->mins = end_of_day ? 23 * 60 + 59 : 0;
        d->ticks = end_of_day ? 59 * 50 : 0;
    } else {
        d->mins = (ULONG)(hh * 60 + mm);
        d->ticks = (ULONG)ss * 50;
        if (end_of_day && s[5] != ':') d->ticks = 59 * 50;
    }
    return TRUE;
}

ULONG ab_ticks(void)
{
    ABDate d;
    plat_now(&d);
    return (d.days * 1440UL + d.mins) * 3000UL + d.ticks;
}

ULONG ab_secs(const ABDate *d) { return d->days * 86400UL + d->mins * 60UL + d->ticks / 50UL; }

void ab_from_secs(ULONG secs, ABDate *d)
{
    d->days = secs / 86400UL;
    secs %= 86400UL;
    d->mins = secs / 60UL;
    d->ticks = (secs % 60UL) * 50UL;
}

void ab_sizestr(ABQ bytes, char *buf, LONG size)
{
    static const char *const unit[] = { "bytes", "KB", "MB", "GB", "TB" };
    ULONG u = 0, whole, tenth = 0;
    ABQ v = bytes;
    if (v < 1024) { snprintf(buf, (size_t)size, "%lu bytes", (ULONG)v); return; }
    while (v >= 1024 * 1024 && u < 3) { v >>= 10; u++; }
    u++;
    whole = (ULONG)(v >> 10);
    tenth = (ULONG)(((v & 1023) * 10) >> 10);
    snprintf(buf, (size_t)size, "%lu.%lu %s", whole, tenth, unit[u]);
}

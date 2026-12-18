/*
 * bio.c - buffered big-endian reading and writing with a running CRC-32
 * over every byte that passes.  Errors are sticky: check b->err (or the
 * result of bf_close) once at the end.
 */
#include "ab.h"

BOOL bf_open(BFile *b, const char *path, int mode, ULONG bufsize)
{
    memset(b, 0, sizeof(*b));
    b->buf = (UBYTE *)mem_alloc(bufsize);
    if (!b->buf) return FALSE;
    b->size = bufsize;
    b->wr = mode != PF_READ;
    b->f = pf_open(path, mode);
    if (!b->f) { mem_free(b->buf); b->buf = NULL; return FALSE; }
    if (mode == PF_APPEND) {
        LONG s = pf_size(b->f);
        b->offset = s > 0 ? (ULONG)s : 0;
    }
    return TRUE;
}

BOOL bf_flush(BFile *b)
{
    if (b->f && b->wr && b->pos) {
        if (pf_write(b->f, b->buf, (LONG)b->pos) != (LONG)b->pos) b->err = TRUE;
        b->offset += b->pos;
        b->pos = 0;
    }
    return !b->err;
}

BOOL bf_close(BFile *b)
{
    BOOL ok;
    if (!b->buf) return FALSE;
    bf_flush(b);
    ok = !b->err;
    if (b->f) pf_close(b->f);
    mem_free(b->buf);
    b->f = NULL; b->buf = NULL;
    return ok;
}

ULONG bf_tell(const BFile *b) { return b->offset + b->pos; }

void bf_put(BFile *b, const void *p, ULONG n)
{
    const UBYTE *s = (const UBYTE *)p;
    if (b->err) return;
    if (!b->nocrc) b->crc = ab_crc32(b->crc, p, n);
    while (n) {
        ULONG k = b->size - b->pos;
        if (k > n) k = n;
        if (k == b->size && b->pos == 0) {       /* big block: straight through */
            if (pf_write(b->f, s, (LONG)k) != (LONG)k) { b->err = TRUE; return; }
            b->offset += k;
        } else {
            memcpy(b->buf + b->pos, s, k);
            b->pos += k;
            if (b->pos == b->size && !bf_flush(b)) return;
        }
        s += k; n -= k;
    }
}

void bf_u8(BFile *b, ULONG v)  { UBYTE x = (UBYTE)v; bf_put(b, &x, 1); }
void bf_u16(BFile *b, ULONG v) { UBYTE x[2]; x[0] = (UBYTE)(v >> 8); x[1] = (UBYTE)v; bf_put(b, x, 2); }
void bf_u32(BFile *b, ULONG v)
{
    UBYTE x[4];
    x[0] = (UBYTE)(v >> 24); x[1] = (UBYTE)(v >> 16); x[2] = (UBYTE)(v >> 8); x[3] = (UBYTE)v;
    bf_put(b, x, 4);
}
void bf_str(BFile *b, const char *s)
{
    ULONG l = s ? strlen(s) : 0;
    if (l > 0xFFFF) l = 0xFFFF;
    bf_u16(b, l);
    if (l) bf_put(b, s, l);
}
void bf_date(BFile *b, const ABDate *d) { bf_u32(b, d->days); bf_u32(b, d->mins); bf_u32(b, d->ticks); }

/* ---- reading: b->len = bytes valid in buf ------------------------------ */
static BOOL fill(BFile *b)
{
    LONG n;
    b->offset += b->len;
    b->pos = b->len = 0;
    n = pf_read(b->f, b->buf, (LONG)b->size);
    if (n < 0) { b->err = TRUE; return FALSE; }
    if (n == 0) { b->eof = TRUE; return FALSE; }
    b->len = (ULONG)n;
    return TRUE;
}

BOOL bf_get(BFile *b, void *p, ULONG n)
{
    UBYTE *d = (UBYTE *)p;
    ULONG want = n;
    if (b->err) { memset(p, 0, n); return FALSE; }
    while (n) {
        ULONG k;
        if (b->pos >= b->len && !fill(b)) {
            memset(d, 0, n);
            b->err = TRUE;
            return FALSE;
        }
        k = b->len - b->pos;
        if (k > n) k = n;
        memcpy(d, b->buf + b->pos, k);
        b->pos += k; d += k; n -= k;
    }
    if (!b->nocrc) b->crc = ab_crc32(b->crc, p, want);
    return TRUE;
}

ULONG bf_g8(BFile *b)  { UBYTE x[1]; bf_get(b, x, 1); return x[0]; }
ULONG bf_g16(BFile *b) { UBYTE x[2]; bf_get(b, x, 2); return ((ULONG)x[0] << 8) | x[1]; }
ULONG bf_g32(BFile *b)
{
    UBYTE x[4];
    bf_get(b, x, 4);
    return ((ULONG)x[0] << 24) | ((ULONG)x[1] << 16) | ((ULONG)x[2] << 8) | x[3];
}

BOOL bf_gstr(BFile *b, char *s, ULONG size)
{
    ULONG l = bf_g16(b), k = l < size ? l : size - 1;
    bf_get(b, s, k);
    s[k] = 0;
    while (k < l) {                         /* skip what does not fit */
        UBYTE junk[64];
        ULONG j = l - k > sizeof(junk) ? sizeof(junk) : l - k;
        bf_get(b, junk, j);
        k += j;
    }
    return !b->err && l < size;
}

void bf_gdate(BFile *b, ABDate *d) { d->days = bf_g32(b); d->mins = bf_g32(b); d->ticks = bf_g32(b); }

BOOL bf_seek(BFile *b, ULONG pos)
{
    if (pos >= b->offset && pos < b->offset + b->len) {   /* inside the buffer */
        b->pos = pos - b->offset;
        b->eof = FALSE;
        return TRUE;
    }
    if (!pf_seek(b->f, (LONG)pos)) { b->err = TRUE; return FALSE; }
    b->offset = pos;
    b->pos = b->len = 0;
    b->eof = FALSE;
    b->err = FALSE;
    return TRUE;
}

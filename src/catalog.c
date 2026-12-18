/*
 * catalog.c - catalog files (docs/FORMAT.md section 4).
 */
#include "ab.h"

#define CAT_BUF 16384

static void put_stamp(BFile *b, const char *s)
{
    char x[AB_STAMPLEN];
    memset(x, 0, sizeof(x));
    ab_strlcpy(x, s, sizeof(x));
    bf_put(b, x, AB_STAMPLEN);
}

static void get_stamp(BFile *b, char *s)
{
    bf_get(b, s, AB_STAMPLEN);
    s[AB_STAMPLEN - 1] = 0;
}

BOOL cat_create(Catalog *c, const char *path, const CatHdr *h)
{
    UWORD i;
    memset(c, 0, sizeof(*c));
    if (!bf_open(&c->bf, path, PF_WRITE, CAT_BUF)) return FALSE;
    c->writing = TRUE;
    bf_put(&c->bf, "ABKC", 4);
    bf_u16(&c->bf, 1);
    bf_u16(&c->bf, 0);
    put_stamp(&c->bf, h->stamp);
    put_stamp(&c->bf, h->setstamp);
    bf_u8(&c->bf, h->type);
    bf_u8(&c->bf, 0);
    bf_date(&c->bf, &h->start);
    bf_str(&c->bf, h->job);
    bf_str(&c->bf, h->xpk);
    bf_u16(&c->bf, h->nbak);
    for (i = 0; i < h->nbak; i++) {
        put_stamp(&c->bf, h->bak[i].stamp);
        bf_u8(&c->bf, h->bak[i].type);
        bf_u8(&c->bf, 0);
    }
    bf_u16(&c->bf, h->nsrc);
    for (i = 0; i < h->nsrc; i++) {
        bf_str(&c->bf, h->src[i].spec);
        bf_str(&c->bf, h->src[i].volname);
        bf_u32(&c->bf, h->src[i].dostype);
        bf_u32(&c->bf, h->src[i].blocksize);
    }
    return !c->bf.err;
}

BOOL cat_put(Catalog *c, const CatRec *r)
{
    BFile *b = &c->bf;
    bf_u8(b, r->type);
    bf_u8(b, r->flags);
    bf_u16(b, r->src);
    bf_str(b, r->path);
    bf_u32(b, r->size);
    bf_u32(b, r->prot);
    bf_date(b, &r->date);
    bf_u32(b, r->crc);
    bf_u16(b, r->uid);
    bf_u16(b, r->gid);
    bf_str(b, r->comment);
    bf_str(b, r->link);
    bf_u16(b, r->bref);
    bf_u16(b, r->vol);
    bf_u32(b, r->off);
    c->count++;
    return !b->err;
}

BOOL cat_finish(Catalog *c)
{
    ULONG crc;
    bf_put(&c->bf, "ABKZ", 4);
    bf_u32(&c->bf, c->count);
    crc = c->bf.crc;
    bf_u32(&c->bf, crc);
    return bf_close(&c->bf);
}

void cat_abort(Catalog *c) { if (c->bf.buf) bf_close(&c->bf); }

static BOOL read_header(BFile *b, CatHdr *h)
{
    char magic[4];
    UWORD i, n;
    memset(h, 0, sizeof(*h));
    bf_get(b, magic, 4);
    if (memcmp(magic, "ABKC", 4) || bf_g16(b) != 1) return FALSE;
    bf_g16(b);
    get_stamp(b, h->stamp);
    get_stamp(b, h->setstamp);
    h->type = (UBYTE)bf_g8(b);
    bf_g8(b);
    bf_gdate(b, &h->start);
    bf_gstr(b, h->job, sizeof(h->job));
    bf_gstr(b, h->xpk, sizeof(h->xpk));
    n = (UWORD)bf_g16(b);
    if (n > AB_MAXBAK) return FALSE;
    h->nbak = n;
    for (i = 0; i < n; i++) {
        get_stamp(b, h->bak[i].stamp);
        h->bak[i].type = (UBYTE)bf_g8(b);
        bf_g8(b);
    }
    n = (UWORD)bf_g16(b);
    if (n > AB_MAXSRC) return FALSE;
    h->nsrc = n;
    for (i = 0; i < n; i++) {
        bf_gstr(b, h->src[i].spec, sizeof(h->src[i].spec));
        bf_gstr(b, h->src[i].volname, sizeof(h->src[i].volname));
        h->src[i].dostype = bf_g32(b);
        h->src[i].blocksize = bf_g32(b);
    }
    return !b->err && (h->type == 'F' || h->type == 'I');
}

BOOL cat_open(Catalog *c, const char *path, CatHdr *h)
{
    memset(c, 0, sizeof(*c));
    if (!bf_open(&c->bf, path, PF_READ, CAT_BUF)) return FALSE;
    if (!read_header(&c->bf, h)) { bf_close(&c->bf); return FALSE; }
    return TRUE;
}

LONG cat_next(Catalog *c, CatRec *r)
{
    BFile *b = &c->bf;
    UBYTE t;
    if (c->done) return 0;
    t = (UBYTE)bf_g8(b);
    if (b->err) return -1;
    if (t == 'A') {                              /* "ABKZ" trailer */
        char m[3];
        ULONG crc_before, count, crc;
        bf_get(b, m, 3);
        if (memcmp(m, "BKZ", 3)) return -1;
        count = bf_g32(b);
        crc_before = b->crc;
        crc = bf_g32(b);
        if (b->err || count != c->count || crc != crc_before) return -1;
        c->done = TRUE;
        return 0;
    }
    if (t < REC_FILE || t > REC_HARDDIR) return -1;
    r->type = t;
    r->flags = (UBYTE)bf_g8(b);
    r->src = (UWORD)bf_g16(b);
    bf_gstr(b, r->path, sizeof(r->path));
    r->size = bf_g32(b);
    r->prot = bf_g32(b);
    bf_gdate(b, &r->date);
    r->crc = bf_g32(b);
    r->uid = (UWORD)bf_g16(b);
    r->gid = (UWORD)bf_g16(b);
    bf_gstr(b, r->comment, sizeof(r->comment));
    bf_gstr(b, r->link, sizeof(r->link));
    r->bref = (UWORD)bf_g16(b);
    r->vol = (UWORD)bf_g16(b);
    r->off = bf_g32(b);
    if (b->err) return -1;
    c->count++;
    return 1;
}

void cat_close(Catalog *c) { if (c->bf.buf) bf_close(&c->bf); }

BOOL cat_peek(const char *path, CatHdr *h, ULONG *count)
{
    BFile b;
    BOOL ok;
    if (!bf_open(&b, path, PF_READ, 2048)) return FALSE;
    ok = read_header(&b, h);
    if (ok && count) {
        LONG size = pf_size(b.f);
        UBYTE t[12];
        *count = 0;
        if (size >= 12 && bf_seek(&b, (ULONG)size - 12) && bf_get(&b, t, 12) && !memcmp(t, "ABKZ", 4))
            *count = ((ULONG)t[4] << 24) | ((ULONG)t[5] << 16) | ((ULONG)t[6] << 8) | t[7];
        else
            ok = FALSE;                         /* no trailer: not finished */
    }
    bf_close(&b);
    return ok;
}

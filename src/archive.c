/*
 * archive.c - archive volumes (docs/FORMAT.md section 3): writing file
 * entries during a backup, reading them back for restore and verify.
 */
#include "ab.h"

#define VOL_BUF     32768
#define OUT_SIZE    (AB_CHUNK + AB_CHUNK / 2 + 1024)   /* XPK output room */

static void vol_path(char *buf, ULONG size, const char *jobdir, const char *base, UWORD vol)
{
    char name[40];
    snprintf(name, sizeof(name), "%s.%03ld", base, (LONG)vol);
    ab_join(buf, size, jobdir, name);
}

/* ======================================================================
 * writing
 * ==================================================================== */
BOOL vw_init(VolWriter *w, const char *jobdir, const char *stamp, UBYTE type,
             const char *setstamp, const char *xpk, ULONG splitmb)
{
    memset(w, 0, sizeof(*w));
    ab_strlcpy(w->jobdir, jobdir, sizeof(w->jobdir));
    snprintf(w->base, sizeof(w->base), "%s-%c", stamp, type);
    ab_strlcpy(w->setstamp, setstamp, sizeof(w->setstamp));
    w->type = type;
    ab_strlcpy(w->xpk, xpk ? xpk : "", sizeof(w->xpk));
    if (splitmb < 1) splitmb = 1;
    if (splitmb > 2047) splitmb = 2047;
    w->split = splitmb * 1048576UL;
    w->in = (UBYTE *)mem_alloc(AB_CHUNK);
    if (w->xpk[0]) {
        w->outsize = OUT_SIZE;
        w->out = (UBYTE *)mem_alloc(w->outsize);
    }
    return w->in && (!w->xpk[0] || w->out);
}

static BOOL close_vol(VolWriter *w)
{
    BOOL ok = TRUE;
    if (w->open) {
        w->stored += bf_tell(&w->bf);
        ok = bf_close(&w->bf);
        w->open = FALSE;
    }
    return ok;
}

static BOOL open_vol(VolWriter *w)
{
    char path[AB_PATHLEN];
    UBYTE hdr[AB_VOLHDR];
    if (w->vol >= 999) return FALSE;
    w->vol++;
    vol_path(path, sizeof(path), w->jobdir, w->base, w->vol);
    if (!bf_open(&w->bf, path, PF_WRITE, VOL_BUF)) return FALSE;
    w->bf.nocrc = TRUE;
    w->open = TRUE;
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "ABKV", 4);
    hdr[5] = 1;
    hdr[6] = (UBYTE)(w->vol >> 8); hdr[7] = (UBYTE)w->vol;
    memcpy(hdr + 8, w->base, 15);
    memcpy(hdr + 24, w->setstamp, 15);
    hdr[40] = w->type;
    bf_put(&w->bf, hdr, sizeof(hdr));
    return !w->bf.err;
}

LONG vw_add(VolWriter *w, UWORD src, const char *relpath, const char *fullpath,
            const PInfo *pi, CatRec *r, Report *rep)
{
    PFile *in;
    ULONG need, off, total = 0, crc = 0, status = 0, plen = strlen(relpath);
    BFile *b;

    in = pf_open(fullpath, PF_READ);
    if (!in) return VW_NOSOURCE;

    need = 34 + plen + (pi->size / AB_CHUNK + 1) * 8 + pi->size + 8 + 12;
    if (w->open && bf_tell(&w->bf) > AB_VOLHDR && bf_tell(&w->bf) + need > w->split)
        if (!close_vol(w)) { pf_close(in); return VW_FAIL; }
    if (!w->open && !open_vol(w)) { pf_close(in); return VW_FAIL; }
    b = &w->bf;
    off = bf_tell(b);

    bf_put(b, "ABKE", 4);
    bf_u8(b, REC_FILE);
    bf_u8(b, 0);
    bf_u16(b, src);
    bf_u32(b, pi->size);
    bf_u32(b, pi->prot);
    bf_date(b, &pi->date);
    {
        UBYTE m[4] = { 0, 0, 0, 0 };
        if (w->xpk[0] && !w->xpk_failed) memcpy(m, w->xpk, strlen(w->xpk) < 4 ? strlen(w->xpk) : 4);
        bf_put(b, m, 4);
    }
    bf_str(b, relpath);

    for (;;) {
        LONG n = pf_read(in, w->in, (LONG)AB_CHUNK);
        ULONG outlen = 0;
        BOOL packed = FALSE;
        if (n < 0) {
            status = 1;
            rep_msg(rep, RL_WARN, "Read error in %s, only the first %lu bytes are backed up", fullpath, total);
            break;
        }
        if (n == 0) break;
        if (bf_tell(b) + (ULONG)n + 40 > AB_VOLMAX) {
            status = 1;
            rep_msg(rep, RL_WARN, "%s grew beyond 2 GB while it was read; the rest is not backed up", fullpath);
            break;
        }
        crc = ab_crc32(crc, w->in, (ULONG)n);
        total += (ULONG)n;
        w->raw += (ULONG)n;
        rep_data(rep, (ULONG)n);
        if (w->xpk[0] && !w->xpk_failed) {
            LONG rc = xpk_pack(w->xpk, w->in, (ULONG)n, w->out, w->outsize, &outlen);
            if (rc == 0 && outlen < (ULONG)n) packed = TRUE;
            else if (rc != 0 && rc != -17 /* XPKERR_EXPANSION */ && rc != -10 /* SMALLBUF */) {
                char t[100];
                xpk_errtext(rc, t, sizeof(t));
                rep_msg(rep, RL_WARN, "XPK %s cannot pack (%s); the rest of this backup is stored uncompressed", w->xpk, t);
                w->xpk_failed = TRUE;
            }
        }
        if (packed) {
            bf_u32(b, outlen | 0x80000000UL);
            bf_u32(b, (ULONG)n);
            bf_put(b, w->out, outlen);
        } else {
            bf_u32(b, (ULONG)n);
            bf_u32(b, (ULONG)n);
            bf_put(b, w->in, (ULONG)n);
        }
        if (b->err) break;
        if (rep_aborted(rep)) { pf_close(in); return VW_FAIL; }
    }
    pf_close(in);
    bf_u32(b, 0);
    bf_u32(b, 0);
    bf_u32(b, total);
    bf_u32(b, crc);
    bf_u32(b, status);
    if (b->err) return VW_FAIL;

    r->size = total;
    r->crc = crc;
    r->flags = status ? RECF_INCOMPLETE : 0;
    r->vol = w->vol;
    r->off = off;
    return status ? VW_PARTIAL : VW_OK;
}

BOOL vw_finish(VolWriter *w) { return close_vol(w); }

void vw_free(VolWriter *w)
{
    if (w->open) { bf_close(&w->bf); w->open = FALSE; }
    if (w->in) mem_free(w->in);
    if (w->out) mem_free(w->out);
    w->in = w->out = NULL;
}

/* ======================================================================
 * reading
 * ==================================================================== */
BOOL vr_init(VolReader *v, const char *jobdir)
{
    memset(v, 0, sizeof(*v));
    ab_strlcpy(v->jobdir, jobdir, sizeof(v->jobdir));
    v->in = (UBYTE *)mem_alloc(OUT_SIZE);
    v->out = (UBYTE *)mem_alloc(OUT_SIZE);
    return v->in && v->out;
}

void vr_free(VolReader *v)
{
    if (v->open) bf_close(&v->bf);
    v->open = FALSE;
    if (v->in) mem_free(v->in);
    if (v->out) mem_free(v->out);
    v->in = v->out = NULL;
}

const char *vr_errtext(LONG code)
{
    switch (code) {
    case VR_NOVOL:    return "archive volume missing";
    case VR_BADENTRY: return "entry not found in the archive volume";
    case VR_DATA:     return "archive data damaged";
    case VR_CRC:      return "checksum wrong";
    case VR_WRITE:    return "cannot write the restored file";
    case VR_NOXPK:    return "data is XPK packed, but xpkmaster.library (or the packer) is missing";
    case VR_STOPPED:  return "stopped";
    default:          return "OK";
    }
}

BOOL vr_havevol(const VolReader *v, const CatHdr *h, UWORD bref, UWORD vol)
{
    char base[AB_STAMPLEN + 2], path[AB_PATHLEN];
    if (bref >= h->nbak) return FALSE;
    snprintf(base, sizeof(base), "%s-%c", h->bak[bref].stamp, h->bak[bref].type);
    vol_path(path, sizeof(path), v->jobdir, base, vol);
    return plat_exists(path);
}

LONG vr_extract(VolReader *v, const CatHdr *h, const CatRec *r, PFile *dest, Report *rep)
{
    char base[AB_STAMPLEN + 2], path[AB_PATHLEN], magic[4];
    BFile *b = &v->bf;
    ULONG crc = 0, total = 0, tsize, tcrc, tstat;

    if (r->bref >= h->nbak) return VR_BADENTRY;
    snprintf(base, sizeof(base), "%s-%c", h->bak[r->bref].stamp, h->bak[r->bref].type);
    if (!v->open || strcmp(base, v->cur) || v->curvol != r->vol) {
        if (v->open) bf_close(b);
        v->open = FALSE;
        vol_path(path, sizeof(path), v->jobdir, base, r->vol);
        if (!bf_open(b, path, PF_READ, VOL_BUF)) return VR_NOVOL;
        b->nocrc = TRUE;
        v->open = TRUE;
        ab_strlcpy(v->cur, base, sizeof(v->cur));
        v->curvol = r->vol;
    }
    if (!bf_seek(b, r->off)) return VR_BADENTRY;
    bf_get(b, magic, 4);
    if (memcmp(magic, "ABKE", 4) || bf_g8(b) != REC_FILE) return VR_BADENTRY;
    bf_g8(b);
    if (bf_g16(b) != r->src) return VR_BADENTRY;
    bf_g32(b); bf_g32(b);                       /* size, protection */
    bf_g32(b); bf_g32(b); bf_g32(b);            /* date */
    bf_get(b, magic, 4);                        /* XPK method */
    bf_gstr(b, path, sizeof(path));
    if (b->err || strcmp(path, r->path)) return VR_BADENTRY;

    for (;;) {
        ULONG n, raw, len;
        const UBYTE *data = v->in;
        if (rep_aborted(rep)) return VR_STOPPED;           /* once per chunk */
        n = bf_g32(b); raw = bf_g32(b); len = n & 0x7FFFFFFFUL;
        if (b->err) return VR_DATA;
        if (n == 0 && raw == 0) break;
        if (len > OUT_SIZE || raw > AB_CHUNK || raw == 0) return VR_DATA;
        if (!bf_get(b, v->in, len)) return VR_DATA;
        if (n & 0x80000000UL) {
            ULONG olen = 0;
            LONG rc;
            if (!xpk_available()) return VR_NOXPK;
            rc = xpk_unpack(v->in, len, v->out, OUT_SIZE, &olen);
            if (rc == -15 /* XPKERR_MISSINGLIB */ || rc == -18 /* NOMETHOD */) return VR_NOXPK;
            if (rc != 0 || olen != raw) return VR_DATA;
            data = v->out;
        } else if (len != raw) {
            return VR_DATA;
        }
        crc = ab_crc32(crc, data, raw);
        total += raw;
        if (dest && pf_write(dest, data, (LONG)raw) != (LONG)raw) return VR_WRITE;
        rep_data(rep, raw);
    }
    tsize = bf_g32(b);
    tcrc = bf_g32(b);
    tstat = bf_g32(b);
    (void)tstat;
    if (b->err) return VR_DATA;
    if (tsize != total || tcrc != crc || r->crc != crc || r->size != total) return VR_CRC;
    return VR_OK;
}

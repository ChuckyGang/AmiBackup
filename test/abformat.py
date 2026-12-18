#!/usr/bin/env python3
"""Independent reader of the AmiBackup storage format, written from
docs/FORMAT.md only (not from the C code).  The tests use it to check that
what AmiBackup writes is what the document says.

  python3 test/abformat.py <job directory>          check every backup
  python3 test/abformat.py <catalog file> --list     list one catalog
"""
import os, sys, struct, zlib

class FormatError(Exception):
    pass

class R:
    def __init__(self, data):
        self.d, self.p = data, 0
    def get(self, n):
        if self.p + n > len(self.d):
            raise FormatError('truncated at %d' % self.p)
        b = self.d[self.p:self.p + n]
        self.p += n
        return b
    def u8(self):  return self.get(1)[0]
    def u16(self): return struct.unpack('>H', self.get(2))[0]
    def u32(self): return struct.unpack('>I', self.get(4))[0]
    def s(self):   return self.get(self.u16()).decode('latin-1')
    def date(self): return struct.unpack('>III', self.get(12))
    def stamp(self): return self.get(16).rstrip(b'\0').decode('ascii')

def upkey(path):
    """FORMAT.md 4.3: upper case Latin-1, '/' lowest, shorter first, bytes break ties."""
    out = []
    for ch in path.encode('latin-1'):
        if ch == 0x2F:
            out.append(0)
        else:
            if 0x61 <= ch <= 0x7A or (0xE0 <= ch <= 0xFE and ch != 0xF7):
                ch -= 32
            out.append(ch + 1)
    return (out, list(path.encode('latin-1')))

def read_catalog(path):
    data = open(path, 'rb').read()
    r = R(data)
    if r.get(4) != b'ABKC': raise FormatError('magic')
    if r.u16() != 1: raise FormatError('version')
    r.u16()
    h = {'stamp': r.stamp(), 'setstamp': r.stamp(), 'type': chr(r.u8())}
    r.u8()
    h['start'] = r.date()
    h['job'] = r.s()
    h['xpk'] = r.s()
    h['bak'] = []
    for _ in range(r.u16()):
        st = r.stamp(); t = chr(r.u8()); r.u8()
        h['bak'].append((st, t))
    h['src'] = []
    for _ in range(r.u16()):
        h['src'].append({'spec': r.s(), 'vol': r.s(), 'dostype': r.u32(), 'blocksize': r.u32()})
    recs = []
    while True:
        if data[r.p:r.p + 4] == b'ABKZ':
            r.get(4)
            count = r.u32()
            crc_end = r.p
            crc = r.u32()
            if count != len(recs): raise FormatError('record count %d != %d' % (count, len(recs)))
            if zlib.crc32(data[:crc_end]) & 0xFFFFFFFF != crc: raise FormatError('catalog CRC')
            if r.p != len(data): raise FormatError('data after trailer')
            break
        rec = {'type': r.u8(), 'flags': r.u8(), 'src': r.u16(), 'path': r.s(), 'size': r.u32(),
               'prot': r.u32(), 'date': r.date(), 'crc': r.u32(), 'uid': r.u16(), 'gid': r.u16(),
               'comment': r.s(), 'link': r.s(), 'bref': r.u16(), 'vol': r.u16(), 'off': r.u32()}
        if rec['type'] not in (1, 2, 3, 4, 5): raise FormatError('record type %d' % rec['type'])
        recs.append(rec)
    # order
    for a, b in zip(recs, recs[1:]):
        if (a['src'], upkey(a['path'])) >= (b['src'], upkey(b['path'])):
            raise FormatError('order: %r before %r' % (a['path'], b['path']))
    # a directory's record comes before its contents
    seen = set()
    for x in recs:
        parent = x['path'].rsplit('/', 1)[0] if '/' in x['path'] else None
        if parent is not None and (x['src'], parent.upper()) not in seen:
            raise FormatError('no directory record before %r' % x['path'])
        if x['type'] == 2: seen.add((x['src'], x['path'].upper()))
    return h, recs

def unrle(b):
    """The host build's test 'XPK' method TEST (plat_host.c)."""
    if b[:4] != b'RLE1': raise FormatError('packed data is not TEST/RLE1 (real XPK cannot be checked here)')
    out = bytearray()
    for i in range(4, len(b) - 1, 2):
        out += bytes([b[i + 1]]) * b[i]
    return bytes(out)

def read_entry(jobdir, h, rec, cache):
    st, t = h['bak'][rec['bref']]
    vpath = os.path.join(jobdir, '%s-%s.%03d' % (st, t, rec['vol']))
    if vpath not in cache:
        cache[vpath] = open(vpath, 'rb').read()
        v = cache[vpath]
        if v[:4] != b'ABKV' or struct.unpack('>H', v[4:6])[0] != 1: raise FormatError('volume header ' + vpath)
        if struct.unpack('>H', v[6:8])[0] != rec['vol']: raise FormatError('volume number ' + vpath)
        if v[8:23].decode() != st or chr(v[40]) != t: raise FormatError('volume stamp ' + vpath)
        if len(v) > 0x7FFFFFFF: raise FormatError('volume too big')
    r = R(cache[vpath])
    r.p = rec['off']
    if r.get(4) != b'ABKE' or r.u8() != 1: raise FormatError('entry magic at %d in %s' % (rec['off'], vpath))
    r.u8()
    if r.u16() != rec['src']: raise FormatError('entry source')
    r.u32(); r.u32(); r.date(); r.get(4)
    if r.s() != rec['path']: raise FormatError('entry path')
    data = bytearray()
    while True:
        n, raw = r.u32(), r.u32()
        if n == 0 and raw == 0: break
        if raw == 0 or raw > 65536: raise FormatError('chunk length')
        piece = r.get(n & 0x7FFFFFFF)
        if n & 0x80000000:
            piece = unrle(piece)
        if len(piece) != raw: raise FormatError('chunk unpacked length')
        data += piece
    total, crc, status = r.u32(), r.u32(), r.u32()
    if total != len(data) or crc != zlib.crc32(data) & 0xFFFFFFFF: raise FormatError('entry trailer ' + rec['path'])
    if total != rec['size'] or crc != rec['crc']: raise FormatError('entry vs catalog ' + rec['path'])
    if status not in (0, 1) or bool(status) != bool(rec['flags'] & 1): raise FormatError('status')
    return bytes(data)

def check_jobdir(jobdir, want_data=True):
    """Check every catalog and every entry it points to.  Returns
    {stamp: (header, {(src, path): (record, data)})}."""
    out = {}
    cache = {}
    for name in sorted(os.listdir(jobdir)):
        if not name.endswith('.cat'): continue
        h, recs = read_catalog(os.path.join(jobdir, name))
        if name != '%s-%s.cat' % (h['stamp'], h['type']): raise FormatError('catalog name ' + name)
        if h['bak'][-1] != (h['stamp'], h['type']) or h['bak'][0][0] != h['setstamp'] or h['bak'][0][1] != 'F':
            raise FormatError('backup table of ' + name)
        files = {}
        for rec in recs:
            data = None
            if rec['bref'] != 0xFFFF:
                if rec['type'] != 1: raise FormatError('data on a non-file')
                if want_data: data = read_entry(jobdir, h, rec, cache)
            elif rec['type'] == 1 and rec['size']:
                raise FormatError('file without data ' + rec['path'])
            files[(rec['src'], rec['path'])] = (rec, data)
        out[h['stamp']] = (h, files)
    return out

if __name__ == '__main__':
    if len(sys.argv) > 2 and sys.argv[2] == '--list':
        h, recs = read_catalog(sys.argv[1])
        print(h)
        for x in recs: print(x)
    else:
        res = check_jobdir(sys.argv[1])
        for st, (h, files) in sorted(res.items()):
            print('%s-%s  %d records  OK' % (st, h['type'], len(files)))

#!/usr/bin/env python3
"""AmiBackup engine tests on Linux (host build, host/amibackup).

Builds source trees with Amiga protection bits and comments (extended
attributes), runs full and incremental backups, restores, pruning,
interruptions and damage, and checks the results - restored trees against
the originals, and every archive against test/abformat.py, an independent
reader of docs/FORMAT.md.

  python3 test/enginetest.py            all tests
  python3 test/enginetest.py -k split   only tests with "split" in the name
"""
import os, sys, shutil, subprocess, hashlib, random, tempfile, time, struct

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import abformat

BIN = os.path.join(HERE, '..', 'host', 'amibackup')
WORK = os.environ.get('AMIBACKUP_TEST_WORK') or tempfile.mkdtemp(prefix='abtest-')
os.makedirs(WORK, exist_ok=True)

# ---------------------------------------------------------------- helpers
class Env:
    def __init__(self, name):
        self.root = os.path.join(WORK, name)
        shutil.rmtree(self.root, ignore_errors=True)
        os.makedirs(self.root)
        self.src = os.path.join(self.root, 'src')
        self.dest = os.path.join(self.root, 'dest')
        self.jobs = os.path.join(self.root, 'jobs')
        os.makedirs(self.src); os.makedirs(self.jobs)
        self.now = '2026-12-01 03:00:00'

    def job(self, name='Test', sources=None, **kw):
        lines = ['Name=' + name, 'Destination=' + self.dest]
        for s in sources or [self.src]:
            lines.append('Source=' + s)
        for k, v in kw.items():
            if isinstance(v, list):
                lines += ['%s=%s' % (k, x) for x in v]
            else:
                lines.append('%s=%s' % (k, v))
        open(os.path.join(self.jobs, name + '.job'), 'w').write('\n'.join(lines) + '\n')
        self.jobdir = os.path.join(self.dest, name)
        self.name = name

    def run(self, *args, env=None, ok=(0, 5)):
        e = dict(os.environ, AMIBACKUP_JOBS=self.jobs, AMIBACKUP_NOW=self.now)
        if env: e.update(env)
        p = subprocess.run([BIN] + list(args), env=e, capture_output=True, timeout=600)
        out = p.stdout.decode('latin-1') + p.stderr.decode('latin-1')
        if ok is not None and p.returncode not in ok:
            raise AssertionError('amibackup %s -> rc %d\n%s' % (' '.join(args), p.returncode, out))
        return p.returncode, out

    def later(self, days=0, minutes=0):
        t = time.strptime(self.now, '%Y-%m-%d %H:%M:%S')
        t = time.mktime(t) + days * 86400 + minutes * 60
        self.now = time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(t))

def setmeta(p, prot=None, comment=None):
    if prot is not None: os.setxattr(p, 'user.amiga.prot', b'%08x' % prot)
    if comment is not None: os.setxattr(p, 'user.amiga.comment', comment.encode('latin-1'))

def mode_prot(m, isdir):
    """plat_host.c mode_prot(): rwed bits set = not allowed"""
    p = 0
    if not m & 0o400: p |= 8
    if not m & 0o200: p |= 4 | 1
    if not m & 0o100 and not isdir: p |= 2
    return p

def getmeta(p):
    try: prot = int(os.getxattr(p, 'user.amiga.prot'), 16)
    except OSError:
        st = os.stat(p)
        prot = mode_prot(st.st_mode, os.path.isdir(p))
    try: com = os.getxattr(p, 'user.amiga.comment').decode('latin-1')
    except OSError: com = ''
    return prot, com

def write(p, data, prot=None, comment=None, mtime=None):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    open(p, 'wb').write(data)
    setmeta(p, prot, comment)
    if mtime: os.utime(p, (mtime, mtime))

def snapshot(top):
    """{relpath(bytes): (kind, md5|target, prot, comment, mtime in 1/50 s)}"""
    out = {}
    top_b = os.fsencode(top)
    for dirpath, dirs, files in os.walk(top_b):
        for n in dirs + files:
            p = os.path.join(dirpath, n)
            rel = os.path.relpath(p, top_b)
            st = os.lstat(p)
            if os.path.islink(p):
                out[rel] = ('link', os.readlink(p))
                continue
            prot, com = getmeta(p)
            tick = st.st_mtime_ns // 20000000
            if os.path.isdir(p):
                out[rel] = ('dir', None, prot, com, tick)
            else:
                out[rel] = ('file', hashlib.md5(open(p, 'rb').read()).hexdigest(), prot, com, tick)
    return out

def diff(a, b, ignore_dir_dates=False):
    res = []
    for k in sorted(set(a) | set(b)):
        x, y = a.get(k), b.get(k)
        if x is None or y is None:
            res.append('%s: %s' % ('missing' if y is None else 'extra', k)); continue
        if ignore_dir_dates and x[0] == 'dir':
            x, y = x[:4], y[:4]
        if x != y:
            res.append('%s: %r != %r' % (k, x, y))
    return res

def rnd_bytes(rng, n, compressible=False):
    if compressible:                              # runs: the host's RLE test packer gains
        out = bytearray()
        while len(out) < n:
            out += bytes([rng.choice(b'abc\n')]) * rng.randrange(1, 60)
        return bytes(out[:n])
    return bytes(rng.getrandbits(8) for _ in range(n))

def fill_tree(top, rng, count=40):
    base = time.mktime(time.strptime('2026-11-01 12:00:00', '%Y-%m-%d %H:%M:%S'))
    write(os.path.join(top, 'readme.txt'), b'hello\n' * 100, prot=0x00, comment='The readme', mtime=base)
    write(os.path.join(top, 'empty'), b'', prot=0x40, mtime=base + 1)
    write(os.path.join(top, 'Devs/Monitors/PAL'), rnd_bytes(rng, 3000), prot=0x02, comment='monitor', mtime=base + 2)
    write(os.path.join(top, 'big.bin'), rnd_bytes(rng, 200000), prot=0x10, mtime=base + 3)
    write(os.path.join(top, 'packme.dat'), rnd_bytes(rng, 150000, True), mtime=base + 4)
    write(os.path.join(top, 'a b/c.d'), b'space', mtime=base + 5)
    write(os.fsdecode(os.path.join(os.fsencode(top), b'Gr\xe4ber/F\xfc\xdfe')), b'latin1', comment='Kommentar \xe4', mtime=base + 6)
    write(os.path.join(top, 'A.txt'), b'x', mtime=base + 7)
    write(os.path.join(top, 'A/inner'), b'y', mtime=base + 8)
    write(os.path.join(top, 'A-b'), b'z', mtime=base + 9)
    os.makedirs(os.path.join(top, 'EmptyDir'))
    setmeta(os.path.join(top, 'EmptyDir'), prot=0x80, comment='dir note')
    os.symlink('Devs/Monitors/PAL', os.path.join(top, 'softlink'))
    for i in range(count):
        d = os.path.join(top, 'deep', 'l%d' % (i % 5), 's%d' % (i % 3))
        write(os.path.join(d, 'f%03d' % i), rnd_bytes(rng, rng.randrange(0, 5000)),
              prot=rng.choice([0, 0x10, 0x20, 0x40, 0x0F]), comment=rng.choice(['', 'c%d' % i]),
              mtime=base + 100 + i)
    for dp, ds, fs in os.walk(top):                # fixed directory dates
        os.utime(dp, (base, base))

def restore_cmp(e, *args, expect=None, label=''):
    out_dir = os.path.join(e.root, 'restore_%d' % random.randrange(1 << 30))
    e.run(e.name, 'RESTORE', 'TO=' + out_dir, *args)
    got = snapshot(out_dir)
    want = expect if expect is not None else snapshot(e.src)
    d = diff(want, got)
    assert not d, '%s restore differs:\n  %s' % (label, '\n  '.join(d[:20]))
    shutil.rmtree(out_dir)
    return got

def catalogs(e):
    return abformat.check_jobdir(e.jobdir)

# ---------------------------------------------------------------- tests
def t_full_restore():
    e = Env('full'); rng = random.Random(1)
    fill_tree(e.src, rng)
    e.job()
    rc, out = e.run(e.name, 'FULL')
    assert 'Done:' in out and 'Compression' not in out, out
    res = catalogs(e)
    assert len(res) == 1
    h, files = list(res.values())[0]
    assert h['type'] == 'F' and h['src'][0]['spec'] == e.src
    assert files[(0, 'softlink')][0]['type'] == 3 and files[(0, 'softlink')][0]['link'] == 'Devs/Monitors/PAL'
    assert files[(0, 'empty')][0]['bref'] == 0xFFFF
    restore_cmp(e, label='full')
    rc, out = e.run(e.name, 'VERIFY')
    assert ', 0 bad' in out, out

def t_incremental():
    e = Env('incr'); rng = random.Random(2)
    fill_tree(e.src, rng)
    e.job()
    e.run(e.name, 'FULL')
    snap1 = snapshot(e.src)
    # changes: content, new file, deleted file, comment only, protection only, A bit only
    write(os.path.join(e.src, 'readme.txt'), b'changed\n', prot=0, comment='The readme')
    write(os.path.join(e.src, 'new/file'), b'new one')
    os.remove(os.path.join(e.src, 'A-b'))
    setmeta(os.path.join(e.src, 'Devs/Monitors/PAL'), comment='new note')
    setmeta(os.path.join(e.src, 'big.bin'), prot=0x10 | 0x40)
    setmeta(os.path.join(e.src, 'packme.dat'), prot=0x12)          # only the A bit (+e from the mode): not a change
    e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert '4 written' in out, out
    snap2 = snapshot(e.src)
    res = catalogs(e)
    assert len(res) == 2
    inc = [v for v in res.values() if v[0]['type'] == 'I'][0]
    assert len(inc[0]['bak']) == 2
    assert (0, 'A-b') not in inc[1] and (0, 'new/file') in inc[1]
    restore_cmp(e, label='latest')
    restore_cmp(e, 'DATE=2026-12-01', expect=snap1, label='step back')
    # the A bit: the restored packme.dat has the new protection bits (catalog = disk)
    assert snap2[b'packme.dat'][2] == 0x12

def t_auto_schedule_rules():
    e = Env('auto'); rng = random.Random(3)
    fill_tree(e.src, rng, 5)
    e.job(FullEvery=7, KeepFull=0)
    kinds = []
    for day in range(16):
        write(os.path.join(e.src, 'daily'), b'%d' % day)
        rc, out = e.run(e.name, 'AUTO')
        kinds.append('F' if '=== Full' in out else 'I')
        e.later(days=1)
    assert ''.join(kinds) == 'FIIIIIIFIIIIIIFI', ''.join(kinds)
    res = catalogs(e)
    assert len(res) == 16
    # FullDay: Sunday 2026-12-06
    e2 = Env('fullday'); fill_tree(e2.src, rng, 3)
    e2.job(FullEvery=0, FullDay='Sun', KeepFull=0)
    kinds = []
    for day in range(8):                          # 2026-12-01 is a Tuesday
        rc, out = e2.run(e2.name, 'AUTO')
        kinds.append('F' if '=== Full' in out else 'I')
        e2.later(days=1)
    assert ''.join(kinds) == 'FIIIIFII', ''.join(kinds)

def t_compression_split():
    e = Env('split'); rng = random.Random(4)
    fill_tree(e.src, rng, 10)
    for i in range(6):
        write(os.path.join(e.src, 'blob%d' % i), rnd_bytes(rng, 400000))
    write(os.path.join(e.src, 'huge'), rnd_bytes(rng, 1500000))      # bigger than a volume
    e.job(Compression='TEST', SplitSize=1)
    write(os.path.join(e.src, 'runs'), b'a' * 3000000)
    rc, out = e.run(e.name, 'FULL')
    import re
    m = re.search(r'Compression \(TEST\) saved ([\d.]+) MB, (\d+)%', out)
    raw = sum(os.path.getsize(os.path.join(dp, f)) for dp, ds, fs in os.walk(e.src) for f in fs if not os.path.islink(os.path.join(dp, f)))
    kept = sum(os.path.getsize(os.path.join(e.jobdir, n)) for n in os.listdir(e.jobdir) if n[-3:].isdigit())
    e.job(SplitSize=1); e.later(days=1); e.run(e.name, 'INCREMENTAL')
    rows = e.run(e.name, 'LIST')[1].splitlines()
    assert ' TEST ' in rows[1] and ' no ' in rows[2], rows
    out2 = e.run(e.name, 'RESTORE', 'CHECK', 'BACKUP=20261201')[1]
    assert 'packed with XPK TEST' in out2, out2
    for n in os.listdir(e.jobdir):                  # the incremental is not looked at below
        if '-I.' in n: os.remove(os.path.join(e.jobdir, n))
    assert m and int(m.group(2)) == (raw - kept) * 100 // raw and abs(float(m.group(1)) - (raw - kept) / 1048576) < .11, (out, raw, kept)
    vols = sorted(n for n in os.listdir(e.jobdir) if len(n) > 4 and n[-4] == '.' and n[-3:].isdigit())
    assert len(vols) >= 4, vols
    for v in vols:
        size = os.path.getsize(os.path.join(e.jobdir, v))
        assert size <= 1048576 or size > 1500000, (v, size)
    res = catalogs(e)
    h, files = list(res.values())[0]
    assert h['xpk'] == 'TEST'
    restore_cmp(e, label='split+packed')
    # packme.dat must have been stored packed
    rec = files[(0, 'packme.dat')][0]
    v = open(os.path.join(e.jobdir, '%s-F.%03d' % (h['stamp'], rec['vol'])), 'rb').read()
    p = rec['off'] + 4 + 4 + 4 + 4 + 12 + 4 + 2 + len('packme.dat')
    assert struct.unpack('>I', v[p:p + 4])[0] & 0x80000000, 'not packed'

def t_selection():
    e = Env('select'); rng = random.Random(5)
    fill_tree(e.src, rng, 20)
    write(os.path.join(e.src, 'deep/l1/keep/this'), b'keep')
    write(os.path.join(e.src, 'x.bak'), b'bak')
    write(os.path.join(e.src, 'pic.iff'), b'FORM....ILBM')
    write(os.path.join(e.src, 'huge.bin'), rnd_bytes(rng, 300000))
    write(os.path.join(e.src, 'arc.LHA'), b'lha')
    write(os.path.join(e.src, 'notlha'), b'no dot')
    e.job(Exclude=[e.src + '/deep', e.src + '/Devs/Monitors'], Include=[e.src + '/deep/l1/keep'],
          SkipFiles='#?.(bak|tmp), .iff ,.lha', MaxFileSize=250)
    e.run(e.name, 'FULL')
    h, files = list(catalogs(e).values())[0]
    paths = set(p for (s, p) in files)
    assert 'deep/l1/keep/this' in paths and 'deep' in paths and 'deep/l1' in paths, paths
    assert not any(p.startswith('deep/l0') for p in paths)
    assert 'Devs' in paths and 'Devs/Monitors' not in paths
    assert 'x.bak' not in paths and 'pic.iff' not in paths and 'huge.bin' not in paths
    assert 'arc.LHA' not in paths and 'notlha' in paths, paths   # an ending, any case; not a bare 'lha'
    assert 'big.bin' in paths                       # 200000 < 250 KB
    # an Include rule on exactly a filtered object keeps it (the window's grey entries)
    write(os.path.join(e.src, 'y.bak'), b'other bak')
    e.job(Exclude=[e.src + '/deep', e.src + '/Devs/Monitors'],
          Include=[e.src + '/deep/l1/keep', e.src + '/x.bak', e.src + '/huge.bin'],
          ExcludePattern='#?.(bak|tmp)', SkipFiles='.iff', MaxFileSize=250)       # an older job's key joins the list
    e.later(days=1)
    e.run(e.name, 'FULL')
    newest = max(catalogs(e).items())[1][1]
    paths = set(p for (s, p) in newest)
    assert 'x.bak' in paths and 'huge.bin' in paths, paths
    assert 'y.bak' not in paths and 'pic.iff' not in paths

def t_import():
    # another installation's "Test", imported where a "Test" exists already
    o = Env('import_other'); o.job(KeepFull=3, Schedule='Yes')
    open(os.path.join(o.src, 'a'), 'w').write('other')
    o.run('Test', 'FULL')
    e = Env('import'); e.job()
    open(os.path.join(e.src, 'a'), 'w').write('mine')
    e.run('Test', 'FULL')
    assert e.run('FROM=' + o.jobdir, 'IMPORT')[1].startswith('Imported as the job Test 2.')
    new = open(os.path.join(e.jobs, 'Test 2.job')).read().splitlines()
    for w in ('Name=Test 2', 'Destination=' + o.dest, 'Directory=Test', 'KeepFull=3', 'Schedule=No', 'Source=' + o.src):
        assert w in new, (w, new)
    for args in (['FROM=' + o.jobdir], ['FROM=' + e.jobdir]):         # both are jobs now
        rc, out = e.run(*args, 'IMPORT')
        assert rc == 5 and 'already' in out, out
    to = os.path.join(e.root, 'out')
    e.run('Test 2', 'RESTORE', 'TO=' + to)
    assert open(os.path.join(to, 'a')).read() == 'other'
    e.later(days=1)
    e.run('Test 2', 'INCREMENTAL')                  # goes on in the same place
    assert len(abformat.check_jobdir(o.jobdir)) == 2 and len(abformat.check_jobdir(e.jobdir)) == 1
    assert os.listdir(o.dest) == ['Test'], os.listdir(o.dest)
    # the saved settings are lost: sources come from the catalog
    os.remove(os.path.join(o.jobdir, 'Job')); os.remove(os.path.join(e.jobs, 'Test 2.job'))
    e.run('FROM=' + o.jobdir, 'IMPORT')
    assert 'Source=' + o.src in open(os.path.join(e.jobs, 'Test 2.job')).read().splitlines()
    assert e.run('FROM=' + e.src, 'IMPORT', ok=None)[0] == 10
    assert e.run('IMPORT', ok=None)[0] == 10

def t_clock():
    e = Env('clock'); e.job()
    open(os.path.join(e.src, 'a'), 'w').write('a')
    e.now = '1978-01-01 00:00:55'
    rc, out = e.run('Test', 'FULL')
    assert rc == 5 and 'clock is not set' in out, out
    e.now = '2026-12-10 03:00:00'                   # the clock was set: no complaint
    rc, out = e.run('Test', 'FULL')
    assert rc == 0 and 'arning' not in out, out
    e.now = '2026-12-10 02:00:30'                   # summer time ended
    rc, out = e.run('Test', 'INCREMENTAL')
    assert rc == 0 and 'arning' not in out, out
    e.now = '2026-12-08 03:00:00'
    rc, out = e.run('Test', 'INCREMENTAL')
    assert rc == 5 and 'check the clock' in out, out
    baks = abformat.check_jobdir(e.jobdir)
    assert len(baks) == 4, sorted(baks)

def t_prune():
    e = Env('prune'); rng = random.Random(6)
    fill_tree(e.src, rng, 5)
    e.job(KeepFull=2)
    for i in range(3):
        e.run(e.name, 'FULL'); e.later(days=1)
        e.run(e.name, 'INCREMENTAL'); e.later(days=1)
    res = catalogs(e)
    sets = set(h['setstamp'] for h, f in res.values())
    assert len(sets) == 2 and len(res) == 4, (sets, len(res))
    left = os.listdir(e.jobdir)
    assert not any(n.startswith('20261201') for n in left), left

def t_prune_chosen():
    e = Env('prunesel'); e.job(KeepFull=0)
    snaps = {}
    for i, k in enumerate(('FULL', 'INCREMENTAL', 'INCREMENTAL', 'INCREMENTAL', 'FULL', 'INCREMENTAL')):
        write(os.path.join(e.src, 'f%d' % i), b'%d' % i)
        e.run(e.name, k)
        snaps['202612%02d-030000' % (i + 1)] = snapshot(e.src)
        e.later(days=1)
    def left(): return sorted(h['stamp'] for h, f in catalogs(e).values())
    for bad in ('BACKUP=202612', 'BACKUP=20261209-030000', 'DATE=2026-12-03'):       # only a whole, existing name
        assert e.run(e.name, 'PRUNE', bad, ok=None)[0] == 10
    assert len(left()) == 6
    # one takes those built on it, not the ones before it, nor another set
    rc, out = e.run(e.name, 'PRUNE', 'BACKUP=20261203-030000')
    assert rc == 0 and '2 backup(s) deleted' in out, out
    want = ['20261201-030000', '20261202-030000', '20261205-030000', '20261206-030000']
    assert left() == want, left()
    for s in want: restore_cmp(e, 'BACKUP=' + s, expect=snaps[s], label=s)
    assert '2 backup(s) deleted' in open(os.path.join(e.jobdir, 'AmiBackup.log')).read()
    e.run(e.name, 'PRUNE', 'BACKUP=20261206-030000')         # the newest: the next incremental goes on from the one before
    write(os.path.join(e.src, 'new'), b'n'); e.later(days=1)
    e.run(e.name, 'INCREMENTAL'); restore_cmp(e, label='goes on')
    e.run(e.name, 'PRUNE', 'BACKUP=20261201-030000')         # a full one: its whole set
    assert len(left()) == 2 and left()[0] == '20261205-030000', left()
    # not while a backup runs
    import fcntl
    with open(os.path.join(e.jobdir, 'Running'), 'w') as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        assert e.run(e.name, 'PRUNE', 'BACKUP=20261205-030000', ok=None)[0] == 10 and len(left()) == 2

def t_joblog():
    e = Env('joblog'); rng = random.Random(16)
    fill_tree(e.src, rng, 5)
    e.job(KeepFull=1)
    e.run(e.name, 'FULL')
    restore_cmp(e, label='joblog')
    e.run(e.name, 'VERIFY'); e.run(e.name, 'PRUNE')
    log = os.path.join(e.jobdir, 'AmiBackup.log')
    text = open(log, encoding='latin-1').read()
    for want in ('=== Full backup of', '=== Restore of', '=== Verify of', '=== Prune of', 'set(s) deleted'):
        assert want in text, (want, text)
    # past 256 KB the next run keeps the newest 128 KB, from a line start
    with open(log, 'a') as f:
        for i in range(6000): f.write('filler line %05d %s\n' % (i, 'x' * 40))
    e.run(e.name, 'VERIFY')
    data = open(log, 'rb').read()
    assert 128 * 1024 - 100 < len(data) < 128 * 1024 + 4096, len(data)
    assert data.startswith(b'filler line ') and data.rstrip().endswith(b'bad'), data[:40] + data[-60:]

def t_interrupted():
    e = Env('interrupt'); rng = random.Random(7)
    fill_tree(e.src, rng, 30)
    e.job()
    rc, out = e.run(e.name, 'FULL', env={'AMIBACKUP_BREAK_AFTER': '20'}, ok=(10, 20))
    assert 'not completed' in out, out
    assert not any(n.endswith('.cat') for n in os.listdir(e.jobdir))
    e.later(minutes=5)
    rc, out = e.run(e.name, 'INCREMENTAL')        # no backup yet: becomes a full
    assert 'interrupted backup' in out and '=== Full' in out, out
    left = os.listdir(e.jobdir)
    assert len([n for n in left if n.endswith('.cat')]) == 1 and not any(n.endswith('.tmp') for n in left), left
    assert len(set(n[:17] for n in left if n[:2] == '20')) == 1, left
    restore_cmp(e, label='after interrupt')

def t_read_error_and_unreadable():
    e = Env('readerr'); rng = random.Random(8)
    fill_tree(e.src, rng, 5)
    write(os.path.join(e.src, 'readfail.bin'), rnd_bytes(rng, 200000))
    secret = os.path.join(e.src, 'secret')
    write(secret, b'no access')
    e.job()
    e.run(e.name, 'FULL', env={'AMIBACKUP_READ_FAIL': '1'})
    h, files = list(catalogs(e).values())[0]
    rec = files[(0, 'readfail.bin')][0]
    assert rec['flags'] & 1 and rec['size'] < 200000, rec
    # an unreadable file in an incremental keeps its previous version
    if os.geteuid() != 0:
        os.chmod(secret, 0)
        e.later(days=1)
        rc, out = e.run(e.name, 'INCREMENTAL')
        os.chmod(secret, 0o644)
        res = catalogs(e)
        inc = [v for v in res.values() if v[0]['type'] == 'I'][0]
        assert (0, 'secret') in inc[1], 'secret lost'
        # it was not changed, so it is simply unchanged; force a change and retry
        write(secret, b'changed but unreadable')
        os.chmod(secret, 0)
        e.later(days=1)
        rc, out = e.run(e.name, 'INCREMENTAL')
        os.chmod(secret, 0o644)
        assert rc == 5 and 'previous backup of it is kept' in out, out

def t_check_contents():
    e = Env('check'); rng = random.Random(9)
    fill_tree(e.src, rng, 5)
    p = os.path.join(e.src, 'big.bin')
    e.job()
    e.run(e.name, 'FULL')
    st = os.stat(p)
    data = bytearray(open(p, 'rb').read()); data[1000] ^= 0xFF
    open(p, 'wb').write(data)
    os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns))
    e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert '0 written' in out, out
    e.job(CheckContents='Yes')
    e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert '1 written' in out and 'Changed contents' in out, out
    restore_cmp(e, label='check contents')

def t_restore_options():
    e = Env('restoreopts'); rng = random.Random(10)
    fill_tree(e.src, rng, 10)
    e.job()
    e.run(e.name, 'FULL')
    snap = snapshot(e.src)
    # selected paths only
    out_dir = os.path.join(e.root, 'part')
    e.run(e.name, 'RESTORE', e.src + '/Devs', 'readme.txt', 'TO=' + out_dir)
    got = snapshot(out_dir)
    want = {k: v for k, v in snap.items() if k.startswith(b'Devs') or k == b'readme.txt'}
    d = diff(want, got, ignore_dir_dates=False)
    assert not d, d
    # ORIGINAL with OVERWRITE policies
    p = os.path.join(e.src, 'readme.txt')
    write(p, b'local change', prot=0, comment='The readme')
    e.run(e.name, 'RESTORE', 'readme.txt', 'ORIGINAL')                     # NEVER
    assert open(p, 'rb').read() == b'local change'
    e.run(e.name, 'RESTORE', 'readme.txt', 'ORIGINAL', 'OVERWRITE=OLDER')  # local is newer
    assert open(p, 'rb').read() == b'local change'
    e.run(e.name, 'RESTORE', 'readme.txt', 'ORIGINAL', 'OVERWRITE=ALWAYS')
    assert open(p, 'rb').read() == b'hello\n' * 100
    os.remove(os.path.join(e.src, 'deep/l0/s0/f000'))
    e.run(e.name, 'RESTORE', 'ORIGINAL')
    assert not diff(snap, snapshot(e.src), ignore_dir_dates=True)
    # FROM= without the job settings
    shutil.rmtree(e.jobs); os.makedirs(e.jobs)
    out_dir = os.path.join(e.root, 'from')
    e.run('FROM=' + e.jobdir, 'RESTORE', 'TO=' + out_dir)
    assert not diff(snap, snapshot(out_dir))
    # CHECK: names too long for old FFS
    write(os.path.join(e.src, 'n' * 40), b'long')
    e.job()
    e.later(days=1)
    e.run(e.name, 'INCREMENTAL')
    rc, out = e.run(e.name, 'RESTORE', 'TO=' + os.path.join(e.root, 'ffs'), 'CHECK', env={'AMIBACKUP_DOSTYPE': '444F5301'})
    assert rc == 5 and 'too long' in out, out

def t_deleted_log():
    e = Env('gone'); base = e.src
    for n in ('a', 'dir/x', 'dir/sub/y', 'dirt', 'keep/k', 'drop/d', 'z'):
        write(os.path.join(base, n), n.encode())
    e.job()
    rc, out = e.run(e.name, 'FULL')
    assert 'Since the last' not in out, out
    os.remove(os.path.join(base, 'a')); os.remove(os.path.join(base, 'z'))
    shutil.rmtree(os.path.join(base, 'dir'))
    e.job(Exclude=[base + '/drop'])
    e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert rc == 0, out
    for w in ('Deleted since the last backup: %s/a\n' % base, 'Deleted since the last backup: %s/z\n' % base,
              'Deleted since the last backup: %s/dir (directory, 2 files)\n' % base,
              'Since the last backup: 4 files and 2 directories deleted', '1 files are still there but no longer selected'):
        assert w in out, (w, out)
        assert w in open(os.path.join(e.jobdir, 'AmiBackup.log')).read(), w
    assert out.count('Deleted since') == 3, out
    e.later(days=1)                                 # told once
    assert '0 files and 0 directories deleted' in e.run(e.name, 'INCREMENTAL')[1]
    # a source that is away, or an unreadable directory, is not deleted
    os.rename(base, base + '.away'); e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert 'Deleted since' not in out and '0 files and 0 dir' in out, out
    os.rename(base + '.away', base)
    # a long list is cut
    for i in range(130): write(os.path.join(base, 'many%03d' % i), b'm')
    e.later(days=1); e.run(e.name, 'INCREMENTAL')
    for i in range(130): os.remove(os.path.join(base, 'many%03d' % i))
    e.later(days=1); rc, out = e.run(e.name, 'INCREMENTAL')
    assert out.count('Deleted since the last backup: /') == 100 and ': 30 more' in out and '130 files and 0' in out, out

def t_exact_restore():
    e = Env('exact'); rng = random.Random(77)
    fill_tree(e.src, rng)
    e.dest = os.path.join(e.src, 'Backups')         # on the same disk
    e.jobs = os.path.join(e.src, 'Prefs', 'AmiBackup'); os.makedirs(e.jobs)
    write(os.path.join(e.src, 'private/secret'), b's')
    write(os.path.join(e.src, 'x.bak'), b'bak')
    e.job(Exclude=[e.src + '/private'], SkipFiles='.bak')
    e.run(e.name, 'FULL')
    def snap():
        return {k: v for k, v in snapshot(e.src).items() if not k.startswith((b'Backups', b'Prefs'))}
    want = snap()
    sysenv = {'AMIBACKUP_SYS': e.src}
    # nothing to do: nothing is written
    ino = os.stat(os.path.join(e.src, 'big.bin')).st_ino
    rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE', env=sysenv)
    assert rc == 0 and 'Restored 0 files' in out and 'deleted: 0 files, 0 dir' in out and 'reset the machine now' in out, out
    assert os.stat(os.path.join(e.src, 'big.bin')).st_ino == ino and not diff(want, snap(), True)
    def mess():
        write(os.path.join(e.src, 'extra'), b'e')
        write(os.path.join(e.src, 'newdir/deep/er/f'), b'f')
        write(os.path.join(e.src, 'mixed/f'), b'f'); write(os.path.join(e.src, 'mixed/f.bak'), b'kept: the job skips .bak')
        write(os.path.join(e.src, 'big.bin'), rnd_bytes(rng, 200000))     # same size
        os.remove(os.path.join(e.src, 'packme.dat'))
        setmeta(os.path.join(e.src, 'A.txt'), prot=0x05, comment='changed')
        os.remove(os.path.join(e.src, 'A-b')); os.makedirs(os.path.join(e.src, 'A-b/in'))   # file -> directory
        shutil.rmtree(os.path.join(e.src, 'EmptyDir')); write(os.path.join(e.src, 'EmptyDir'), b'file')
        outside = os.path.join(e.root, 'outside'); write(os.path.join(outside, 'o'), b'o')
        for l in ('dirlink', 'softlink'):
            if os.path.lexists(os.path.join(e.src, l)): os.remove(os.path.join(e.src, l))
            os.symlink(outside, os.path.join(e.src, l))
        write(os.path.join(e.jobs, 'Other.job'), b'Name=Other\n')
    mess()
    before = snapshot(e.src); before.pop(b'Backups/Test/AmiBackup.log')
    def unchanged():
        now = snapshot(e.src); now.pop(b'Backups/Test/AmiBackup.log')
        return diff(before, now, True)
    # without FORCE, and with CHECK, it only tells
    for args in (['EXACT'], ['EXACT', 'FORCE', 'CHECK']):
        rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', *args, env=sysenv)
        assert 'Would delete: %s/extra\n' % e.src in out and 'close ALL programs' in out, out
        assert not unchanged(), unchanged()
    assert e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'OVERWRITE=ALWAYS', ok=None)[0] == 10
    # a missing volume, a damaged catalog or lost settings: hands off
    jd = e.jobdir
    vol = [n for n in os.listdir(jd) if n.endswith('.001')][0]; cat = [n for n in os.listdir(jd) if n.endswith('.cat')][0]
    for n in (vol, 'Job'):
        os.rename(os.path.join(jd, n), os.path.join(e.root, n))
        rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE', ok=None)
        os.rename(os.path.join(e.root, n), os.path.join(jd, n))
        assert rc == 10 and 'Nothing was changed' in out and not unchanged(), (n, out, unchanged())
    good = open(os.path.join(jd, cat), 'rb').read()
    st = os.stat(os.path.join(jd, cat)); k = good.index(b'readme.txt')
    open(os.path.join(jd, cat), 'wb').write(good[:k] + b'X' + good[k + 1:])
    rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE', ok=None)
    open(os.path.join(jd, cat), 'wb').write(good); os.utime(os.path.join(jd, cat), ns=(st.st_atime_ns, st.st_mtime_ns))
    assert rc == 10 and 'catalog is damaged' in out and not unchanged(), (out, unchanged())
    # only a part of it
    rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE', e.src + '/newdir')
    assert not os.path.exists(e.src + '/newdir') and os.path.exists(e.src + '/extra'), out
    # all
    rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE')
    got = snap()
    assert got.pop(b'mixed')[0] == 'dir' and got.pop(b'mixed/f.bak')
    d = diff(want, got, True)
    assert not d, (d, out)
    assert 'Deleted: %s/extra\n' % e.src in open(os.path.join(jd, 'AmiBackup.log')).read()
    assert os.path.exists(os.path.join(e.root, 'outside/o'))                    # links are not followed
    assert os.path.exists(os.path.join(e.jobs, 'Other.job')) and len(catalogs(e)) == 1
    # damaged data: the file that is there stays
    write(os.path.join(e.src, 'big.bin'), b'still here')
    v = bytearray(open(os.path.join(jd, vol), 'rb').read())
    v[v.index(b'big.bin') + 5000] ^= 0xFF
    open(os.path.join(jd, vol), 'wb').write(v)
    rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE', ok=None)
    assert rc == 10 and 'not replaced' in out and open(os.path.join(e.src, 'big.bin'), 'rb').read() == b'still here', out
    assert not os.path.exists(os.path.join(e.src, 'AmiBackup.new'))

def t_exact_missing_source():
    # a full backup made while a source was away must not empty it
    e = Env('exactaway'); two = os.path.join(e.root, 'two')
    write(os.path.join(e.src, 'a'), b'a')
    e.job(sources=[e.src, two])
    e.run(e.name, 'FULL')
    write(os.path.join(two, 'precious'), b'p'); write(os.path.join(e.src, 'b'), b'b')
    rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE')
    assert os.path.exists(two + '/precious') and not os.path.exists(e.src + '/b') and 'nothing is deleted there' in out, out

def t_exact_fuzz():
    rng = random.Random(4711)
    for n in range(25):
        e = Env('exactfuzz')
        names = ['a', 'b', 'a b', 'a.b', 'a-b', 'aa', 'B2', 'c']
        def grow(top, depth):
            for x in rng.sample(names, rng.randrange(1, 6)):
                p = os.path.join(top, x)
                if os.path.lexists(p): continue
                if depth and rng.random() < .5: os.makedirs(p); grow(p, depth - 1)
                else: write(p, rnd_bytes(rng, rng.randrange(0, 40)))
        grow(e.src, 3); e.job(); e.run(e.name, 'FULL')
        want = snapshot(e.src)
        for dp, ds, fs in os.walk(e.src, topdown=False):
            for f in fs:
                if rng.random() < .3: os.remove(os.path.join(dp, f))
            for d in ds:
                if rng.random() < .2: shutil.rmtree(os.path.join(dp, d))
        grow(e.src, 3)
        rc, out = e.run(e.name, 'RESTORE', 'ORIGINAL', 'EXACT', 'FORCE')
        d = diff(want, snapshot(e.src))
        assert not d, (n, d, out)

def t_multi_source():
    e = Env('multi'); rng = random.Random(11)
    s1, s2 = os.path.join(e.root, 'one'), os.path.join(e.root, 'two')
    fill_tree(s1, rng, 3); fill_tree(s2, rng, 3)
    e.job(sources=[s1, s2, os.path.join(e.root, 'missing')])
    rc, out = e.run(e.name, 'FULL')
    assert rc == 5 and 'not available' in out, out
    out_dir = os.path.join(e.root, 'r')
    e.run(e.name, 'RESTORE', 'TO=' + out_dir)
    lab1 = s1.replace('/', '_').lstrip('_')
    names = sorted(os.listdir(out_dir))
    assert len(names) == 2, names
    assert not diff(snapshot(s1), snapshot(os.path.join(out_dir, names[0])))
    # the missing source appears: its sources list differs? no - same job, same list
    os.makedirs(os.path.join(e.root, 'missing'))
    write(os.path.join(e.root, 'missing', 'now'), b'here')
    e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert '1 written' in out, out
    # changing the sources forces a full backup
    e.job(sources=[s1])
    e.later(days=1)
    rc, out = e.run(e.name, 'INCREMENTAL')
    assert 'have changed' in out and '=== Full' in out, out

def t_damage():
    e = Env('damage'); rng = random.Random(12)
    fill_tree(e.src, rng, 10)
    e.job()
    e.run(e.name, 'FULL')
    vol = [n for n in os.listdir(e.jobdir) if n.endswith('.001')][0]
    vp = os.path.join(e.jobdir, vol)
    data = bytearray(open(vp, 'rb').read())
    data[len(data) // 2] ^= 0x55
    open(vp, 'wb').write(data)
    rc, out = e.run(e.name, 'VERIFY', ok=(10,))
    assert '1 bad' in out, out
    cat = [n for n in os.listdir(e.jobdir) if n.endswith('.cat')][0]
    cp = os.path.join(e.jobdir, cat)
    data = bytearray(open(cp, 'rb').read())
    data[len(data) // 2] ^= 0x01
    open(cp, 'wb').write(data)
    rc, out = e.run(e.name, 'CONTENTS', ok=(10,))
    assert 'damaged' in out, out

def t_cli_misc():
    e = Env('cli'); rng = random.Random(13)
    fill_tree(e.src, rng, 3)
    e.job(Schedule='Yes', Days='Mon,Wed', Time='21:30')
    rc, out = e.run('JOBS')
    assert 'next: 2026-12-02 21:30' in out, out           # 2026-12-01 is a Tuesday
    e.run(e.name, 'FULL')
    rc, out = e.run(e.name, 'LIST')
    assert 'Full' in out, out
    rc, out = e.run(e.name, 'CONTENTS', '#?.txt')
    assert 'readme.txt' in out and 'A.txt' in out and 'PAL' not in out, out
    rc, out = e.run(e.name, 'CONTENTS', 'BACKUP=1999', ok=(10,))
    assert 'No matching' in out

def t_order_fuzz():
    """Random names, random changes over many incrementals; every
    snapshot must restore exactly what was on disk at that time."""
    e = Env('fuzz'); rng = random.Random(14)
    alphabet = 'aAbB_-.1 \xe4\xc4~'
    e.job(KeepFull=0, FullEvery=4)
    files = {}
    snaps = []
    for step in range(10):
        for _ in range(rng.randrange(3, 12)):
            depth = rng.randrange(0, 3)
            parts = [''.join(rng.choice(alphabet) for _ in range(rng.randrange(1, 6))).strip() or 'x' for _ in range(depth + 1)]
            rel = '/'.join(parts)
            p = os.path.join(e.src, rel)
            try:
                if os.path.isdir(p): continue
                if any(os.path.isfile(os.path.join(e.src, '/'.join(parts[:i]))) for i in range(1, len(parts))): continue
                write(p, rnd_bytes(rng, rng.randrange(0, 70000)), prot=rng.choice([0, 0x10, 5]))
                files[rel] = 1
            except (OSError, UnicodeEncodeError):
                pass
        for rel in list(files):
            if rng.random() < 0.15 and os.path.isfile(os.path.join(e.src, rel)):
                os.remove(os.path.join(e.src, rel)); del files[rel]
        for dp, ds, fs in os.walk(e.src):
            os.utime(dp, (1700000000, 1700000000))
        snaps.append((e.now, snapshot(e.src)))
        e.run(e.name, 'AUTO')
        e.later(days=1)
    for when, snap in snaps:
        restore_cmp(e, 'DATE=' + when, expect=snap, label='fuzz ' + when)
    catalogs(e)

def t_scripts():
    e = Env('scripts'); rng = random.Random(21)
    fill_tree(e.src, rng, 5)
    log = os.path.join(e.root, 'script.log')
    def lines():
        r = open(log).read().splitlines() if os.path.exists(log) else []
        open(log, 'w').close()
        return r
    # both scripts, the placeholders, output into the job log
    e.job(ScriptBefore='echo before %%j %%t >> %s; echo hello from before' % log,
          ScriptAfter='echo after %%j %%t %%r 100%%%% >> %s' % log)
    rc, out = e.run(e.name, 'FULL')
    assert lines() == ['before Test Full', 'after Test Full OK 100%'], out
    n = len(catalogs(e))
    # AUTO: the after script is told what it became
    e.later(days=1)
    e.run(e.name, 'AUTO')
    assert lines() == ['before Test Auto', 'after Test Incremental OK 100%']
    jl = open(os.path.join(e.jobdir, 'AmiBackup.log')).read()
    assert 'Script before the job' in jl and 'hello from before' in jl and 'Script after the job' in jl, jl
    n += 1
    # a failing before script: no backup, no after script ...
    e.later(days=1)
    e.job(ScriptBefore='exit 10', ScriptAfter='echo after %%r >> %s' % log)
    rc, out = e.run(e.name, 'FULL', ok=(10,))
    assert 'failed (return code 10)' in out and 'was not made' in out, out
    assert lines() == [] and len(catalogs(e)) == n
    # ... unless it is to run always
    e.job(ScriptBefore='exit 10', ScriptAfter='echo after %%r >> %s' % log, ScriptAfterAlways='Yes')
    e.run(e.name, 'FULL', ok=(10,))
    assert lines() == ['after ERROR']
    # a warning from the before script still makes the backup
    e.job(ScriptBefore='exit 5', ScriptAfter='echo after %%r >> %s' % log)
    rc, out = e.run(e.name, 'FULL', ok=(5,))
    assert lines() == ['after WARN'] and len(catalogs(e)) == n + 1, out
    n += 1
    # stopped (Ctrl-C): the after script only with ScriptAfterAlways
    e.later(days=1)
    e.job(ScriptAfter='echo after %%r >> %s' % log)
    e.run(e.name, 'FULL', env={'AMIBACKUP_BREAK_AFTER': '3'}, ok=None)
    assert lines() == []
    e.job(ScriptAfter='echo after %%t %%r >> %s' % log, ScriptAfterAlways='Yes')
    e.run(e.name, 'FULL', env={'AMIBACKUP_BREAK_AFTER': '3'}, ok=None)
    assert lines() == ['after Full STOPPED']
    # a command that does not exist
    e.job(ScriptBefore='no-such-command-here')
    rc, out = e.run(e.name, 'FULL', ok=(10,))
    assert 'could not be started' in out, out
    # the settings survive the editor's save (job_save)
    j = open(os.path.join(e.jobs, 'Test.job')).read()
    assert 'ScriptBefore=no-such-command-here' in j

def t_log_why():
    div = '-' * 50
    e = Env('why'); write(e.src + '/a', b'a')
    e.job(FullEvery=7, FullDay='Mon', KeepFull=0)
    def run(now, kind='AUTO'):
        e.now = now; return e.run(e.name, kind)[1]
    assert 'Full, because there is no full backup yet' in run('2026-12-27 20:00:00')
    assert 'Full, because it is Monday' in run('2026-12-28 22:00:00')
    assert "Incremental, because today's full backup is already made; the next full one is due 2027-01-04" in run('2026-12-28 22:40:00')
    assert 'Incremental, because no full backup is due today; the next full one is due 2027-01-04' in run('2026-12-30 22:40:00')
    assert 'because' not in run('2026-12-30 23:00:00', 'INCREMENTAL') + run('2026-12-30 23:10:00', 'FULL')
    e.job(FullEvery=7, KeepFull=0)
    assert 'Full, because the last full backup is 8 days old' in run('2027-01-07 01:00:00')
    e.job(FullEvery=0, KeepFull=0)
    assert 'only by hand' in run('2027-01-08 01:00:00')
    e.run(e.name, 'VERIFY')
    log = open(os.path.join(e.jobdir, 'AmiBackup.log')).read()
    assert log.count(div) == log.count('=== ') == 9, log              # one above each run
    assert all(x.startswith('=== ') for x in log.split(div + '\n')[1:]), log
    # a before script belongs to its backup: one divider, above the script
    e.job(FullEvery=0, KeepFull=0, ScriptBefore='echo hello', ScriptAfter='echo bye')
    os.remove(os.path.join(e.jobdir, 'AmiBackup.log'))
    run('2027-01-09 01:00:00'); run('2027-01-10 01:00:00')
    log = open(os.path.join(e.jobdir, 'AmiBackup.log')).read()
    assert log.count(div) == 2 and all(x.startswith('Script before') for x in log.split(div + '\n')[1:]), log

def t_titlebar():
    e = Env('titlebar'); fill_tree(e.src, random.Random(5), 10)
    log = os.path.join(e.root, 'bar'); env = {'AMIBACKUP_BARLOG': log}
    e.job(); e.run(e.name, 'FULL', env=env)
    assert not os.path.exists(log)                          # only when asked for
    e.job(TitleBar='Yes', ScriptAfter='exit 5')
    for kind in ('FULL', 'INCREMENTAL'):
        e.later(days=1); e.run(e.name, kind, env=env)
        l = open(log).read().splitlines(); os.remove(log)
        assert l[0] == 'begin 0' and l[-1] == 'end 0' and l.count('end 0') == 1 and any(x.startswith('show') for x in l), l
    e.job(TitleBar='Yes', ScriptBefore='exit 10')           # cancelled: it goes away too
    e.run(e.name, 'FULL', env=env, ok=(10,))
    assert open(log).read().splitlines()[-1] == 'end 0'

def t_scheduler_window():
    """the scheduler's window, through the host stand-in: Stop job, Pause/Resume, Kill"""
    e = Env('schedwin'); rng = random.Random(22)
    fill_tree(e.src, rng, 8)
    ctl = os.path.join(e.root, 'ctl')
    log = os.path.join(e.root, 'script.log')
    sched = dict(Schedule='Yes', Time='03:00', CatchUp='Yes')
    env = {'AMIBACKUP_SCHED_CTL': ctl}
    # Stop job from the window: the before script presses it, the after script (always) kills the scheduler
    e.job(ScriptBefore='echo cancel > %s' % ctl,
          ScriptAfter='echo after %%r >> %s; echo quit > %s' % (log, ctl), ScriptAfterAlways='Yes', **sched)
    rc, out = e.run('SCHEDULER', env=env)
    assert open(log).read().split() == ['after', 'STOPPED'], out
    st = open(ctl + '.status').read().split('\n')
    assert 'job Test' in st and 'close -' in st, st
    assert not catalogs(e) and 'stopped from the scheduler window' in out, out
    # Pause, then Resume a second later: the backup waits and then completes
    os.remove(log); os.remove(ctl + '.status')
    e.later(days=1)
    e.job(ScriptBefore='echo pause > %s; (sleep 1; echo resume > %s) &' % (ctl, ctl),
          ScriptAfter='echo after %%r >> %s; echo quit > %s' % (log, ctl), **sched)
    t0 = time.time()
    rc, out = e.run('SCHEDULER', env=env)
    assert open(log).read().split() == ['after', 'OK'], out
    st = open(ctl + '.status').read().split('\n')
    assert 'paused -' in st and 'resumed -' in st and time.time() - t0 >= 1, st
    assert len(catalogs(e)) == 1

TESTS = [v for k, v in sorted(globals().items()) if k.startswith('t_')]

def main():
    sel = sys.argv[sys.argv.index('-k') + 1] if '-k' in sys.argv else ''
    probe = os.path.join(WORK, 'probe')
    open(probe, 'w').close()
    try:
        os.setxattr(probe, 'user.test', b'1')
    except OSError:
        print('The work directory %s has no user extended attributes; set AMIBACKUP_TEST_WORK' % WORK)
        sys.exit(2)
    fails = 0
    for t in TESTS:
        if sel not in t.__name__: continue
        try:
            t()
            print('%-28s OK' % t.__name__)
        except Exception as ex:
            fails += 1
            print('%-28s FAIL %s' % (t.__name__, ex))
    print('%d failure(s)' % fails)
    if not fails and 'AMIBACKUP_TEST_WORK' not in os.environ:
        shutil.rmtree(WORK, ignore_errors=True)
    sys.exit(1 if fails else 0)

if __name__ == '__main__':
    main()

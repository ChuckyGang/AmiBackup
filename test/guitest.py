#!/usr/bin/env python3
"""Linux window test, headless: the window must do what the CLI does.

Drives host/amibackup-gui through its script interface (no display needed),
with two "volumes" A and B (AMIBACKUP_ROOTS):

  run 1  edit the job; in the selection tree tick volume A, untick A/Skip,
         tick A/junk.bak (grey: the job's pattern skips #?.bak), tick
         B/Music; set "keep 3 sets"; save; full backup
  run 2  (after a change) incremental; restore the newest backup,
         unticking A/Docs in the restore tree, into a drawer made with
         "New drawer..." in the directory picker (third root Z)

  run 3  Stop during a restore, View log
  run 4  restore on an installation without jobs (disaster recovery)
  run 5  a wrong clock: the backup is only made after a question
  run 6  import backups made elsewhere, with a job of that name here

then checks the job file, the backups (independent format reader) and the
restored files.

  python3 test/guitest.py            (SHOTS=<dir> keeps screenshots)"""
import os, sys, shutil, subprocess, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import abformat

GUI = os.path.join(HERE, '..', 'host', 'amibackup-gui')

# host key codes (host/gui/hg_int.h) and gadget ids (src/gui.c, src/seltree.c)
LEFT, RIGHT, UP, DOWN = 257, 258, 261, 262
SPACE = 'key 32'
MAIN_EDIT, MAIN_FULL, MAIN_INCR, MAIN_RESTORE = 3, 5, 6, 7
ED_SELECT, ED_KEEP, ED_SAVE = 204, 221, 223
TREE_DONE = 406
RS_FILES, RS_TO, RS_TOPICK, RS_RESTORE, RS_STOP, RS_CLOSE = 301, 303, 304, 307, 308, 309
RS_OTHER, FIND_LIST, FIND_OPEN = 310, 311, 312
PICK_PATH = 407
MAIN_IMPORT = 18
NAME_FIELD = 450

def files_under(root):
    out = {}
    for d, _, fs in os.walk(root):
        for f in fs:
            out[f] = open(os.path.join(d, f), 'rb').read()
    return out

def main():
    work = tempfile.mkdtemp(prefix='abgui_', dir=os.environ.get('AMIBACKUP_TEST_WORK'))
    shots = os.environ.get('SHOTS')
    A, B, Z, dest, jobs = (os.path.join(work, n) for n in ('A', 'B', 'Z', 'dest', 'jobs'))
    out = os.path.join(Z, 'out')
    for d in (dest, jobs, Z):
        os.makedirs(d)
    os.makedirs(os.path.join(A, 'Docs', 'Old'))
    os.makedirs(os.path.join(A, 'Skip'))
    os.makedirs(os.path.join(B, 'Music'))
    os.makedirs(os.path.join(B, 'Other'))
    open(os.path.join(A, 'Docs', 'letter.txt'), 'w').write('Dear reader\n' * 50)
    open(os.path.join(A, 'Docs', 'Old', 'note.txt'), 'w').write('old\n')
    open(os.path.join(A, 'Skip', 'big.bin'), 'wb').write(os.urandom(70000))
    open(os.path.join(A, 'junk.bak'), 'w').write('keep me anyway\n')
    open(os.path.join(A, 'top.txt'), 'w').write('top\n')
    open(os.path.join(B, 'Music', 'song.mod'), 'wb').write(b'M.K.' * 500)
    open(os.path.join(B, 'Other', 'no.txt'), 'w').write('not this\n')
    open(os.path.join(jobs, 'Work.job'), 'w').write(
        'Name=Work\nDestination=%s\nExcludePattern=#?.bak\nCompression=TEST\nKeepFull=4\n' % dest)

    def shot(name):
        return ['shot ' + os.path.join(shots, name + '.ppm')] if shots else []
    def key(k, n=1):
        return ['key %d' % k] * n

    # tree rows at the start: A, B.  Open A: A, Docs, Skip, junk.bak, top.txt
    p1 = shot('main') + ['gadid %d' % MAIN_EDIT] + shot('editor_before')
    p1 += ['gadid %d' % ED_SELECT] + shot('tree_start')
    p1 += [SPACE] + key(RIGHT)                     # tick A, open it
    p1 += key(DOWN, 2) + [SPACE]                   # Skip: untick
    p1 += key(DOWN) + [SPACE]                      # junk.bak: keep despite the pattern
    p1 += key(DOWN, 2) + key(RIGHT)                # B, open: B, Music, Other
    p1 += key(DOWN) + [SPACE]                      # Music: tick
    p1 += shot('tree_done') + ['gadid %d' % TREE_DONE] + shot('editor_after')
    p1 += ['set %d 3' % ED_KEEP, 'gadid %d' % ED_SAVE]
    p1 += ['gadid %d' % MAIN_FULL] + shot('after_full') + ['quit', '']

    # restore tree: roots A and B/Music.  Open A: A, Docs, junk.bak, top.txt
    p2 = ['gadid %d' % MAIN_INCR] + shot('after_incr')
    p2 += ['gadid %d' % MAIN_RESTORE] + shot('restore')
    p2 += ['gadid %d' % RS_FILES] + key(RIGHT) + key(DOWN) + [SPACE] + shot('restore_tree')
    p2 += ['gadid %d' % TREE_DONE]
    # picker rows: A, B, Z -> Z, New drawer "out", OK
    p2 += ['gadid %d' % RS_TOPICK] + key(DOWN, 2) + ['gad New drawer...'] + shot('newdrawer')
    p2 += ['set %d out' % NAME_FIELD] + shot('picker') + ['gad OK']
    p2 += ['gadid %d' % RS_RESTORE, 'gad OK'] + shot('after_restore')
    p2 += ['gadid %d' % RS_CLOSE, 'quit', '']

    script = os.path.join(work, 'gui.script')
    env = dict(os.environ, AMIBACKUP_GUI_HEADLESS='1', AMIBACKUP_GUI_SCRIPT=script,
               AMIBACKUP_JOBS=jobs, AMIBACKUP_ROOTS=A + ';' + B + ';' + Z)
    fails = 0

    open(script, 'w').write('\n'.join(p1))
    r = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        print('FAIL first run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1
    job = open(os.path.join(jobs, 'Work.job')).read()
    want = ['Source=' + A, 'Source=' + os.path.join(B, 'Music'), 'Exclude=' + os.path.join(A, 'Skip'),
            'Include=' + os.path.join(A, 'junk.bak'), 'KeepFull=3']
    missing = [w for w in want if w not in job.splitlines()]
    if missing or job.count('Source=') != 2 or job.count('clude=') != 2:
        print('FAIL job file, missing %s:\n%s' % (missing, job)); fails += 1

    open(os.path.join(A, 'top.txt'), 'w').write('top, changed\n')
    os.utime(os.path.join(A, 'top.txt'), (1900000000, 1900000000))
    open(script, 'w').write('\n'.join(p2))
    r = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        print('FAIL second run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1

    # run 3: Stop in the restore window while a restore runs ("async": the
    # script goes on while the program works)
    out3 = os.path.join(Z, 'out3')
    p3 = ['gadid 15', 'expect Incremental backup of Work'] + shot('viewlog') + ['gadid 17',
          'gadid %d' % MAIN_RESTORE, 'set %d %s' % (RS_TO, out3),
          'async', 'gadid %d' % RS_RESTORE, 'gadid %d' % RS_STOP, 'sync',
          'expect Stopped'] + shot('stopped') + ['gad OK', 'gadid %d' % RS_CLOSE, 'quit', '']
    open(script, 'w').write('\n'.join(p3))
    r = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        print('FAIL stop run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1

    # run 4: disaster recovery, an installation without jobs.  Picking a
    # directory without backups says so and asks again; then the disk
    # (two jobs on it, two levels down): choose the second one (Work)
    disk, jobs2, out4, out5 = (os.path.join(work, n) for n in ('disk', 'jobs2', 'out4', 'out5'))
    os.makedirs(jobs2)
    shutil.copytree(dest, os.path.join(disk, 'AmiBackup'))
    shutil.copytree(os.path.join(dest, 'Work'), os.path.join(disk, 'AmiBackup', 'Boot'))
    p4 = ['gadid %d' % MAIN_RESTORE, 'expect no job here yet'] + shot('nojob') + ['gad Find backup...',
          'set %d %s' % (PICK_PATH, B)] + shot('find') + ['gad OK', 'expect No backups found', 'gad OK',
          'set %d %s' % (PICK_PATH, disk), 'gad OK',
          'expect Backups found', 'expect ' + os.path.join(disk, 'AmiBackup', 'Boot')] + shot('found')
    p4 += ['lvrow %d 1' % FIND_LIST, 'gadid %d' % FIND_OPEN, 'expect Restore from Work'] + shot('found_restore')
    p4 += ['set %d %s' % (RS_TO, out4), 'gadid %d' % RS_RESTORE, 'gad OK']
    # a single job directory opens at once
    p4 += ['gadid %d' % RS_OTHER, 'set %d %s' % (PICK_PATH, os.path.join(disk, 'AmiBackup', 'Boot')), 'gad OK',
           'expect Restore from Boot', 'set %d %s' % (RS_TO, out5), 'gadid %d' % RS_RESTORE, 'gad OK',
           'gadid %d' % RS_CLOSE, 'quit', '']
    open(script, 'w').write('\n'.join(p4))
    r = subprocess.run([GUI], env=dict(env, AMIBACKUP_JOBS=jobs2), capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        print('FAIL recovery run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1
    want4 = {'junk.bak', 'top.txt', 'song.mod', 'letter.txt', 'note.txt'}
    for o in (out4, out5):
        have = files_under(o) if os.path.isdir(o) else {}
        if set(have) != want4 or have.get('top.txt') != b'top, changed\n':
            print('FAIL recovery into %s: %s' % (o, sorted(have))); fails += 1
    if os.listdir(jobs2):
        print('FAIL recovery made a job: %s' % os.listdir(jobs2)); fails += 1

    # run 6: import the copy of Work next to the Work that is here
    p6 = ['gadid %d' % MAIN_IMPORT, 'set %d %s' % (PICK_PATH, disk), 'gad OK'] + ['lvrow %d 1' % FIND_LIST,
          'gadid %d' % FIND_OPEN, 'expect in the job list as Work 2'] + shot('import') + ['gad OK',
          'expect Work 2'] + shot('imported') + ['gadid %d' % MAIN_RESTORE, 'expect Restore from Work 2',
          'gadid %d' % RS_CLOSE, 'gadid %d' % MAIN_IMPORT, 'set %d %s' % (PICK_PATH, os.path.join(disk, 'AmiBackup', 'Work')),
          'gad OK', 'expect already in the job list', 'gad OK', 'quit', '']
    open(script, 'w').write('\n'.join(p6))
    r = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        print('FAIL import run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1
    if sorted(os.listdir(jobs)) != ['Work 2.job', 'Work.job']:
        print('FAIL import jobs: %s' % os.listdir(jobs)); fails += 1

    # run 5: clock not set, and behind the last backup: asked, Cancel makes none
    for now, text in (('1978-01-01 00:01:00', 'clock is not set'), ('2026-01-02 03:00:00', 'but the last')):
        open(script, 'w').write('\n'.join(['gadid %d' % MAIN_INCR, 'expect ' + text] + shot('clock' + now[:4]) +
                                          ['gad Cancel', 'quit', '']))
        r = subprocess.run([GUI], env=dict(env, AMIBACKUP_NOW=now), capture_output=True, text=True, timeout=300)
        if r.returncode != 0:
            print('FAIL clock run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1

    jobdir = os.path.join(dest, 'Work')
    try:
        baks = abformat.check_jobdir(jobdir)
        if len(baks) != 2:
            print('FAIL expected 2 backups, have %s' % sorted(baks)); fails += 1
        full = [v for v in baks.values() if v[0]['type'] == 'F'][0][1]
        names = sorted(p for (_, p) in full)
        expect = sorted(['Docs', 'Docs/Old', 'Docs/Old/note.txt', 'Docs/letter.txt', 'junk.bak', 'top.txt', 'song.mod'])
        if names != expect:
            print('FAIL full backup holds %s, expected %s' % (names, expect)); fails += 1
    except Exception as e:
        print('FAIL format check: %r' % e); fails += 1

    got = files_under(out) if os.path.isdir(out) else {}
    expect = {'junk.bak': b'keep me anyway\n', 'top.txt': b'top, changed\n', 'song.mod': b'M.K.' * 500}
    if got != expect:
        print('FAIL restored %s, expected %s' % (sorted(got), sorted(expect))); fails += 1

    print('guitest: %s' % ('OK   tree: tick volume, untick dir, keep filtered file, second volume; '
                           'full, incremental, restore tree, picker + new drawer, Stop, View log, recovery without a job, clock warning, import' if not fails else '%d failure(s)' % fails))
    if not fails:
        shutil.rmtree(work)
    else:
        print('work dir kept:', work)
    sys.exit(1 if fails else 0)

if __name__ == '__main__':
    main()

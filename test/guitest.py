#!/usr/bin/env python3
"""Linux window test, headless: the window must do what the CLI does.

Drives host/amibackup-gui through its script interface (no display needed):
  - edits the job (compression off, keep 3 sets) and saves it,
  - runs a full backup, changes a file, runs an incremental,
  - marks a directory "exclude" in the restore browser and restores the
    newest backup to a directory,
then checks the job file, the backups (with the independent format
reader) and the restored tree.

  python3 test/guitest.py            (SHOTS=<dir> keeps screenshots)"""
import os, sys, shutil, subprocess, filecmp, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import abformat

GUI = os.path.join(HERE, '..', 'host', 'amibackup-gui')

def same_tree(a, b):
    c = filecmp.dircmp(a, b)
    if c.left_only or c.right_only or c.diff_files or c.funny_files:
        return False
    return all(same_tree(os.path.join(a, d), os.path.join(b, d)) for d in c.common_dirs)

def main():
    work = tempfile.mkdtemp(prefix='abgui_', dir=os.environ.get('AMIBACKUP_TEST_WORK'))
    shots = os.environ.get('SHOTS')
    src, dest, jobs, out = (os.path.join(work, n) for n in ('src', 'dest', 'jobs', 'out'))
    for d in (src, dest, jobs):
        os.makedirs(d)
    os.makedirs(os.path.join(src, 'Docs', 'Old'))
    os.makedirs(os.path.join(src, 'Skip'))
    open(os.path.join(src, 'Docs', 'letter.txt'), 'w').write('Dear reader\n' * 50)
    open(os.path.join(src, 'Docs', 'Old', 'note.txt'), 'w').write('old\n')
    open(os.path.join(src, 'Skip', 'big.bin'), 'wb').write(os.urandom(70000))
    open(os.path.join(src, 'top.txt'), 'w').write('top\n')
    open(os.path.join(jobs, 'Work.job'), 'w').write(
        'Name=Work\nDestination=%s\nSource=%s\nCompression=TEST\nKeepFull=4\n' % (dest, src))

    def shot(name):
        return ['shot ' + os.path.join(shots, name + '.ppm')] if shots else []

    # main: 1 jobs, 3 Edit, 5 Full, 6 Incremental, 7 Restore
    # editor: 209 compression cycle, 223 keep, 234 Save
    # restore: 300 backups, 301 Files, 302 target, 303 directory, 307 Restore
    # browser: 101 list, 103 Open, 105 Exclude, 109 Done
    # run 1: edit the job, full backup
    p1 = shot('main')
    p1 += ['gadid 3'] + shot('editor')
    p1 += ['set 223 3', 'gadid 209', 'gadid 234']          # compression TEST -> next (None)
    p1 += ['gadid 5'] + shot('after_full') + ['quit', '']
    # run 2 (after a change): incremental, then restore without Skip/
    # browser entries are sorted directories first: Docs, Skip, top.txt
    p2 = ['gadid 6'] + shot('after_incr')
    p2 += ['gadid 7'] + shot('restore')
    p2 += ['gadid 301'] + shot('browser')
    p2 += ['lvrow 101 1', 'gadid 105'] + shot('browser_marked') + ['gadid 109']
    p2 += ['set 303 ' + out, 'gadid 307', 'gad OK'] + shot('after_restore')
    p2 += ['gadid 308', 'quit', '']
    script = os.path.join(work, 'gui.script')
    env = dict(os.environ, AMIBACKUP_GUI_HEADLESS='1', AMIBACKUP_GUI_SCRIPT=script, AMIBACKUP_JOBS=jobs)
    open(script, 'w').write('\n'.join(p1))
    r = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=300)
    fails = 0
    if r.returncode != 0:
        print('FAIL first run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1
    job = open(os.path.join(jobs, 'Work.job')).read()
    if 'KeepFull=3' not in job or 'Compression=TEST' in job:
        print('FAIL job not saved as edited:\n' + job); fails += 1

    open(os.path.join(src, 'top.txt'), 'w').write('top, changed\n')
    os.utime(os.path.join(src, 'top.txt'), (1900000000, 1900000000))
    open(script, 'w').write('\n'.join(p2))
    r = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        print('FAIL second run rc %d\n%s' % (r.returncode, r.stdout[-1500:])); fails += 1

    jobdir = os.path.join(dest, 'Work')
    try:
        baks = abformat.check_jobdir(jobdir)
        if len(baks) != 2:
            print('FAIL expected 2 backups, have %s' % sorted(baks)); fails += 1
    except Exception as e:
        print('FAIL format check: %s' % e); fails += 1

    expect = os.path.join(work, 'expect')
    shutil.copytree(src, expect)
    shutil.rmtree(os.path.join(expect, 'Skip'))
    got = out
    if os.path.isdir(got) and not os.path.exists(os.path.join(got, 'top.txt')):
        subs = os.listdir(got)
        if len(subs) == 1: got = os.path.join(got, subs[0])
    if not os.path.isdir(got) or not same_tree(expect, got):
        print('FAIL restored tree differs from source minus Skip/'); fails += 1
        subprocess.run(['ls', '-lR', out])

    print('guitest: %s' % ('OK   edit, full, incremental, browser exclude, restore' if not fails else '%d failure(s)' % fails))
    if not fails:
        shutil.rmtree(work)
    else:
        print('work dir kept:', work)
    sys.exit(1 if fails else 0)

if __name__ == '__main__':
    main()

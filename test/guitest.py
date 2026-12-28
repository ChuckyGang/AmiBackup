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
  run 7  the job editor resized, and on a small screen: settings typed
         before a resize or on another page are saved
  run 8  the main, restore and log windows resized, also while a backup and
         a restore run, and on small screens
  run 10 an exact restore: Cancel at the warning changes nothing, then for real
  run 11 Prune...: tick backups, those built on them follow; Mark old sets
  run 12 no XPK installed: the compression gadget says what is needed
  run 13 Delete log...
  run 9  the selection tree, the directory picker and "Backups found"
         resized, also on small screens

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
ED_SELECT, ED_KEEP, ED_CATCHUP, ED_SAVE, ED_AFTER, ED_PAGE = 204, 221, 222, 223, 226, 228
TREE_DONE = 406
RS_FILES, RS_TO, RS_TOPICK, RS_RESTORE, RS_STOP, RS_CLOSE = 301, 303, 304, 307, 308, 309
RS_OW = 305
ED_XPK = 207
RS_TARGET, RS_CHECK = 302, 306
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
    p2 += ['gadid %d' % MAIN_RESTORE, 'expect XPK TEST'] + shot('restore')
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

    # run 7: resize the job editor (one page, pages, one page); a small screen
    jobs7 = os.path.join(work, 'jobs7')
    os.makedirs(jobs7)
    for screen, resize in (('1024x768', True), ('640x256', False), ('640x200', False)):
        open(os.path.join(jobs7, 'Ed.job'), 'w').write('Name=Ed\nDestination=%s\nSource=%s\nKeepFull=4\n' % (dest, A))
        sn = 'ed_' + screen
        p7 = ['lvrow 1 0', 'gadid %d' % MAIN_EDIT] + shot(sn)
        if resize:
            p7 += ['set %d 9' % ED_KEEP, 'gadid %d' % ED_CATCHUP, 'gadid 229', 'set %d after.script' % ED_AFTER,
                   'size 1000 700'] + shot(sn + '_big') + ['size 300 100'] + shot(sn + '_small')
            for n in range(3):
                p7 += ['gadid %d' % ED_PAGE] + shot(sn + '_page%d' % (n + 2))
            p7 += ['size 900 500'] + shot(sn + '_again')
        else:
            p7 += ['gadid %d' % ED_PAGE, 'gadid 229'] + shot(sn + '_page2') + ['gadid %d' % ED_PAGE, 'set %d 9' % ED_KEEP,
                   'gadid %d' % ED_CATCHUP] + shot(sn + '_page3') + ['gadid %d' % ED_PAGE,
                   'set %d after.script' % ED_AFTER] + shot(sn + '_page4')
        p7 += ['gadid %d' % ED_SAVE, 'quit', '']
        open(script, 'w').write('\n'.join(p7))
        r = subprocess.run([GUI], env=dict(env, AMIBACKUP_JOBS=jobs7, AMIBACKUP_GUI_SIZE=screen),
                           capture_output=True, text=True, timeout=300)
        got = open(os.path.join(jobs7, 'Ed.job')).read().splitlines()
        missing = [x for x in ('Name=Ed', 'Destination=' + dest, 'Source=' + A, 'KeepFull=9', 'CatchUp=No',
                               'ScriptAfter=after.script', 'TitleBar=Yes') if x not in got]
        if r.returncode != 0 or missing:
            print('FAIL editor %s rc %d, missing %s in %s\n%s' % (screen, r.returncode, missing, got, r.stdout[-1500:])); fails += 1

    # run 8: the other windows; its own copy of the backups
    for screen, small in (('1024x768', False), ('640x256', True), ('640x200', True)):
        dest8, jobs8, out8 = (os.path.join(work, n + screen) for n in ('dest8', 'jobs8', 'out8'))
        shutil.copytree(dest, dest8)
        os.makedirs(jobs8)
        open(os.path.join(jobs8, 'Work.job'), 'w').write('Name=Work\nDestination=%s\nSource=%s\nKeepFull=4\n' % (dest8, A))
        sn = 'win_' + screen
        def sizes(name):
            return shot(sn + '_' + name) + ([] if small else ['size 1000 740'] + shot(sn + '_' + name + '_big') +
                                            ['size 200 100'] + shot(sn + '_' + name + '_small'))
        p8 = sizes('main') + ['async', 'gadid %d' % MAIN_FULL, 'size 640 500', 'size 700 400', 'sync',
                              'expect Full backup of Work'] + shot(sn + '_backup')
        p8 += ['gadid 15', 'expect Full backup of Work'] + sizes('log') + ['expect Full backup of Work', 'gadid 17']
        p8 += ['gadid %d' % MAIN_RESTORE, 'set %d %s' % (RS_TO, out8)] + sizes('restore')
        p8 += ['async', 'gadid %d' % RS_RESTORE, 'size 700 500', 'size 630 300', 'sync', 'gad OK'] + shot(sn + '_restored')
        p8 += ['gadid %d' % RS_CLOSE, 'quit', '']
        open(script, 'w').write('\n'.join(p8))
        r = subprocess.run([GUI], env=dict(env, AMIBACKUP_JOBS=jobs8, AMIBACKUP_GUI_SIZE=screen),
                           capture_output=True, text=True, timeout=300)
        have = files_under(out8) if os.path.isdir(out8) else {}
        want8 = files_under(A)
        if r.returncode != 0 or have != want8:
            print('FAIL windows %s rc %d, restored %s, expected %s\n%s%s' % (screen, r.returncode, sorted(have), sorted(want8),
                                                                       r.stdout[-1500:], r.stderr[-3000:])); fails += 1

    # run 9: the tree and the directory picker, "Backups found"
    many = os.path.join(A, 'Many')
    os.makedirs(many)
    for n in range(60):
        os.makedirs(os.path.join(many, 'dir%02d' % n))
    for screen, small in (('1024x768', False), ('640x256', True), ('640x200', True)):
        jobs9, out9 = (os.path.join(work, n + screen) for n in ('jobs9', 'out9'))
        os.makedirs(jobs9)
        open(os.path.join(jobs9, 'Ed.job'), 'w').write('Name=Ed\nDestination=%s\nSource=%s\nKeepFull=4\n' % (dest, os.path.join(many, 'dir40')))
        sn = 'tree_' + screen
        def sizes(name):
            return shot(sn + '_' + name) + ([] if small else ['size 1000 740'] + shot(sn + '_' + name + '_big') +
                                            ['size 200 100'] + shot(sn + '_' + name + '_small'))
        # tree: volume A is open to Many/dir40; from the top down to Many (A, Docs, Many), then dir00: tick
        p9 = ['gadid %d' % MAIN_EDIT, 'gadid %d' % ED_SELECT] + key(DOWN) + sizes('job') + key(DOWN) + key(DOWN) + [SPACE]
        p9 += shot(sn + '_ticked') + ['gadid %d' % TREE_DONE]
        # picker: text typed in the field survives a resize
        p9 += ['gadid 202', 'set %d %s' % (PICK_PATH, B)] + sizes('pick') + ['gad OK', 'gadid %d' % ED_SAVE, 'expect to back up changed', 'gad OK']
        # the second backup found (Work), chosen before a resize
        p9 += ['gadid %d' % MAIN_IMPORT, 'set %d %s' % (PICK_PATH, disk), 'gad OK', 'expect Backups found', 'lvrow %d 1' % FIND_LIST]
        p9 += sizes('found') + ['gadid %d' % FIND_OPEN, 'expect in the job list as Work', 'gad OK', 'quit', '']
        open(script, 'w').write('\n'.join(p9))
        r = subprocess.run([GUI], env=dict(env, AMIBACKUP_JOBS=jobs9, AMIBACKUP_GUI_SIZE=screen),
                           capture_output=True, text=True, timeout=300)
        got = open(os.path.join(jobs9, 'Ed.job')).read().splitlines()
        want9 = ['Destination=' + B, 'Source=' + os.path.join(many, 'dir40'), 'Source=' + os.path.join(many, 'dir00')]
        missing = [x for x in want9 if x not in got]
        if r.returncode != 0 or missing or sorted(os.listdir(jobs9)) != ['Ed.job', 'Work.job']:
            print('FAIL trees %s rc %d, missing %s in %s, jobs %s\n%s%s' % (screen, r.returncode, missing, got, os.listdir(jobs9),
                                                                         r.stdout[-1500:], r.stderr[-3000:])); fails += 1
    shutil.rmtree(many)

    # run 10: exact copy into the original places
    S, dest10, jobs10 = (os.path.join(work, n) for n in ('S', 'dest10', 'jobs10'))
    for d in (S, jobs10): os.makedirs(d)
    open(os.path.join(S, 'one'), 'w').write('one')
    open(os.path.join(jobs10, 'Sys.job'), 'w').write('Name=Sys\nDestination=%s\nSource=%s\n' % (dest10, S))
    env10 = dict(env, AMIBACKUP_JOBS=jobs10, AMIBACKUP_SYS=S)
    for screen in ('1024x768', '640x200'):
        for answer, left in (('Cancel', ['new', 'one']), ('Cancel 2', ['new', 'one']), ('Restore and delete', ['one'])):
            p10 = ['gadid %d' % MAIN_FULL]
            if answer != 'Cancel': p10 = []
            open(script, 'w').write('\n'.join(p10 + ['quit', '']))
            if p10: subprocess.run([GUI], env=env10, capture_output=True, text=True, timeout=300)
            open(os.path.join(S, 'new'), 'w').write('new')
            p10 = ['gadid %d' % MAIN_RESTORE, 'gadid %d' % RS_TARGET] + ['gadid %d' % RS_OW] * 3 + shot('exact_' + screen)
            p10 += ['gadid %d' % RS_RESTORE, 'expect 1 files and 0 directories'] + shot('exact_ask_' + screen)
            p10 += ['gad ' + ('Cancel' if answer == 'Cancel' else 'Restore and delete')]
            if answer != 'Cancel':
                p10 += ['expect Close ALL programs'] + shot('exact_sys_' + screen)
                p10 += ['gad ' + ('Cancel' if answer == 'Cancel 2' else 'All is closed, restore')]
            if answer == 'Restore and delete': p10 += ['expect reset the Amiga now'] + shot('exact_done_' + screen) + ['gad OK']
            p10 += ['gadid %d' % RS_CLOSE, 'quit', '']
            open(script, 'w').write('\n'.join(p10))
            r = subprocess.run([GUI], env=dict(env10, AMIBACKUP_GUI_SIZE=screen), capture_output=True, text=True, timeout=300)
            if r.returncode != 0 or sorted(os.listdir(S)) != left:
                print('FAIL exact %s %s rc %d, left %s\n%s' % (screen, answer, r.returncode, os.listdir(S), r.stdout[-1500:])); fails += 1

    # run 11: Prune...: F I I F I made with the command line
    P, dest11, jobs11 = (os.path.join(work, n) for n in ('P', 'dest11', 'jobs11'))
    for d in (P, jobs11): os.makedirs(d)
    open(os.path.join(P, 'one'), 'w').write('one')
    open(os.path.join(jobs11, 'Pr.job'), 'w').write('Name=Pr\nDestination=%s\nSource=%s\nKeepFull=0\n' % (dest11, P))
    env11 = dict(env, AMIBACKUP_JOBS=jobs11)
    for n, k in enumerate(('FULL', 'INCREMENTAL', 'INCREMENTAL', 'FULL', 'INCREMENTAL')):
        subprocess.run([os.path.join(HERE, '..', 'host', 'amibackup'), 'Pr', k], capture_output=True,
                       env=dict(env11, AMIBACKUP_NOW='2026-12-%02d 03:00:00' % (n + 1)))
    open(os.path.join(jobs11, 'Pr.job'), 'a').write('KeepFull=1\n')
    def stamps():
        d = os.path.join(dest11, 'Pr')
        return sorted(f[6:8] for f in os.listdir(d) if f.endswith('.cat'))
    PRUNE, PLIST, POLD, PDEL, PCLOSE = 9, 314, 315, 316, 317
    for screen, steps, left in (
        # rows: 05 I, 04 F, 03 I, 02 I, 01 F.  Tick 01 (takes 02, 03), untick 02 (frees 01), Cancel
        ('1024x768', ['lvrow %d 4' % PLIST, 'expect [x] 2026-12-03', 'expect [x] 2026-12-01', 'expect [ ] 2026-12-04', 'lvrow %d 3' % PLIST,
                      'expect [x] 2026-12-03', 'expect [ ] 2026-12-02', 'expect [ ] 2026-12-01'] + shot('prune') +
                     ['size 1000 700'] + shot('prune_big') + ['size 200 100'] + shot('prune_small') + ['size 700 300',
                      'gadid %d' % PDEL, 'expect Delete 1 backup'] + shot('prune_ask') + ['gad Cancel'], ['01', '02', '03', '04', '05']),
        ('640x200', ['lvrow %d 2' % PLIST] + shot('prune_640') + ['gadid %d' % PDEL, 'gad Delete', 'expect [ ] 2026-12-02'], ['01', '02', '04', '05']),
        ('640x256', ['gadid %d' % POLD, 'expect [x] 2026-12-01', 'expect [ ] 2026-12-04', 'gadid %d' % PDEL, 'gad Delete'], ['04', '05']),
        ('640x256', ['lvrow %d 1' % PLIST, 'gadid %d' % PDEL, 'expect Nothing will be left', 'gad Delete'], [])):
        p11 = ['gadid %d' % PRUNE] + steps + (['gadid %d' % PCLOSE] if left else []) + ['quit', '']
        open(script, 'w').write('\n'.join(p11))
        r = subprocess.run([GUI], env=dict(env11, AMIBACKUP_GUI_SIZE=screen), capture_output=True, text=True, timeout=300)
        if r.returncode != 0 or stamps() != left:
            print('FAIL prune %s rc %d, left %s, expected %s\n%s%s' % (screen, r.returncode, stamps(), left, r.stdout[-1500:], r.stderr[-1500:])); fails += 1

    # run 13: Delete log... in the log window; the backups stay
    dest13, jobs13 = os.path.join(work, 'dest13'), os.path.join(work, 'jobs13')
    shutil.copytree(dest, dest13); os.makedirs(jobs13)
    open(os.path.join(jobs13, 'Work.job'), 'w').write('Name=Work\nDestination=%s\nSource=%s\n' % (dest13, A))
    log13 = os.path.join(dest13, 'Work', 'AmiBackup.log')
    for screen, gad in (('640x200', 'Cancel'), ('1024x768', 'Delete')):
        p13 = ['gadid 15'] + shot('log_del_' + screen) + ['gadid 318', 'expect the backups are not touched', 'gad ' + gad]
        p13 += ['gadid 17'] if gad == 'Cancel' else ['gadid 15', 'expect no log', 'gad OK']
        open(script, 'w').write('\n'.join(p13 + ['quit', '']))
        r = subprocess.run([GUI], env=dict(env, AMIBACKUP_JOBS=jobs13, AMIBACKUP_GUI_SIZE=screen), capture_output=True, text=True, timeout=300)
        if r.returncode != 0 or os.path.exists(log13) != (gad == 'Cancel') or len(abformat.check_jobdir(os.path.dirname(log13))) != 2:
            print('FAIL delete log %s rc %d\n%s' % (gad, r.returncode, r.stdout[-1500:])); fails += 1

    # run 12: compression without XPK: says what is needed; a method that is missing stays in the job
    jobs12 = os.path.join(work, 'jobs12')
    os.makedirs(jobs12)
    for screen, method, steps in (('1024x768', '', ['gadid %d' % ED_XPK]), ('1024x768', 'NUKE', []), ('640x200', '', ['gadid %d' % ED_PAGE, 'gadid %d' % ED_XPK])):
        open(os.path.join(jobs12, 'X.job'), 'w').write('Name=X\nDestination=%s\nSource=%s\nCompression=%s\n' % (dest, A, method))
        p12 = ['gadid %d' % MAIN_EDIT] + shot('xpk_%s%s' % (screen, method)) + steps
        if steps: p12 += ['expect needs XPK'] + shot('xpk_ask_' + screen) + ['gad OK']
        open(script, 'w').write('\n'.join(p12 + ['gadid %d' % ED_SAVE, 'quit', '']))
        r = subprocess.run([GUI], env=dict(env, AMIBACKUP_JOBS=jobs12, AMIBACKUP_GUI_SIZE=screen, AMIBACKUP_NOXPK='1'), capture_output=True, text=True, timeout=300)
        got = [l for l in open(os.path.join(jobs12, 'X.job')).read().splitlines() if l.startswith('Compression=')]
        if r.returncode != 0 or (got or ['Compression='])[0] != 'Compression=' + method:
            print('FAIL xpk %s %s rc %d, %s\n%s' % (screen, method, r.returncode, got, r.stdout[-1500:])); fails += 1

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
                           'full, incremental, restore tree, picker + new drawer, Stop, View log, recovery without a job, clock warning, import, all windows resized + small screens' if not fails else '%d failure(s)' % fails))
    if not fails:
        shutil.rmtree(work)
    else:
        print('work dir kept:', work)
    sys.exit(1 if fails else 0)

if __name__ == '__main__':
    main()

# AmiBackup

> *"Vibecoded software might be argued with, but this is an experiment in
> what AI-assisted development can produce when given a clear goal and a
> demanding user."*

**Director:** John Hertell — chucky(at)thegang.nu
**Code:** Claude Code (Anthropic)

---

File backups for the Amiga, full and incremental, to another drive. It
does not rely on Archive bits: AmiBackup keeps its own catalog of what it
saved, so it can show any backup and restore the files as they were on any
date. It also prunes old backups by itself and can run on a schedule.
AmigaOS 3.1 with a 68000 or better. There is a Linux build of the same
code, used by the tests and handy for reading backups on a PC.

**Early version.** It is tested on real Amigas and has passed every test
described below; among others a whole Workbench (11000 files) was restored
to a real Amiga and booted. Keep your current backups too, and try a
restore before you depend on it.

## Download

**[Latest build (prototype)](https://github.com/ChuckyGang/AmiBackup)**
contains the Amiga program with its icon (LHA), a native Linux command line
and the Linux window. Click **Releases** on that page, then
**Assets**, to see the files.

## What it does

* **Full and incremental backups.** A full backup saves everything. An
  incremental saves only what changed since the backup before it, which
  is found by comparing with the previous catalog (size, date, protection,
  comment), not by Archive bits. The log names what was deleted since the
  last backup. Optionally it also reads unchanged-looking
  files and compares checksums.
* **Restore from any date.** Every backup's catalog is a complete snapshot
  of the source at that moment. Pick a backup (or a date) and AmiBackup
  takes each file from whichever earlier backup holds it. Files deleted
  since then come back; files created later are left alone, unless you
  ask for an exact copy.
* **Exact restore, also of the system disk.** Makes a disk the same as the
  backup: replaces what differs and deletes what is not in the backup,
  after a warning with the number of files.
* **Everything a file has.** Restored files get back their protection
  bits (including h/s/p/a), comments, dates, soft and hard links, and
  owner on v39+ filesystems. Directory dates are restored too.
* **You see how far it is.** A progress bar, the present file, the number
  of files and MB written and skipped (unchanged, filtered out, or
  already there in a restore) and the speed. A full backup counts the
  files first; an incremental one goes by the number of files in the
  previous backup, so there the bar is an estimate. The log tells the time
  and the average speed.
* **Any filesystem.** It works at the file level through dos.library, so
  OFS, FFS, SFS, PFS3 and the rest all work. Each backup records the
  filesystem type, volume name and block size of its sources. You can
  restore to a different filesystem; names too long for old FFS (30
  characters) are reported before anything is written.
* **Choose what to save in one tree.** All mounted volumes, opened in
  place down to the files, each line with a check box: ticked, unticked,
  or partly ticked. Tick a volume, untick what you don't want inside it,
  tick a directory on another volume. Mouse or keys (cursor, Space,
  Return). You can also skip files by a list of name endings and
  AmigaDOS patterns (`.lha, .jpg, #?.(bak|tmp)`) and by size. What these filters
  skip is shown grey in the tree with the reason; ticking a grey entry
  keeps it anyway.
* **XPK compression.** Any installed XPK packer (NUKE, SQSH, …) is
  supported. Each 64 KB chunk is packed separately, so damage stays local.
  It needs `xpkmaster.library` and a packer (Aminet: `xpk_User`); the job
  editor tells if they are missing. Without them it simply stores the files
  unpacked.
  After each backup the log and the window tell how much space it saved.
* **Split archives.** Archive files are split at a size you choose, at
  most 2047 MB. No file is ever larger than any Amiga filesystem or
  handler can take.
* **Pruning by backup set.** A full backup and the incrementals built on
  it form a set. "Keep 4 full sets" deletes older sets, whole ones only,
  after the next successful full backup. **Prune...** shows all backups of
  a job to tick the ones to delete. Ticking one also ticks those built on
  it (the later ones of its set), since they cannot be restored without it.
  **Mark old sets** ticks what the "Keep" rule would delete.
* **Scheduler.** It runs each scheduled job at its time on the chosen
  days. It decides by itself whether the run is full or incremental (a
  full one every N days, or on a set weekday). It catches up after the
  machine was off and skips a job whose destination drive isn't there.
  It is a commodity: Exchange (or the hotkey Ctrl-Alt-B) shows a window
  with the running job, its progress and the next one, with **Pause**,
  **Stop job** and **Hide**; Exchange's Disable keeps new jobs from
  starting, Kill stops it.
* **A quiet sign that a backup runs.** Tick **Show in Workbench title bar**
  in a job and "Backup 43%" stands at the right end of the title bar while
  it runs, also for scheduled backups and those from the Shell. It opens no
  requester, does not become the active window and is gone afterwards.
* **Scripts before and after a job.** Any Shell command line, e.g.
  `Execute S:Mount-Backup %j`. A before script that fails (return code 10
  or more) cancels the backup. The after script runs when the backup
  completed, or also after a stopped or failed one if you tick that.
  `%j` is the job's name (in quotes), `%t` Full/Incremental, `%r` OK, WARN,
  ERROR or STOPPED. Their output goes into the job log.
* **An open format.** [docs/FORMAT.md](docs/FORMAT.md) describes every
  byte. The test suite includes a separate reader written only from that
  document.

Not done (yet): FTP destinations, backing up RDB / boot blocks (file level
only, by design), more than one machine per job.

## Usage (Amiga)

Copy `AmiBackup` and its icon anywhere, double-click it, press **New...**:

1. Name the job and choose a **destination** directory (another drive).
2. **Choose what to back up...** opens the tree of all volumes. Click a
   box to take or leave an entry with everything below it, and the +/- to
   open a directory. `[-]` means partly taken.
3. Set filters, compression, the schedule and how many full sets to keep.
4. **Save**, then **Full backup**.

If the Amiga's clock is not set (before 2026) or is behind the job's last
backup, AmiBackup asks before it makes the backup. Backups from the Shell
and the scheduler are made anyway, with a warning in the log.

**Restore...** lists the job's backups, newest first. Each line tells if the
backup is packed, and with which XPK packer (needed to restore it). **Files...** opens
the same kind of tree on the backup's snapshot to choose what to restore
(default: everything). You restore
to the original places or to a directory of your choice. **Check first**
reads everything without writing, to see whether the archive is sound
and what would happen.

**Exact copy** (under **Existing files**: *Exact copy (deletes)*) makes the
target the same as the backup, also `SYS:` while the system runs from it.
Files that are not in the backup are **deleted**, files that differ are
replaced, files that are right already are not touched.

* AmiBackup first counts what it would delete and asks. **Check first**
  only lists it in the log (**View log**).
* For the disk the system runs from there is a second warning: close all
  programs and all open files first. A file in use cannot be replaced or
  deleted; the log names it, and you can run the restore again. Reset the
  Amiga afterwards.
* Not deleted: what the job leaves out (unticked, the skip list, the size
  limit; as the settings were at the job's last backup), what you untick
  for this restore, the backups themselves, and AmiBackup's job settings.
* A file the backup could not read ("not backed up" in the log of that
  backup) is not in the backup either, so it **is** deleted. Look at the
  list first if a backup ended with warnings.
* Nothing is changed if the catalog is damaged or an archive volume is
  missing. A file is replaced only after its new version is written
  completely, unless the disk has no room for both.

**Disaster recovery** (a new install, or another machine): no job is
needed. Click **Restore...** and pick the backup disk, or a directory on
it. AmiBackup looks there and two directory levels down; if it finds the
backups of several jobs you choose one. If this install already has jobs,
use **Other backup...** in the restore window. On a fresh Workbench, set
**Existing files** to overwrite if you want your own versions of the files
the installation put there.

**Import...** makes backups from another installation a job in the list,
also when this one has jobs of its own: pick the disk or directory they
are in. The backups stay where they are, and every button works on them as
on your own. The settings saved with them are used, with the schedule off.
If the name is taken the new job gets a number ("Work 2"). Note that a new
backup with an imported job saves *this* machine's files into that set.

**Scheduled backups only run while the scheduler is running.** Ticking "Run
on a schedule" in a job is not enough: the scheduler has to be in
`SYS:WBStartup` (or `S:User-Startup`), so that it starts at every boot.

**Scheduler** in the main window starts or stops it by hand, until the next
reset. To start it at every boot, copy `WBStartup/AmiBackup-Scheduler.info` from the archive to
`SYS:WBStartup`. It is a project icon that starts AmiBackup, so it has to
know where that is.

> **Important: set the right path.** Select the icon, choose **Information**
> in the Workbench menu, and set **Default Tool** to the full path of *your*
> AmiBackup, disk, drawers and program name, e.g. `Work:Tools/AmiBackup`
> (that is what the icon comes with). With a wrong path the scheduler does
> not start and **no scheduled backup is made**. Change it too if you move
> or rename AmiBackup later. To check it: reset, open AmiBackup, and the line
> at the bottom must say "The scheduler is running."

The icon's tooltypes are `SCHEDULER`, `DONOTWAIT`, `CX_POPKEY=ctrl alt b` and `(CX_POPUP=YES)`
(remove the brackets to open the status window at every boot). Or add
this line to `S:User-Startup` instead, also with the path of your AmiBackup:

```
Run >NIL: Work:Tools/AmiBackup SCHEDULER QUIET
```

Its hotkey is `CX_POPKEY` (default `ctrl alt b`, as an argument or a
tooltype); `CX_POPUP` (tooltype `CX_POPUP=YES`) opens its window at once.

Job settings are kept in `ENVARC:AmiBackup/<name>.job`. Each job
directory at the destination also holds a copy (`Job`), plus a plain-text
log (`AmiBackup.log`) of every backup (scheduled ones included), restore,
verify and prune; past 256 KB it is cut back to the newest 128 KB.
**View log** in the main window shows its newest part. **Delete log...**
there deletes the log, not the backups.

### Shell

```
AmiBackup <job> FULL | INCREMENTAL | AUTO
AmiBackup <job> LIST
AmiBackup <job> CONTENTS [BACKUP=<stamp>|DATE=<date>] [<path or pattern>]
AmiBackup <job> RESTORE [BACKUP=<stamp>|DATE=<date>] [<path>...]
                TO=<dir> | ORIGINAL  [OVERWRITE=NEVER|OLDER|ALWAYS | EXACT [FORCE]] [CHECK]
AmiBackup <job> VERIFY [BACKUP=<stamp>|DATE=<date>]
AmiBackup <job> PRUNE [BACKUP=<stamp>]
AmiBackup FROM=<destination>/<job name> IMPORT
AmiBackup JOBS | STOP
AmiBackup SCHEDULER [CX_POPKEY=<hotkey>] [CX_POPUP]
```

`AUTO` does what the scheduler would: a full backup when one is due,
otherwise an incremental. Dates: `2026-12-18` or `"2026-12-18 14:30"`, which
picks the newest backup made by then.

`EXACT` is the exact copy described above. Without `FORCE` it only lists
what it would delete.

`PRUNE` deletes the sets the job's "Keep" rule does not keep. With
`BACKUP=` and a whole name from `LIST` it deletes that backup and those
built on it, without asking.

**Disaster recovery** in the Shell: after a reinstall the job settings are
gone, so point AmiBackup at the job directory instead of using a job name:

```
AmiBackup FROM=Backup:AmiBackup/Work RESTORE ORIGINAL
```

Return codes: 0 done, 5 done with warnings (a file could not be read,
a volume was missing), 10 not completed, 20 could not start.

## Usage (Linux)

`amibackup` takes the same commands on Linux directories. Protection bits
and comments are kept in extended attributes (`user.amiga.prot`,
`user.amiga.comment`). Job files are in `~/.amibackup`, or in the
directory `AMIBACKUP_JOBS` names. To look into backups made on the Amiga:

```
amibackup FROM=/mnt/backupdisk/AmiBackup/Work LIST
amibackup FROM=/mnt/backupdisk/AmiBackup/Work RESTORE TO=/tmp/work
```

`amibackup-gui` is the Amiga window on SDL2 (needs the SDL2 runtime). XPK
packers exist only on the Amiga: the catalogs of compressed backups can be
listed on Linux, but their files can only be restored on the Amiga.

## Building

Needs the Bartman/Abyss
toolchain (the VS Code extension's `m68k-amiga-elf-gcc` and `elf2hunk`).

```
make                          Amiga program: out/AmiBackup (+ .info)
make BARTMAN=/path/to/bartman/bin/linux
make aminet                   out/aminet/AmiBackup.lha and .readme, ready to upload
make linux                    Linux CLI: host/amibackup
make linux-gui                Linux window: host/amibackup-gui (libsdl2-dev)
make test                     engine tests on Linux
```

## Translations

The window's texts come from `catalogs/AmiBackup.cd`; see
[catalogs/README.txt](catalogs/README.txt). Shell and log messages are
English only.

## Tests

`python3 test/enginetest.py` runs the engine on Linux directories. It
covers full backups and restores, incrementals with changed, new and deleted files, scheduling rules, compression and splitting, include/exclude
selection, pruning, interrupted backups, unreadable files, the
contents check, restore options, exact restores, several sources, damaged archives, the
Shell commands, and a random-change fuzz. After every backup,
`test/abformat.py` reads the result as an independent implementation of
FORMAT.md.

`python3 test/guitest.py` drives the window headless through the same steps
a user would take: tick and untick in the selection tree (including a file
the filters skip), full, incremental, untick in the restore tree, restore,
and a restore on an install without any job.

The Amiga build itself was checked under vamos (amitools)
(full, incremental, list, contents, verify, restore, and the format reader
on what it wrote). That covers dos.library use, not real filesystems,
XPK or the scheduler.

## Layout

```
src/          the program: engine (util, pattern, job, select, bio, catalog,
              archive, repo, backup, restore, sched), cli.c, gui.c, main.c,
              plat_amiga.c (all AmigaOS calls are here, behind plat.h)
host/         Linux: plat_host.c, the CLI, and gui/ (GadTools on SDL2)
docs/         FORMAT.md - the storage format
catalogs/     AmiBackup.cd - translatable strings
test/         enginetest.py, guitest.py, abformat.py
support/      Bartman startup code, catalog/icon/LHA tools
```

## A Note on Vibecoding

This project was developed through AI-assisted ("vibecoded")
collaboration — the architecture, decisions, and direction came from a
human; the implementation was written by an AI. Whether that makes the
software more or less trustworthy is a fair question. The answer offered
here is: judge it by what it does, read the source if you want — and for
a backup program above all: restore something before you trust it.

---

## License

MIT License — see [LICENSE](LICENSE).

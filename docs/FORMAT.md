# AmiBackup storage format, version 1

This document describes everything AmiBackup writes to a backup
destination. It is meant to be complete: with it, a backup can be read
by another program, or by a future AmiBackup that has lost its own job
settings. AmiBackup itself keeps no other database: the catalog files
described here *are* the database.

All integers are **big-endian** (Motorola order). Text is **ISO-8859-1**
(Latin-1, the Amiga character set). A *string* is a `u16` byte count
followed by that many bytes, with no terminating zero.

Dates are AmigaDOS `DateStamp`s: three `u32`: days since 1 January 1978,
minutes past midnight, ticks (1/50 s) past the minute.

Checksums are CRC-32 (the zlib/PNG polynomial `0xEDB88320`, reflected,
start value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`).

---

## 1. Directory layout

Every backup job has its own directory below the destination given in the
job:

    <Destination>/<JobName>/
        Job                         copy of the job settings (text, see 6)
        AmiBackup.log               a text log, one block per run (newest 128 KB kept)
        20261218-030000-F.cat       catalog of a full backup
        20261218-030000-F.001       its first archive volume
        20261218-030000-F.002       its second archive volume
        20261219-030000-I.cat       catalog of an incremental backup
        20261219-030000-I.001       ...

The name of every backup is its **stamp**: the local start time as
`YYYYMMDD-HHMMSS`, followed by `-F` (full) or `-I` (incremental). Stamps
are unique within a job: if a second backup would start within the same
second, its stamp is moved forward by one second. All names fit
the 30 characters of the old FFS.

| Name | What it is |
|------|------------|
| `<stamp>.cat` | catalog: the complete list of files at the time of that backup |
| `<stamp>.NNN` | archive volume `NNN` (001-999): file data |
| `<stamp>.cat.tmp` | catalog being written; the backup did not finish |
| `Running` | exists (and is held open) while a backup writes to the job |

**A backup exists only if its `.cat` file exists.** The catalog is written
last and renamed from `.tmp` to `.cat` only after all of its archive
volumes are closed. Volumes or `.tmp` files without a catalog belong to an
interrupted backup and are deleted by the next backup of the job.

## 2. Backups, sets and pruning

A **full** backup writes the data of every selected file. An **incremental**
backup writes only the files that are new or changed since the previous
backup of the job, but its catalog still lists *every* file, each pointing
to the backup that holds its data.

A **set** is one full backup and all incrementals that follow it until the
next full backup. An entry in a catalog only ever points to a backup in
the same set. So a set can be deleted as a whole without touching any
other set: that is what pruning does ("keep the last N full backups").
Within a set an entry only points to the same or an earlier backup, so the
newest backups of a set can be deleted too, but never one without all
later ones of its set.

To restore the state at any backup, read that backup's catalog. Nothing
has to be replayed: each catalog is a complete snapshot.

## 3. Archive volume (`<stamp>.NNN`)

A volume is a 64-byte header followed by file entries. A volume never
grows beyond the split size of the job (at most 2 147 483 647 bytes,
the largest file size that is safe with every AmigaOS filesystem). An
entry is never split across volumes: when an entry does not fit in what
is left, a new volume is started. A single file that is bigger than the
split size gets a volume of its own.

### 3.1 Volume header (64 bytes)

| Offset | Type | Contents |
|--------|------|----------|
| 0 | 4 bytes | `ABKV` |
| 4 | u16 | format version, `1` |
| 6 | u16 | volume number, `1` for `.001` |
| 8 | 16 bytes | stamp of this backup, `YYYYMMDD-HHMMSS`, zero padded |
| 24 | 16 bytes | stamp of the full backup of this set (the same for a full) |
| 40 | u8 | `F` or `I` |
| 41 | 23 bytes | zero |

### 3.2 File entry

    entry header
    chunk, chunk, ...
    end chunk
    entry trailer

**Entry header:**

| Offset | Type | Contents |
|--------|------|----------|
| 0 | 4 bytes | `ABKE` |
| 4 | u8 | type, always `1` (file): only files have data |
| 5 | u8 | zero |
| 6 | u16 | source number (index into the catalog's source table) |
| 8 | u32 | file size when the backup started reading it |
| 12 | u32 | protection bits |
| 16 | 3 x u32 | date |
| 28 | 4 bytes | XPK method (`NUKE`, ...), or four zero bytes: no compression used |
| 32 | string | path, relative to the source (see 4.3) |

The path is repeated here only so that a damaged catalog can be rebuilt
from the volumes; a reader that came via the catalog can check it.

**Chunk:** the file data is cut in pieces of at most 65536 bytes.

| Type | Contents |
|------|----------|
| u32 | stored length `n` of the data that follows; bit 31 set = the data is XPK packed, clear = plain |
| u32 | length of the piece when unpacked (1-65536) |
| n bytes | the data |

A packed piece is a complete XPK buffer (`XPKF` header and all), as
`XpkPack()` produces it with `XPK_InBuf`/`XPK_OutBuf`, and is unpacked
with `XpkUnpack()` the same way. If packing a piece does not make it
smaller, or fails, the piece is stored plain. So a backup made with
compression may contain plain pieces, and the XPK method in the entry
header only says which method was tried.

**End chunk:** two zero `u32`s.

**Entry trailer:**

| Type | Contents |
|------|----------|
| u32 | number of bytes actually read (the sum of the unpacked lengths) |
| u32 | CRC-32 of those bytes |
| u32 | status: `0` complete, `1` a read error ended the file early |

The size can differ from the one in the header when the file changed
while it was read. The catalog holds the size and CRC of the trailer.

## 4. Catalog (`<stamp>.cat`)

    catalog header
    record, record, ...
    catalog trailer

### 4.1 Catalog header

| Type | Contents |
|------|----------|
| 4 bytes | `ABKC` |
| u16 | format version, `1` |
| u16 | flags, zero |
| 16 bytes | stamp of this backup |
| 16 bytes | stamp of the full backup of this set |
| u8 | `F` or `I` |
| u8 | zero |
| 3 x u32 | start date of the backup |
| string | job name |
| string | XPK method of the job, empty for none |
| u16 | number of entries in the **backup table** |
| ... | backup table entries |
| u16 | number of entries in the **source table** |
| ... | source table entries |

**Backup table entry** - the backups whose volumes this catalog's records
point to. Entry 0 is always the full backup of the set, the last entry is
this backup itself.

| Type | Contents |
|------|----------|
| 16 bytes | stamp |
| u8 | `F` or `I` |
| u8 | zero |

**Source table entry** - one per source of the job, in job order:

| Type | Contents |
|------|----------|
| string | the source as written in the job (`DH0:`, `Work:Projects`) |
| string | name of the volume it was on when backed up (`Workbench`) |
| u32 | DOS type of that filesystem (`0x444F5303` = `DOS\3`, `SFS\0`, `PFS\3`, ...), 0 if unknown |
| u32 | block size of that filesystem in bytes, 0 if unknown |

### 4.2 Record

One per file, directory or link. Records are sorted (see 4.3).

| Type | Contents |
|------|----------|
| u8 | type: `1` file, `2` directory, `3` soft link, `4` hard link to a file, `5` hard link to a directory |
| u8 | flags: bit 0 = the data is incomplete (read error, see entry trailer) |
| u16 | source number |
| string | path, relative to the source |
| u32 | size in bytes (files) |
| u32 | protection bits, exactly as `fib_Protection` |
| 3 x u32 | date |
| u32 | CRC-32 of the data (files) |
| u16 | owner UID (`fib_OwnerUID`) |
| u16 | owner GID |
| string | file comment (filenote) |
| string | link target: soft link = the text stored in the link; hard link = path of the linked object relative to the same source; empty otherwise |
| u16 | backup index (in the backup table) of the backup holding the data; `0xFFFF` for records without data |
| u16 | volume number |
| u32 | byte offset of the entry header in that volume |

Directories, links and empty files have no data (`0xFFFF`, 0, 0). An empty
file still has a record, so it is restored.

A file that could not be read at all during a backup keeps its record from
the previous backup in an incremental (the older data is better than
none), and has no record in a full backup. Both cases are written to
the log.

### 4.3 Paths and order

Paths are relative to the source and use `/` between components:
`Devs/Monitors/PAL`. The source itself has no record.

Records are in **depth-first order with each directory's entries sorted
by name**: a directory's record comes directly before the records of its
contents. Formally, two records are compared by source number first, then
by path, byte by byte, after converting both to upper case (Latin-1) and
treating `/` as lower than every other character. Names that only differ
in case cannot exist on an Amiga filesystem. If they do anyway (another
system wrote them), the exact bytes break the tie.

This order lets a backup compare the files on disk with the previous
catalog in one pass, without holding either in memory.

### 4.4 Catalog trailer

| Type | Contents |
|------|----------|
| 4 bytes | `ABKZ` |
| u32 | number of records |
| u32 | CRC-32 of every byte of the catalog before this field (so including `ABKZ` and the count) |

A catalog whose trailer is missing or whose CRC does not match is damaged
and is not used.

## 5. What is restored

For each record: the object is created and its data written; then the
comment, protection bits, date and (if not zero and the system has
`SetOwner()`) the owner are set. Directories get their date and
protection bits after their contents are restored. Links are made after
everything else, because their target may come later in the order.

Restoring to a different filesystem than the one recorded in the source
table can hit limits that AmiBackup checks before it writes anything:

* names longer than 30 characters on OFS/FFS without long file names
  (`DOS\0` - `DOS\5`) - such files are skipped and listed;
* links on a filesystem that refuses them - a hard link to a file is
  restored as a copy of its target, other links are listed;
* everything else (comments, protection bits, dates) is the same on all
  common Amiga filesystems.

## 6. Job settings (`Job`, and `ENVARC:AmiBackup/<name>.job` on the machine)

A text file, one `Key=Value` per line, keys not case sensitive. Lines
starting with `;` are comments. Keys that can appear more than once are
marked *(list)*.

| Key | Example | Meaning |
|-----|---------|---------|
| `Name` | `Work` | job name, also the name of its directory at the destination |
| `Destination` | `Backup:AmiBackup` | where the job directory is |
| `Directory` | `Work` | name of the job directory if it is not the job's name (imported jobs) |
| `Source` *(list)* | `DH0:` | a directory or volume to back up |
| `Include` *(list)* | `DH0:T/Keep` | always back up this path |
| `Exclude` *(list)* | `DH0:T` | never back up this path |
| `SkipFiles` | `.lha, .jpg, #?.(bak|tmp)` | names to skip, separated by commas: `.lha` is a name ending, anything else an AmigaDOS pattern on the whole file or directory name; case does not matter. Older jobs' `ExcludePattern` (one pattern) is read as one more entry; `ExcludeType` is no longer used and ignored |
| `MaxFileSize` | `0` | in KB; bigger files are skipped, `0` = no limit |
| `Compression` | `NUKE` | XPK method, empty = none |
| `SplitSize` | `2047` | MB per archive volume, 1-2047 |
| `CheckContents` | `No` | `Yes`: an incremental also reads every unchanged-looking file and compares its CRC |
| `FullEvery` | `7` | days between full backups, `0` = only when asked for |
| `FullDay` | `Sun` | if set: scheduled runs on this weekday are full backups |
| `KeepFull` | `4` | sets to keep; older sets are deleted after a successful full backup, `0` = keep everything |
| `Schedule` | `Yes` | run by the scheduler |
| `Days` | `Mon,Tue,Wed,Thu,Fri,Sat,Sun` | days the scheduler runs the job |
| `Time` | `03:00` | time of day |
| `CatchUp` | `Yes` | if the machine was off at that time, run at the next chance |
| `TitleBar` | `No` | `Yes`: show "Backup 43%" in the Workbench title bar while the job runs |
| `ScriptBefore` | `Execute S:Mount-Backup %j` | Shell command line run before the backup; a return code of 10 or more cancels it |
| `ScriptAfter` | `Execute S:Backup-Done %j %r` | run after a backup that completed (OK or WARN) |
| `ScriptAfterAlways` | `No` | `Yes`: run `ScriptAfter` also after a stopped or failed backup, or one the before script cancelled |

In the scripts `%j` is the job's name in quotes, `%t` `Full`, `Incremental`
(or `Auto` before an automatic backup has decided), `%r` the result: `OK`,
`WARN`, `ERROR` or `STOPPED` (empty for the before script), `%%` a percent
sign. Their output and return code go into the job log.

A path in `Include`/`Exclude` applies to everything below it. When rules
overlap, the longest (most specific) path wins; what no rule covers is
included. `SkipFiles` and `MaxFileSize` apply after
that, to everything, except to an object that has an `Include` rule on
exactly its own path: that one is kept. A directory the filters skip is
skipped with everything in it.

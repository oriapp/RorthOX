# Filesystem

The FAT16 driver, the file syscalls and what happens to the disk when a write is cut short.

## Files

The file types and constants are declared in `include/rorthox/file.h` (programs get it through `rorthox.h`), the error codes
in `include/rorthox/status.h` ([the list](errors.md)). Errors come back as negative numbers.

- **Paths (13, 20-25)** are resolved like chdir's ([syscall 35](syscalls.md)) against the process's current
  directory: absolute (`0:/DIR/A.TXT`), from the root of drive 0 (`/DIR/A.TXT`) or relative (`A.TXT`, `../B.TXT`),
  with `.` dropped and `..` taking off the name before it (at the root it stays there). This is done on the text
  alone, before any lookup: `NOTES.TXT/../B.TXT` is `B.TXT` even though `NOTES.TXT` is a file, and `X/..` is the
  current directory whether `X` exists or not. A path that ends in `.` or `..` keeps a trailing `/` (`DIR/.` is
  `DIR/`, except at the root). The limits below apply to
  the path before and after that. A trailing `/` asks for a directory: `DIR/` works wherever `DIR` does (and mkdir
  `NEW/` makes `NEW`), a file with a trailing `/` (or `/.`) is `-ENOTDIR`, and a trailing `/` never creates a file
  (`-ENOENT`). A file used as a directory inside a path (`0:/NOTES.TXT/X`) is `-ENOTDIR` for every call. File or
  directory is decided by the entry's directory attribute, never by its name (`DIR.TXT/` can be a directory). A
  path that ends in `/` is looked up before anything else the call checks, so its `-ENOTDIR` or `-ENOENT` comes
  first (before 25's `-EMFILE` and before the syntax of rename's other path).
- **Open paths (syscall 13)** are short (8.3) paths (`0:/NOTES.TXT`, `0:/DIR/A.TXT`), up to 107 characters. Every part is
  an ASCII 8.3 name: 1-8 characters, optionally a dot and 1-3 more, printable ASCII without spaces or
  `" * + , : ; < = > ? [ \ ] |`. Lower case is fine: names are matched without regard to case, and new files are
  stored in upper case. Anything else is `-EINVARG` before the disk is touched. A directory, or the root `0:/`, is
  `-EISDIR` in every mode. A new file in a read-only directory is `-ERDONLY`, and nothing is written.
- **Extended open (syscall 25)** takes the same modes, but accepts paths of up to 259 characters
  (260 bytes including NUL), with components of 1-255 characters. It uses the ASCII name rules described under
  [Listing directories](#listing-directories), except that root and all other directories are refused in every mode
  (`-EISDIR`, as for 13).
  Matching ignores ASCII case. Creation preserves spelling in an LFN where needed and assigns a unique 8.3 alias;
  syscall 13 can reopen the file through that alias. Handles work with the same calls 14-18.
- **Modes (13 and 25):** `RORTHOX_FILE_READ` (0) opens an existing file for reading. `RORTHOX_FILE_WRITE` (1) creates the file
  or truncates it to 0 bytes. `RORTHOX_FILE_APPEND` (2) creates the file or keeps it, and every write goes to the
  current end of the file, wherever the position is. A handle either reads or writes: reading from a write handle,
  or writing to a read handle, gives `-EBADF`.
- **Handles** are 1 to 16, per process. 0 is never a handle; there's no stdin or stdout. The lowest free number is
  used, a 17th open gives `-EMFILE` (and truncates nothing), and a child process doesn't inherit its parent's
  handles. When a process exits or is ended by a fault, the kernel closes everything it left open.
- **Open-25 error order:** the mode and the bounded user-path copy come first. A bad pointer gives `-EFAULT`
  and an unterminated 260-byte path `-EINVARG`, even with all handles in use. A path ending in `/` is then looked
  up (see Paths). Then a handle is reserved: the 17th
  open gives `-EMFILE` for either a valid or a malformed copied path without a trailing `/`. With a free handle, complete path syntax is
  checked before filesystem lookup. A failed open releases its reserved slot and never truncates on `-EMFILE`.
- **Unlink (syscall 20)** takes the same paths as 25 and removes one file, by its long name or its 8.3 alias, with
  its long-name records, and frees its clusters in both FATs. It refuses a directory or the root (`-EISDIR`), a
  read-only file or a file in a read-only directory (`-ERDONLY`), and a file that is open through any handle of any
  process, by either name (`-EISTKN`); the volume label is not a file (`-ENOENT`). A file whose long-name records
  are damaged or not ASCII is `-EIO`. Error order: a bad pointer is `-EFAULT`, an unterminated 260-byte path `-EINVARG`, then
  the path syntax (`.` and `..` are never names), then the lookup and the checks above, then the disk.
- **Mkdir (syscall 22)** takes the same paths as 25 and creates one directory (never missing parents), with a long
  name and an 8.3 alias chosen like 25 does for files, attribute 0x10, size 0, and one zeroed cluster that holds
  its `.` and `..` entries. Its parent can grow like with 25 (not the root). A name that exists as a file or a
  directory, by its long name or its alias in any letter case, or whose alias is the volume label's, is `-EEXIST`,
  and so is the root; a missing parent is `-ENOENT`, a file used as a parent `-ENOTDIR`, a read-only parent
  `-ERDONLY`, a bad path (an empty component, a bad character, no such drive) `-EINVARG`, and no free cluster (or no room for the parent to grow) `-ENOSPC`. Error
  order as for 20: pointer and copy, then path syntax, then the lookup and the checks above, then the disk.
- **Rmdir (syscall 23)** takes the same paths as 25 and removes one empty directory, by its long name or its 8.3
  alias, with its long-name records, and frees all of its clusters in both FATs. Empty means: `.` (the directory
  itself) and `..` (its parent, 0 for the root) in the first two slots and only deleted or free slots after them,
  checked over every slot of the whole chain, also past the end mark. A directory with any other entry (a file, a
  hidden or system file, a subdirectory, a long name with its entry) is `-ENOTEMPTY`; one that is open through any
  handle is `-EISTKN`; damaged `.` or `..` entries, long-name records without their entry, a live entry behind the end mark,
  or a broken chain are `-EIO`. A file is `-ENOTDIR`; the root and other bad paths are `-EINVARG`; a missing
  directory or the volume label is `-ENOENT`; a read-only directory or one in a read-only directory is `-ERDONLY`.
  Error order as for 20: pointer and copy, then path syntax, then the lookup and the checks above, then the disk.
- **Rename (syscall 21)** takes two paths like 25, the old name and the complete new name (not a directory to move
  into), and renames or moves one file or directory, by its long name or its 8.3 alias, within the volume. Both
  paths are copied into the kernel before anything is looked up, so a bad second pointer changes nothing. The file's
  or directory's clusters stay where they are; a moved directory's `..` points at its new parent. A new name that
  exists (file or directory, by long name or alias in any letter case) is `-EEXIST`, except when both names lead to
  the same entry: then the call returns 0 and changes nothing, not even the spelling. There is no replacing, no move
  between volumes and no renaming of the root. A directory moved into itself or below itself is `-EINVARG`, and so
  are the root, `.`, `..` and other bad paths on either side; a missing old name or new parent, or the volume label
  as the old name, is `-ENOENT`, and a new name whose alias is the label's is `-EEXIST`; a file used as a parent is
  `-ENOTDIR`; a read-only file or directory, one in a read-only directory, or a read-only new parent is `-ERDONLY`; a
  file or directory that is open through any handle is `-EISTKN` (files inside a moved directory may stay open and
  keep working); no room in the new parent (a full root, or growth past 2 MiB) is `-ENOSPC`. Error order: both
  pointers and copies, then a path ending in `/` (see Paths), then the syntax of both paths (with a full kernel heap, `-ENOMEM` can come first), then the lookups and the checks above, then the disk.
  **Rename is not atomic:** if the machine stops or a disk write fails in the middle, the file or directory can be
  left with no name at all (see [Writing files](#writing-files)).
- **Reads and writes** move at most 4096 bytes per call and can return less than asked for, so programs loop.
  The whole buffer the program passes is checked first: if any part of it isn't the program's own memory (or, for a
  read, isn't writable), the call fails with nothing transferred and the position unchanged. A count of 0 does
  nothing and returns 0 (or `-EBADF` for the wrong kind of handle). A successful write has been flushed to the disk
  when the call returns.
- **Seek** only goes to positions from 0 to the file size; anything outside is `-EINVARG`. A write handle can seek
  back and overwrite bytes in place.
- **Stat** works on an open handle, not on a path.
- **Timestamps** come from the CMOS clock ([devices.md](devices.md#cmos-clock)), read once per operation. Creating a
  file (13 or 25) or a directory (22) sets its creation, modification and access dates to that time; a new
  directory's `.` and `..` entries get the same times. Truncating a file (opening it for writing) and every write of
  1 byte or more set the modification time and the access date (and the archive bit). The modification time keeps
  FAT's 2-second steps (an odd second rounds down); the creation time is exact to the second through its
  hundredths byte. The access date is updated on writes only. A rename or move keeps every time field; reads, seeks,
  stat, readdir, unlink, rmdir and writes of 0 bytes change none. The time is stored as the clock holds it, with no
  time zone, the same time `date` shows; the clock has no century, so its years are 2000-2099. If the clock can't be
  read, the time is 1980-01-01 00:00 and the kernel log gets one warning per boot.

| Error | Value | When |
|---|---|---|
| `EIO` | -1 | disk error, broken or inconsistent FAT data, unlink of a file with a damaged long name, rmdir of a directory with damaged entries, or writing after an earlier write error |
| `EINVARG` | -2 | bad path, mode, origin or count; a seek outside the file; a rename of a directory into itself or below itself; rmdir or rename of the root |
| `ENOMEM` | -3 | the kernel heap is full |
| `ERDONLY` | -6 | write or append on a read-only file, creation in a read-only parent through 13, 25 or 22, unlink of a read-only file or rmdir of a read-only directory (or in a read-only directory), rename of a read-only file or directory (or in or into a read-only directory), or the disk can't be written |
| `EISTKN` | -8 | unlink, rmdir or rename of a file or directory that is open through a handle |
| `ENOENT` | -10 | the file (for reading), the old name of a rename or a parent directory doesn't exist |
| `EBADF` | -11 | not an open handle of this process, or the wrong kind of handle |
| `ENOSPC` | -12 | no free 2 KiB cluster left on the default image, a full directory through 13, a full fixed root, or directory growth past 2 MiB through 25, 22 or 21 |
| `EMFILE` | -13 | the process already has 16 open files |
| `EFBIG` | -14 | the file would pass 2 GiB - 1 |
| `ENOTDIR` | -17 | a path that goes through a file (`0:/OLD.BIN/X`, also as the parent of a new directory), a file with a trailing `/`, or a file given to rmdir or readdir |
| `EFAULT` | -19 | a path, buffer or result pointer the process doesn't own or can't write where the call writes (NULL included) |
| `EEXIST` | -21 | mkdir of a name that exists (also the root), rename to a name that exists, or a new name whose short alias is taken (by the volume label or another name's alias) |
| `EISDIR` | -22 | a directory or the root where a file is needed: open (13, 25) in any mode, unlink, or a program to load |
| `ENOTEMPTY` | -23 | rmdir of a directory that still has entries |

## Listing directories

`rorthox_readdir(path, cursor, out)` accepts `0:/` or a directory path of at most 259 characters
including the prefix (260 bytes with NUL), resolved as under [Paths](#files) and with an optional trailing `/`.
Components have 1-255 printable ASCII characters, excluding
`" * / : < > ? \ |`; no empty components, leading/trailing spaces or trailing dots. Internal spaces, multiple dots and `+ , ; = [ ]` are allowed. Matching ignores ASCII case.

Start at cursor 0 and pass each positive result to the next call. Cursor equal to allocated slots is EOF;
a larger cursor is `-EINVARG`. A cursor inside an LFN run returns its short alias, not a partial name.
Only cursors returned by the previous call are meaningful: a made-up cursor past a directory's end marker (a slot
whose first byte is 0) can list old leftover slots on a foreign or damaged image.
There is no snapshot: restart at 0 after a namespace change. Output is unchanged on errors or EOF, but all
280 output bytes must be owned, writable user memory even at EOF. Missing paths give `-ENOENT`, a file
instead of a directory gives `-ENOTDIR`, inconsistent metadata or ambiguous lookup gives `-EIO`.

`struct rorthox_dirent` is 280 bytes: 32-bit filesize and FAT attributes at offsets 0 and 4, name[256] at 8,
short_name[13] at 264, and three zero reserved bytes at 277. Every byte is initialized; names are NUL-terminated
and directories have size 0. Hidden/system entries are included; labels, dot entries, deleted slots and orphan
LFNs are not. Malformed or unsupported LFNs fall back to the alias. Nonprintable/OEM alias bytes display as `?`
(including stored first-byte 0x05); NTRes lowercase bits affect ASCII letters only. Such substitutions are not
lookup names. Syscall 13 and program loading still use their existing short-name rules.

Listing scans target data from the cursor, with at most one preceding slot for LFN context. Over a full listing,
target data reads are bounded by the scanned sectors plus a constant per call. Each call still resolves the
ancestors and walks the target FAT chain to count slots and locate its cluster: up to 1,024 clusters at 2 KiB
(or 4,096 at 512 bytes), with no persistent directory cache. With interrupts off, one call can scan about 16 MiB
of directory storage on the supported image, or 128 x 2 MiB along a crafted path, plus FAT-chain work; listing
large/deep directories can delay scheduling and keyboard input.

## Writing files

Every disk write runs inside the syscall: while the drive works the task waits for IRQ 14 or the next tick and the
other tasks run, but their file calls wait until this one is done, because one call at a time holds the filesystem
lock ([how the disk waits](devices.md#disk)).
Before a write changes anything, the kernel checks that both FAT copies are the same (once per boot), that the
file's cluster chain is intact and exactly as long as its size needs, and that there are enough free clusters. If
any check fails, the call returns an error and nothing has been written. A handle checks the chain once and keeps
what it found until another handle changes the file's size or first cluster; the order below is the same either way.

Then a write that grows the file goes to the disk in this order, with a FLUSH CACHE after each step:

| Step | Written | If the machine stops right after it |
|---|---|---|
| 1 | new clusters zero-filled, then the data | the file is unchanged, except bytes overwritten in place (those can be partly written); the new data sits in clusters the FAT still calls free |
| 2 | the new clusters, chained and ended, in FAT 1 | the FAT copies differ; RorthOX refuses every write on the disk until it's repaired |
| 3 | the same in FAT 2 | the file is unchanged; the new chain is lost space that nothing points to |
| 4 | (only if the file already had clusters) its last cluster linked to the new chain, FAT 1 then FAT 2 | between the two the FAT copies differ (as above); after both the file has more clusters than its size needs: it reads fine, but append and write on it return `-EIO`, and opening it with `RORTHOX_FILE_WRITE` frees the whole chain |
| 5 | the directory entry: first cluster, size, date | done; only now does the call return and the position move |

A write that stays inside the file's clusters is steps 1 and 5. A new file is a directory entry with size 0 and no
cluster, written and flushed before any data. Truncating (opening an existing file with `RORTHOX_FILE_WRITE`) first
writes and flushes the entry with size 0 and no cluster, then frees the old clusters in FAT 1 (flush) and FAT 2
(flush). A stop after the entry leaves an empty file and lost clusters; a stop between the two FATs leaves them
different.

`rorthox_open_long` uses the extended backend to create ASCII long names and grow subdirectories.
It reserves the descriptors, alias and directory slots before writing. After any directory
extension is durable in both FATs, it writes and flushes the long records and any replacement end marker, then
writes and flushes the short entry that makes the file live. A stop before that last step may leave orphan long
records, but never a live short entry whose long records have not been flushed. Successful creation leaves the
complete name set on disk; the root still cannot grow. Syscall 13 keeps its existing short-name, no-growth policy.
If a stop leaves orphan long records at the end of a directory, every later create in that directory fails with
`-EIO` (syscall 13 included) until `fsck.fat` repairs the image.

`rorthox_unlink` checks everything (name, attributes, open handles, both FATs, the whole chain) before it writes.
Then it marks the short entry deleted (first byte 0xE5, flush), its long-name records (flush), and frees the chain
in FAT 1 (flush) and FAT 2 (flush). Deleted slots are never set to 0, so entries behind them stay visible. A stop
after the short entry leaves orphan long-name records and lost clusters; a stop after the long-name records, lost
clusters; a stop between the two FATs, FAT copies that differ. In no case is the name still live with its clusters
freed.

`rorthox_rmdir` makes the same checks, and reads every slot of the directory to see that it is empty, before it
writes. Then it removes the directory's entry in the same order as unlink (short entry, long-name records, FAT 1,
FAT 2, each flushed) and frees every cluster of its chain; the directory's own clusters are not written. A stop
leaves the same states as for unlink: orphan long-name records, lost clusters or FAT copies that differ, never a
live directory whose clusters are free.

`rorthox_mkdir` checks the name, the parent and its attributes, chooses the alias, reserves the parent's slots (and
the clusters it may grow by) and a free cluster for the new directory before it writes. Then it zero-fills that
cluster with `.` (the new directory) and `..` (the parent's first cluster, 0 for the root) in its first two slots
(flush), ends its chain in FAT 1 (flush) and FAT 2 (flush), grows the parent if it has to (as 25 does), and only
then writes the long-name records (flush) and the short entry (flush) that make the directory live. A stop before
the short entry leaves a lost cluster, maybe a grown parent and orphan long-name records; a stop between the two
FATs, FAT copies that differ. In no case is a directory live whose cluster isn't zeroed or ended in both FATs.

`rorthox_rename` settles everything before it writes:
both names, the new parent's attributes, the open handles, a moved directory's `.` and `..`, the new alias and the
new parent's slots (and the clusters it may grow by). A directory can't move into itself or below itself; that is
judged by the directory clusters the new path leads through, so an alias or another letter case of a name in it
changes nothing. Then it grows the new parent if it has to, writes the new long-name records (flush), marks the old
short entry deleted (flush) and then its long-name records (flush), points a directory that changes parent at its
new parent in `..` (flush), and only then writes the new short entry (flush). The file's or directory's clusters
are never written or freed. A stop leaves orphan long-name records, or, between the old entry going and the new one
coming, no name at all for the file or directory (its clusters are then lost, and `fsck.fat` reports them); never two
names for one chain.

**Rename is not atomic, and an interrupted rename can lose what it moves.** Between marking the old entry deleted
and writing the new one, the file or directory has no name. If the machine stops there, or a disk write or flush
fails there, the file's data or the whole directory tree under the moved directory is no longer reachable by any
name; `fsck.fat -n` reports its clusters as unused, and a repair frees them unless it is told to save them into
files (`-f`). Earlier stops leave the old name working, with orphan long-name records (and maybe a grown new
parent) beside it. Keep a copy of anything you can't lose before renaming it on an image that may be cut off
mid-write.

There's no rollback and no journal. If a disk write or flush fails, or a FAT read fails after the call has already
written data (an overwrite that goes on into its next cluster looks that cluster up in the FAT) or while it checks
the clusters of a directory extension, the call returns
`-EIO`, whatever was already written stays, and every later write, create or truncate on that disk returns `-EIO`
until the next boot; reads keep working. The "clean shutdown" bits in FAT entry 1 aren't used, so nothing marks the
volume as dirty. After a crash or an I/O error, check a copy of the image with `fsck.fat -n` (package `dosfstools`):

```sh
cp bin/os.bin /tmp/check.img
LC_ALL=C fsck.fat -n /tmp/check.img
```

A clean new image needs no extension or repair. An old short-backed image with a 4 GB BPB must be
extended on a **copy** to its BPB length before checking it; that historical image may also lack a
matching volume-label record.

A fresh image prints only the version and filesystem-summary lines and exits with 0. Check the output as well
as the exit status: some FAT errors are reported even when `fsck.fat -n` exits with 0. `-n` does not repair the copy.

The FAT lookup is one scanner for reading and writing. It skips long-filename (LFN) entries and the volume label,
follows a directory's cluster chain past its first cluster, and checks every cluster number against the volume.
Programs started through syscalls 6 and 7 are found with the same scanner, so on an odd or hand-made image a
program name can resolve differently than with the older lookup, which could match LFN and label entries and
counted a directory's entries without following its cluster chain.

## What works

- **Disk:** ATA PIO (LBA28) with status checks, woken by IRQ 14 (polled while the kernel boots): reads, writes (WRITE SECTORS), FLUSH CACHE, and IDENTIFY
  DEVICE to find out whether and how far the disk can be written.
- **FAT16:** a path parser (`0:/dir/file`), a small VFS and a FAT16 driver with ASCII VFAT long names,
  8.3 aliases, subdirectories and cluster chains. It can create files in existing directories, truncate them, overwrite them in place, append to them and remove them, create and remove directories, and rename and move files and directories.
  Every change goes to the disk in a fixed order with a flush after each step (see
  [Writing files](#writing-files)), and both FAT copies are kept the same.
- **Files from programs:** syscalls 13-18 open, read, write, seek, stat and close files. Each process has its own
  16 handles, which are closed when it exits or faults. Syscall 24 lists directories; 25 opens ASCII long names
  and can grow subdirectories when creating files; 20 removes a file, 21 renames or moves a file or directory, 22 creates a directory and 23 removes an empty one. A file written this way stays on the disk image and can be
  read back after a reboot, and a program copied this way can be run from the shell.

## Known limitations

- **Filesystem.** Long names are ASCII only; there is no Unicode/OEM conversion. Syscall 23
  removes only empty directories (a tree is emptied from the bottom up). Syscall 21 never replaces an existing name
  and is not atomic (see [Writing files](#writing-files)). Syscalls 25 and 22 can grow subdirectories, but the root (511 file entries) is fixed-size and syscall 13 never
  grows a directory: a full one gives `-ENOSPC` there. A directory never shrinks: removing entries leaves deleted
  slots, and its clusters come back only when it is removed.
  Only the clusters that fit inside the real disk can be written (see [Disk image](boot.md#disk-image)), and every file,
  even a 1-byte one, takes a whole 2 KiB cluster on the default image. There are no permissions: any program can write, rename or remove any file that
  isn't marked read-only (unless it is in a read-only directory or open).
  Syscall 13 never reuses the slots of removed long-name records, so after many long-named files are removed, 25 can use that space and 13 cannot.
  Removing a file or a directory frees its whole cluster chain without checking whether another entry shares those clusters (a crafted image can have that; truncating does the same). Reads walk cluster chains with a cap at the volume's cluster count rather than detecting
  loops, so a crafted image can still make them slow; file writes refuse looped or broken file chains.
  A rename judges a move into the directory's own subtree by the directory clusters the new path passes through. On
  a hand-made image where a directory has two parent entries (`fsck.fat` reports such an image), a move can still
  put a directory below itself; the tree is then cut off in a loop (lookups stop at 128 levels, so nothing hangs).
- **Filesystem speed.** The FAT code keeps one sector of the first FAT (256 entries) in memory and looks chain links
  up there, so following a chain reads a FAT sector from the disk once per run of links in that sector instead of once
  per link: reading a contiguous 520-cluster file in one call takes 3 FAT sector reads instead of 519 (4 when its
  first cluster sits in the last 6 entries of a FAT sector). What's left: a chain
  that jumps between FAT sectors (a fragmented file) still costs one disk read per jump. Each open file remembers the
  cluster its last read ended in, so reading a file from start to end follows each link once, however small the reads
  are (a 16-cluster file whose every link changes FAT sector, read 1 byte at a time: 15 FAT sector reads instead of
  about 220,000), and a forward seek walks on from there; a backward seek, and a change of the file's size or first
  cluster through any handle (a write that grows it, a truncation), make the next read start at the first cluster
  again. A write handle checks its file's chain when it's opened to append, or at its first write after another handle
  changed the file's size or first cluster, and keeps its length, its last cluster and the cluster it wrote last:
  writes from start to end follow each link once, appends follow none (64-byte writes over an 8-cluster file whose
  every link changes FAT sector: 6 FAT sector reads instead of 2,048), and a write takes no heap memory but a list of
  the clusters it adds, 2 bytes each; finding free clusters reads both FATs sector by sector from the start; changing
  a FAT entry reads and rewrites its sector in each copy and empties the cache, as do write preparation and any failed
  write or flush. The first write after boot still reads and compares both FATs whole (64 sectors on the default
  image).
- **Directory storage.** `rorthox_open_long` can append clusters up to 2 MiB (65,536 raw slots).
  The root never grows, and syscall 13 still refuses a full directory
  with `-ENOSPC`. A 2 KiB directory cluster containing `.` and `..` has room for 62 short entries through 13.
  Legacy opens and program loading (13, 6 and 7) materialize subdirectories: a grown 2 MiB directory can need
  2 MiB of temporary heap per level, with two levels held at once during traversal. Failure releases that memory.
  Directory walking keeps interrupts off: an extended path can scan about 16 MiB on the default image,
  or 128 x 2 MiB on a crafted one, plus FAT-chain work (see [Listing directories](#listing-directories)).
  The loader of whole directories that 13, 6 and 7 still use has no 65,536-slot limit: on a crafted image it
  can allocate up to all the free heap per path level and scan with interrupts off.
- **Extended-name writes.** `rorthox_open_long` refuses WRITE/APPEND with `-EIO` when an existing file
  has an unsupported associated long-name set (malformed or non-ASCII), even through its alias; READ still falls
  back to that alias. A read-only parent blocks adding entries, not writes to existing writable files within it.
- **What changed for syscalls 13-18.** The calls themselves are as before, but the image and the new call shift
  some of their results: the root of the default image holds 511 files (it held 64), a file takes a 2 KiB cluster
  (it took 64 KiB), so `-ENOSPC` comes in 2 KiB steps; syscall 13 never grows a directory, so a subdirectory holds
  62 short entries through 13 while 25 grows it (a directory made by 22 too); and 13 can open a file that 25 made through its 8.3 alias, but
  it can't see or create long names. A file open through 13 (or 25) can't be removed or renamed: unlink and rename give `-EISTKN`
  until the handle is closed. Images made with the earlier layout read as before.
- **Crash safety.** Writes follow a fixed order (see [Writing files](#writing-files)), but there is no journal and
  no rollback: a crash or a device error can leave lost clusters, FAT copies that differ (then RorthOX refuses to
  write until the image is repaired), a file with more clusters than its size (it reads, but append and write
  return `-EIO`), or bytes overwritten in place only partly. Nothing marks the volume dirty, so run `fsck.fat -n`
  after a crash. The order has been checked against a disk model and in QEMU, not with power cuts on a real drive.
- **One file call at a time.** The filesystem lock lets one call (or one program load) into the filesystem at a
  time; the others wait in the order they came. Programs that don't touch files keep running, but a long call (a big
  program load, zero-filling new 2 KiB clusters, several flushes) makes every other program's file call wait that
  long. A drive that stops answering holds its call, and so every file call, for up to 30 seconds per wait. After a
  timeout or a drive error the driver returns `-EIO` and doesn't
  reset the drive; if it happened during a file write or flush, file writes stay off until the next boot.
- **Directory work with interrupts off.** Syscall 24 looks its path up with interrupts off, scanning each directory
  on the path whole (the long-name lookup checks that no second record answers to the name). A directory holds at
  most 65,536 slots (2 MiB); more is `-EIO`. The call then scans from its cursor to the next entry, so a directory
  full of deleted slots is scanned in one call, and it walks the target's cluster chain (up to 1,024 clusters at
  2 KiB, 4,096 at 512 bytes). On a valid image the directories on one path are distinct, so a call reads at most
  the image's directory storage (about 16 MiB on the default image). A crafted image can point every level of a path at
  one 2 MiB directory: a path of 128 components, the most 259 bytes hold, then makes a call scan 128 x 2 MiB
  (256 MiB; the 512-slot root is one small part of it). Timer ticks and keys are delayed meanwhile, except while it waits for the disk.
- **Creating and growing with interrupts off.** A syscall 25 call also runs with interrupts off from start to end,
  except while it waits for the disk.
  The lookup scans every directory on the path whole, and in the target directory the alias choice and the slot
  reservation each walk it again (the same bounds as a listing: about 16 MiB on a valid image, 128 x 2 MiB on a
  crafted one, plus FAT-chain work). A creation then writes and flushes up to 21 long-name records and the short
  entry, and growing a directory adds at most two zero-filled clusters, each with its FAT entries written to both
  copies and flushed: one call can keep the other tasks' file calls waiting for as long as dozens of synchronous
  disk writes.
  Truncating an existing file frees its old chain in the same call. Syscall 20 makes the same lookup, then writes
  up to 21 directory slots and every FAT entry of the file's chain in both copies, with four flushes. Syscall 22
  makes the same lookups and scans as a 25 creation, then zero-fills one cluster and writes its FAT entry in both
  copies (three flushes) before the parent's growth and records. Syscall 23 makes the same lookup as 20, then reads
  every slot of the directory it removes (up to 2 MiB) and writes like 20. Syscall 21 walks the old path once and
  the new path twice (to its parent, then whole), then chooses the alias and reserves slots like a 25 creation:
  about three times the work of a lookup (3 x 128 x 2 MiB on a crafted image), then up to 21 new slots, the old
  entry's slots, a moved directory's `..` and the new parent's growth, each step flushed.
- **One bad directory record.** The long-name lookup fails closed: a subdirectory record whose first cluster is
  outside the data area (a label, `.` and `..` are skipped) makes every lookup in that directory, by long name or by
  short alias, fail with `-EIO` until the image is repaired, and a listing fails when it reaches that record.
  This is deliberate: skipping the bad record could hide a second record with the same name.
- **Handles and truncation.** If one handle truncates a file that another handle has open past the new end, that
  other handle keeps its position: reads there return 0, and a write or a `RORTHOX_SEEK_CUR` by 0 from there gives
  `-EINVARG` until the file is long enough again.

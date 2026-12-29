# refold: design

Status: design. The measuring tools of the first milestone exist
(`README.md`), nothing else yet. This document is the only seed
of the project: it is meant to be sufficient on its own, and where it is
not, that is a defect in the document. Statements marked **measured**
come from one real collection (described in section 3); statements
marked **to verify** are assumptions the implementer must test before
relying on them. Section 15 lists how well each part of this document
has been checked.

refold stores data in one encoding and presents it, byte for byte, in
any other it can derive: the files inside an archive or a disc image
without unpacking them, a plain image from a compressed one, an original
archive from a better-compressed form of its contents. The same content
can be folded into many shapes; refold keeps one and serves the rest,
exactly and reversibly. It is made for archival data: kept for good, read
seldom, and stored as small as it can be. It is a core library, and a
command-line tool and a read-only FUSE filesystem that both use it over
one store, and it covers zip, 7z, rar
and tar archives, compressed streams, ISO and other disc images,
compressed disc-image formats, and any nesting of these.

## 1. The problem

A file server often keeps a collection twice: as the archives it was
published in (`.zip`, `.7z`, `.rar`), and unpacked into directories of
loose files so it can be browsed, played and compared. The unpacked
copies are the trouble:

- **They cost far more than their size.** Many small files are expensive
  wherever storage is accounted in blocks. With SnapRAID, each file
  occupies whole parity blocks, so every file wastes half a block on
  average. **Measured** with a 1 MiB block: one unpacked tree of 324,263
  files holding about 18 GiB wastes about 310 GiB of parity; another of
  488,000 files and about 20 GiB wastes about 465 GiB. The archives they
  came from total 12.2 GiB.
- **They cannot simply be deleted.** A tree that mirrors a remote source
  is re-synchronised by path: `rsync` skips a file only if it exists at
  the same path with the same size and modification time. Delete or
  reshape the tree and the next pull copies everything again. The exact
  layout is the valuable part.
- **The archives often cannot change either.** An archive that came from
  a torrent must stay byte-for-byte identical to keep seeding. So
  repacking into a friendlier format is not generally available.

What is wanted: the unpacked layout stays visible exactly as it is, while
the bytes are stored once, inside the original, unmodified archives.

### Alternative considered and rejected: a packed image

Packing the unpacked tree into a squashfs image mounted at the same path
uses only stock software and keeps the layout by construction. Rejected
because it stores the content a second time, in a worse encoding than
the archive: squashfs compresses blocks of at most 1 MiB independently
and lacks 7z's content filters. **Measured** on the content of one solid
7z archive (1,027 MiB unpacked): the original is 151 MiB; independent xz
blocks give 210 MiB at 1 MiB and 278 MiB at 128 KiB (an estimate from
the concatenated stream, not a `mksquashfs` run). Acceptable for one
small collection, wrong as the general answer for large or seeded packs.

## 2. Goals and non-goals

Goals, in priority order:

1. **Never serve wrong bytes.** A read returns exactly the bytes of the
   object asked for, or an error. Correctness beats speed and memory
   everywhere.
2. **Exact layout, completely.** refold is a general tool, not one
   built around a single collection: it records and presents everything
   about a tree that a filesystem can present, for every kind of file,
   identical to the loose tree at ingest. Section 5.1 is the full list;
   "it was not in the first collection" is never a reason to leave
   something out. `rsync -aHAX` from the original source must find
   nothing to copy.
3. **Nothing is lost by choosing what to store.** Every conversion goes
   both ways: whatever refold stores, the original can be rebuilt from
   it, byte for byte, always. A change of what is stored commits only
   after the original was rebuilt and compared, and can be undone
   (`restore`). refold itself never deletes an original. The core that
   this rests on is proven, not only tested (section 7.1).
4. **Sources untouched.** Files left in place as stored objects (an
   archive that is being seeded) are opened read-only, never rewritten,
   moved or renamed, and never held in a way that stops a torrent
   client seeding them or a parity tool reading them.
5. **The smallest stored form.** Among encodings that keep goals 1 to 4,
   the best compression ratio wins, over the time to encode and over the
   speed to read, as long as goal 6 holds (section 6.5). Damage does not end this: what can be
   parsed of a damaged container is compressed, and only the rest is kept
   as it is (section 6.7).
6. **Random access at constant cost.** A read at any offset costs at
   most a fixed amount of work, however large the file, the member or the
   solid block around it. The constant may be large; a cost that grows
   with the size may not be. Nor may it be so large that the files can't be
   used (russ, 2026-12-28: "I want to be able to use this as a filesystem
   and access my files still. Slow is fine. Unusably slow is not.").
   Section 6.0 says what this asks of a format.
7. **Bounded memory.** The target is a busy file server with little
   memory to spare. Resident memory must not grow with the number of
   files in a view (section 9).
8. **Usable without the filesystem.** Everything can be read, checked
   and rebuilt with the command-line tool alone (section 4).
9. **Caches are only caches.** Indexes and decoded or re-encoded data
   are regenerable from the stored objects and the manifests, which are
   the only durable state.

Non-goals:

- Writing through the mount. It is read-only; changes land elsewhere in
  the union (section 8).
- Producing new archives or new encodings for distribution. An archive
  refold derives is always a byte-exact original that existed; the
  better encodings it stores are its own business.
- Replacing a union filesystem, a parity tool or a backup tool.
- Mounting arbitrary archives dropped into a directory. refold serves
  ingested layouts; the layout comes from a tree that existed, or from
  the sources' own records (section 6.1).

Later work, not excluded: encrypted archives and encrypted console
formats (with keys supplied by the operator). Section 6 says which
formats are supported from the start and which are future work.

## 3. What the data looks like (measured)

The measurements come from one collection of chiptune and game-music
archives: 385 archives, and two unpacked copies of it.

- **Formats:** of the 384 archives that have an unpacked directory,
  246 zip, 130 7z, 8 rar.
- **7z archives are solid.** 23 of the first 25 7z/rar archives report
  `Solid = +`; nearly all are a single compressed block holding every
  file (one has 45,792 files in one 151 MiB block). The two rar files in
  that sample are not solid.
- **Methods seen in 7z:** LZMA2 with dictionaries from 96 KiB to 256 MiB
  (`LZMA2:48m`, `LZMA2:26` = 64 MiB), LZMA (`LZMA:24`), and chains with
  filters: `Delta LZMA2:28`, `LZMA:305m PPMD BCJ2` (one archive with
  several blocks using different methods). rar: `m3`.
- **Unpacked files do not carry the archives' times.** Of 240,875
  top-level members sampled across 120 archives, 240,354 have a
  different modification time in the loose tree than in the archive, 182
  are equal, 339 equal but for a time zone. So metadata must come from
  the loose tree, not from the archive.
- **Not everything is in an archive.** Comparing size and CRC-32 of
  every loose file against the archive directories: in one tree, 358 of
  383 directories are fully contained, 20 hold files that are not in the
  archive or differ (1,786 such files), and 5 archives fail their own
  integrity test.
- **Nested archives exist:** an archive member that is itself an archive,
  unpacked into a directory beside it.
- **Several archives can feed one directory** (`A.zip` and `A.rar` both
  unpacked into `A/`).
- **Hard links inside the loose tree.** 286,749 of one tree's inodes
  (14.4 GiB) have names in more than one of its directories, the result
  of an earlier byte-for-byte dedupe. 772 files (30 MiB) are also
  hard-linked to files outside the tree.
- **Names are not always valid UTF-8.** Treat names as bytes.

That collection is one small corner of the library it lives in. A
survey of the whole library (file names of about 7.6 million files, and
the member lists of about 8,000 sampled archives) decided which formats
section 6.2 supports. Most of the library is different in kind from the
measured collection: large packs of big media files, some seeded;
multi-volume sets; tar archives; disc images and compressed disc
images. For those, the survey gives presence and proportions only; the
measurements that matter (index sizes, seek costs) are still to be
taken (section 12). The design must not assume small files, or any one
format.

## 4. Architecture

refold is **not only a filesystem**. It is an engine with three faces:

- a **core library**, librefold, that knows objects, recipes, manifests, the store and
  the caches, and can produce the bytes of any object (section 4.4);
- a **command-line tool** over that library, which is where all work
  that changes anything happens (ingest, recompress, verify, index,
  materialize, garbage collection) and which can also read any object
  directly (`cat`, `extract`) with no mount at all;
- a **FUSE daemon**, a thin read-only face of the same library, for
  programs that need to see files at paths: media players, emulators,
  rsync, a torrent client.

The filesystem alone would not be the right shape. Everything that
decides what is stored is a deliberate, verifiable, batch operation with
a report and an exit status, which is what a CLI is for; a mount should
never be the place where data changes. And recovery must not depend on
a daemon or a kernel module: with the library and CLI, the store and
manifests stay usable on any machine, in a container, or in a script.
The library also lets other tools (a backup job, a deduplicator, a
collection manager) ask questions like "which stored objects does this
path depend on" without parsing anything.

The parts:

```text
            loose tree + archives
                    |
              [ ingest ]  --->  manifest + content store (durable)
                                    |
   archives (unchanged) ---> [ view daemon (FUSE, read-only) ] ---> mount
                                    |
                           index + block cache (regenerable)
```

- **Manifest:** the durable description of one view: every directory and
  file with its metadata and, for each file, where its bytes come from.
  Built once by ingest from a loose tree that exists.
- **Content store:** the bytes of files that no archive reproduces
  (section 4.3). With the manifest, the only things that must be backed
  up besides the archives.
- **View daemon:** a read-only FUSE filesystem serving one or more
  manifests under one mount point.
- **Index:** per archive, what is needed for random access (section 6).
  Derived; a cache.
- **Block cache:** decompressed data kept for a while, for formats or
  blocks where an index does not help. Derived; a cache.
- **CLI:** section 10.

### 4.0 Objects and recipes

The model underneath all of it. Every artifact is an **object**,
identified by a strong hash of its bytes: an archive, a disc image
inside it, one track of that image, a file inside the image's
filesystem, a FLAC encoding of an audio track. An object is either

- **stored**: its bytes are on disk (as an ordinary file such as an
  archive left in place, or in the content store), or
- **derived**: a **recipe** names a versioned, pure function and its
  input objects, and applying it yields exactly the object's bytes.

A manifest maps paths to objects. Any object may be presented as a file.

Recipes come in two classes, and the difference matters for safety:

- **Decoding recipes** (member of an archive, decompressed stream,
  sector range of an image, decoded FLAC audio, a patch applied to a
  base file). Deterministic by the format's specification.
- **Exact re-encoding recipes** (the deflate stream a particular encoder
  produced, a zip assembled around such streams, a disc image assembled
  from tracks). Deterministic only because the recipe pins one precise
  encoder behaviour (section 6.5).

Which objects are stored is a storage decision, separate from what is
presented, and it can change over time as long as every object stays
derivable from stored ones:

- **Unpacking** (sections 1 to 6.4): the archive is stored; the files in
  it are derived by decoding recipes.
- **Recompression** (section 6.5): a better encoding is stored (for
  a disc image a CHD, with FLAC for the audio tracks); the
  original image, and the original archive it was distributed in, are
  derived, byte for byte, so the archive can keep seeding while only the
  smaller encoding occupies the disk.

Both are the same graph with different leaves, and the graph may be of any
depth: an object that refold made is an object like any other, and can be
derived from smaller ones in its turn (section 6.5, "Recursion").
`restore` (section 10)
moves between them.

### 4.1 Sources of a file

In the terms of 4.0, the common unpacking case:

Each regular file in a manifest has exactly one source:

- `chain`: a path through layers (section 6.1) that ends in a byte
  range: for example "file F on disk" then "zip member M" then "ISO
  9660 file P"; or "file F" then "gzip stream" then "tar member M"; or
  "file F" then "CHD image, track 1 user data" and nothing more, which
  presents the decoded image itself as a file. Each step records what
  the layer needs to find its data again (member identifier, extent,
  track) and the size and checksum the layer itself records, if any.
- `stored`: the bytes are kept in the view's own content store, by hash
  (section 4.3).
- No source: the file is **residue** left loose on a normal disk, and is
  not presented by the view at all (section 4.3).

Hard links are one manifest inode with several names. An inode that also
has names outside the ingested tree (772 files in the collection of
section 3) cannot share storage with them through a FUSE mount. Ingest
reports each one and the operator chooses per view: leave it as residue
(the link survives, the file stays loose), or take it into the view (the
outside name becomes an independent file with the same content; the
manifest records the original link count).

### 4.2 Archive identity

An archive is identified in the manifest by its path, size, modification
time and a strong hash of its full content (taken at ingest). On open the
daemon checks size and time; a mismatch makes every file from that
archive return `EIO` and logs once, until `verify` or a re-ingest
resolves it. The full hash is rechecked by `verify`, not on every open.
Archive paths are stored relative to a configured root so that moving
an archive between the disks of a union (same union path) does not break
a view. (So far the store has the whole path, `refold/core/place.h`, for any
manifest that needs the archive; `locate` gives it a new one.)

### 4.3 Files no archive reproduces

Some files in a tree come from no archive: edited after unpacking, added
later, or belonging to an archive that is broken. Two ways to handle
them, chosen per view:

- **Content store (default for a complete view).** Their bytes are kept
  in a content-addressed store beside the manifest (one object per
  distinct content, named by its strong hash, verified on every read).
  The view then presents the whole tree and the loose tree can go
  entirely. The store is durable data like the manifest, not a cache.
- **Residue left loose.** The files keep existing as loose files, in the
  same union directory, on an ordinary branch. The union merges the
  directory from the view branch and the disk branch, so it still shows
  the complete tree. The view must never present a path that also
  exists as residue (ingest guarantees it; the daemon does not check
  other branches).

Directories exist in the view if the manifest has them, including empty
ones; their metadata comes from the manifest. With residue left loose
the same directory can also exist on a disk branch, and ingest must
leave its metadata identical there. (**To verify** per union
configuration, e.g. mergerfs `func.getattr=newest`: which branch's
directory metadata the union reports, and that rsync sees no change.)

### 4.4 The core library, librefold

The command-line tool and the daemon are both thin: they parse arguments
or FUSE requests, and call the core. Whatever decides which bytes an
object has is in the core and exists once, so the bytes that `verify`
checked are made by the code that serves them.

It has two parts:

- **The pure core:** parsing, splitting a container into its pieces,
  putting it together again, the recipes, and the decision that a
  conversion may commit. It opens no file, starts no thread, reads no
  clock and keeps no global state: input comes through an interface that
  reads a range of bytes, and output goes to one that takes them. That
  makes it deterministic, and small enough to prove (section 7.1).
- **The store and the caches**, which do the input and output for it.

No format or conversion code may be in the tool or the daemon. A build
check enforces it: neither may depend on a codec or a format library
directly, only on the core.

## 5. The manifest

Requirements, not a format (the implementer chooses; SQLite or a flat
sorted file with an mmap-friendly layout both fit):

- Lookup of a name in a directory and of an inode's attributes in
  O(log n) without loading the manifest into memory.
- `readdir` streams a directory in a stable order.
- Stores, per inode and per name, everything in section 5.1, plus a
  strong content hash for files and each file's source (section 4.1).
- Atomic replacement: a new manifest version becomes visible in one
  step; a running daemon picks it up on a signal or keeps the old one.
- A format version and the tool version that wrote it.
- Deterministic: ingesting the same tree twice gives the same manifest,
  so it diffs and tests cleanly.

### 5.1 What is recorded and presented

The rule: if a filesystem interface can report it, the manifest records
it at ingest and the view reports the same. Ingest records everything
the user running it can see and fails loudly on anything it cannot read
or does not understand; it never skips silently. Some data is visible
to root only (`trusted.*` and some `security.*` attributes): when not
run as root, ingest says in its report that these could not be looked
for, so "none found" is never confused with "could not look".

| Data | Recorded | Presented by the view |
|---|---|---|
| Names | exact bytes, any encoding | same bytes |
| File types | regular, directory, symlink, FIFO, socket, character and block device (with device numbers) | all; device nodes need the mount to allow them, off by default |
| Size | yes | yes |
| Mode | all 12 bits (setuid, setgid, sticky) | yes |
| Owner, group | numeric ids, and the names at ingest for reference | numeric ids; optional id mapping at mount |
| mtime | nanoseconds | yes |
| atime | nanoseconds | the recorded value (never updated) |
| ctime | nanoseconds | the recorded value (a FUSE filesystem reports its own) |
| Birth time | where the source filesystem has one (`statx`) | yes, through `statx` |
| Hard links | groups and link count, including links to names outside the tree | one inode per group; recorded link count |
| Inode numbers | original device and inode | the original number when it is unique within the mount, else a stable generated one |
| Symlinks | target bytes, owner, times | yes |
| Extended attributes | every namespace visible to root: `user.*`, `trusted.*`, `security.*` (capabilities, labels), `system.*` | yes, read-only |
| POSIX ACLs | access and default | yes, and enforced (`FUSE_POSIX_ACL`) |
| Other ACL schemes | as the xattrs that carry them (NFSv4, Samba `security.NTACL`) | yes, as xattrs |
| Alternate data streams | as stored by the SMB server (xattrs such as `user.DosStream.*`) | yes, as xattrs |
| Inode flags | `FS_IOC_GETFLAGS` and `FS_IOC_FSGETXATTR` (immutable, append-only, nodump, project id, ...) | yes, through the same interfaces, read-only |
| Sparse files | the map of holes and data | `SEEK_HOLE`/`SEEK_DATA` answer from the map; holes read as zeros without touching an archive |
| Allocated size | `st_blocks` | the recorded value |
| Directory size, link count | yes | yes |

What no FUSE filesystem can present, recorded where it can be read so
that nothing is lost to a later tool:

- **Shared extents (reflinks)** between files: FUSE has no `fiemap`.
  Recorded as groups of files sharing extents. `materialize` has the files
  of a group share again what is the same in them, in blocks of 64 KiB.
- **The device number** (`st_dev`): the mount has its own.
- **Directory entry order:** depends on the source filesystem's
  internals. The view uses a stable order of its own.
- **Filesystem-level state:** the type and the mount options of each source
  filesystem, compression among them, and the fs-verity digest of a file.
  Not recorded: whether the filesystem keeps checksums of its own, quotas
  and open file locks, which are not of the tree.

Security-relevant attributes need a decision at mount time, not at
ingest: whether `security.*` labels and capabilities are honoured or
only reported, and whether setuid bits and device nodes are live
(`nosuid`, `nodev` by default). See section 13.

`materialize` (section 10) rebuilds a loose tree from a manifest and can
set less than the view presents (a real filesystem will not let a tool
set ctime, birth time or inode numbers); it reports what it could not
set.

Inode numbers: stable for the life of a manifest and unique within the
mount. They need not equal the loose files' old numbers (mergerfs
may recompute inode numbers anyway), but names that
were hard links must share one, and the number must survive daemon
restarts (NFS exports of the union depend on stable file handles).

## 6. Formats and random access

### 6.0 Constant cost

To read k bytes at offset x, refold may decode at most C + c·k bytes,
where C and c are constants of the encoding and not of the object's size
n. Finding the place in an index may take O(log n). Layers on layers
(sections 6.1 and 6.5) have constants of their own, which section 6.5
says how to add up and limit. This holds for the first read of a
cold object, so the block cache does not count as a way to meet it: a
cache makes the second read cheap, not the first.

An encoding meets it in one of three ways:

- **Arithmetic:** stored members, raw images.
- **Independent blocks** of at most a fixed size.
- **Checkpoints** at a fixed spacing (section 6.3), for one long stream.
  They work for any coder, because its state has a fixed size: at worst
  the whole state is saved, a PPMD model for example. What varies is the
  size of the index, and that counts as stored bytes when encodings are
  compared.

The index is made when the object is ingested or converted, in the pass
that reads it anyway, never on the first read. It is a cache still: if it
is lost, one pass over the object makes it again.

A reader searches an index where it lies and never loads all of it, as an
index grows with its object. The formats that make a file again in chunks
share one form (`refold/chunk_table.h`): the table is in groups of 8 chunks,
each with a CRC-32, and a list says where each group begins. To open it, a
reader reads what is about all chunks. To find a chunk, it looks at some
places of the list and reads one group. That takes about 4 bytes a chunk
more than a table that is read whole, and 11 a file.

"Baseline" in the tables below, decoding a whole unit, is where the
implementation of a format begins, and is constant only for units of
limited size. A format whose units can be long is finished when it has
one of the three.

`read_cost_test` counts what a read of each function does: the steps of
the code, the bytes it copies and reads, and the memory. It compares an
object with one of eight times its size, and fails for a function that
it does not know. Its table says what still grows: the versions of
`unpack`, `unrar` and `unrar4` without checkpoints, which are for what is
short, decode all that is before a place, and `unrar`, `unrar4`,
`unxz`, `join`, `gather` and the functions of discs read their whole
index when they are opened. It tries some places of made-up objects, so
it finds mistakes and proves nothing.

**An index that is read whole has a largest size**, and its reader refuses
more. So opening such an object costs at most what the largest index does.
`read_work_test` holds each function to a limit for that. All of them take
fewer steps than one block of `gcz`, some tenths of a second. To read a
recipe and to check its hash is not in this.

| What is read | At most |
|---|---|
| A recipe | 8 MiB |
| Parts of `gather`, or of the members of `unrar` and `unrar4` | 65,536 |
| Blocks of `unxz` | 2^20 |
| Blocks of `gcz` | 2^22 |
| Pieces of `gamecube-disc`, runs of `cd-image` | 2^20 |
| Hunks of `chd-image`, each of 8 sectors; a CD has 56,000 | 2^21 |
| Blocks of `subchannel`; a CD has 28 | 65,536 |

An archive with more parts is planned in sections, which `join` puts
together (`ObjectPlan::Gather`). If a solid block of a rar has more files,
those behind the largest number are not found in it, and stay stored.

**An input of a recipe is opened when it is first read.** Each may be made
from others, so to open all of them would grow with the archive. A recipe has
the size of each input, which is all that `join` and `gather` need to know
of those that a read does not touch. To prove an object, its inputs are
all opened: they are all read then.

**The constant has a limit** (russ, 2026-12-28: "I suppose that _any_
constant big-oh isn't reasonable. I want to be able to use this as a
filesystem and access my files still. Slow is fine. Unusably slow is
not."). [How fast refold has to be](/docs/performance.md) has the
limits, with their reasons and what breaks them today. A form that
breaks one is not used. `read_work_test` holds each format to a limit on
the counted steps, and forms on forms too. The limits are what the formats
take now and some tenths more.

**A plan is held to the limits before it is stored.** `refold/read_time.h`
calculates the slowest read of an object through all its layers. It finds
the parts that each part is made from, as a reader does, and for each
format it has a rule for the steps of a part: so many for each byte that
goes in or comes out. It also has the time of a step on the reference
machine. `read_time_test` makes every form and counts: the calculated steps
are never fewer than the counted ones. Nothing is timed when a file is
stored, so the same file always gets the same form.

How long `deflate-pack` takes cannot be told from sizes. To make a stream
again, matches are searched for as its packer did, and 512 KiB of a short
pattern with a change now and then take a thousand times the work of noise.
So the record of each chunk says how much is searched, which is counted when
the chunk is checked, and the rule goes by that. It held for some 1,400 streams
of made-up contents, which were looked for to break it: at least 11% too much,
and mostly not over three times. The start of a stream counts as 1,000 of
those, or a zip of tiny files would be calculated too low. Version 2 of the
function had no such number, and is still read.

A record of `jpeg-pack` always had such a number: how many numbers its blocks
have. A block of plain grey is four bits or less in the photo and still has to
be coded, and a few bytes can stand for a block of 64 numbers. So the rule goes
by the blocks and their numbers too, and that of `jpeg-scans` by those of each
scan. They held for some 230 made-up pictures and 120 progressive ones, and for
most were about a third too much.

A read is one part of 256 KiB that the store checks, by a reader that has
nothing yet. What opening each object reads counts too, and so do the
records of chunks. The parts that one call of a layer needs are made on four
cores at the same time, as many as the reference machine has. Calls after
another, and parts of more than 16 MiB, wait for each other.

If a read would take too long, layers of it are packed in the general way,
in blocks of 8 MiB, or kept as they are if that was not enough: any that
alone takes too long, and then as many as it needs of those that take the
most, the lowest first.

**Each store may have limits of its own** (russ, 2026-12-28: "Like an
administrator sets the time bounds themselves"). `refold limits` shows and
changes them. They are in the file `limits` of the store, one in a line, and
what the file does not name is as usual: `open 10s`, `play 5s` for sound and
films, and `cores 4`. All that packs files into the store keeps them:
`recompress` and `upgrade`. (`ingest` chooses nothing but checkpoints, for
which it has flags of its own.) A read never looks at them, so what is stored
stays readable whatever they are. A change says nothing about what is stored
already, and starts no work. But `upgrade` tries again what other limits held
back.

**The seconds are those of the machine that reads.** `refold:benchmark` reads
made-up files of each format on it, compares the processor time with that of
the reference machine, and notes in `limits` how much longer each function
takes: `takes sound 2 0.64`. The calculation takes that into account, and is
still a calculation: nothing is timed when a file is stored. The numbers are
rounded up in steps of a quarter, so another run seldom changes a form. If
the runs of a format differ much, nothing is noted. A function that was not
measured counts as the slowest of those that were. It is a program of its
own, because only what the tests use can make files of every format.

The times of a step were measured on the reference machine while other
programs kept both threads of each core busy. Two threads do at most 1.3
times the work of one, by Intel's account, so the calculation takes 0.7 of
those times. On such a busy machine reads take longer than the limits say.

Not looked at yet: what the store makes already from an object that is
upgraded, an object of the plan that the store has already in a slower form,
and a 7z of PPMD that hardly shrinks (below), which is taken for LZMA.

Such a read of the largest chunks took so long (2026-12-28, one processor,
made-up data; a slower machine of BuildBuddy took up to 6.7 s for
`rar4-pack`):

| Form | Seconds | Million steps |
|---|---|---|
| `rar4-pack` with PPMd | 0.9 to 4.6 | 800 |
| `rar4-pack` without | 2.9 to 4.1 | 650 |
| `unrar4` with checkpoints: PPMd that does not shrink | 4.1 to 5.5 | 2,190 |
| `sound` | 1.3 to 2.5 | 910 |
| `unxz`, a block of 64 MiB | 1.0 to 1.2 | 390 |
| `deflate-pack` | 0.3 to 0.4 | 120 |
| `lossless-tiles` | 0.7 | 380 |
| `unpack` with checkpoints: LZMA that hardly shrinks | 2.7 | 830 |
| `unrar` with checkpoints: RAR 5 that does not shrink | 1.4 to 1.6 | 1,090 |
| `jpeg-pack`, small level; real photos took 2 to 3 (section 6.5) | 1.8 | 490 |
| `h265-pack`; real films took 1.2 to 2.5 (section 6.5) | 0.7 to 0.8 | 310 |
| `h264-pack`, which nothing chooses yet | 0.5 | 220 |
| `h264-fast-pack` | 0.2 | 50 |
| `h265-fast-pack`; real films took 0.2 to 0.5 (section 6.5) | 0.1 to 0.2 | 52 |
| `sensor-picture`, `lens-picture` | 0.4 | 110 |
| `gcz`, blocks of 4 MiB | 0.2 | 110 |
| `jpeg-pack`, quick level | 0.6 | 115 |
| `jpeg-scans` over `jpeg-pack`, small level: 18 megapixels | 5 to 13 | 520 |
| `deflate-pack` over `sound`: a WAVE file in a zip | 2.4 to 2.5 | 1,210 |
| `deflate-pack` over `h264-fast-pack`: a video in one | 1.3 to 2.1 | 480 |
| `deflate-pack` over `h264-pack` | 3.1 to 4.5 | 2,200 |
| `rar4-pack` over `sound`: a WAVE file in a RAR 4 | 1.5 to 3.7 | 1,250 |
| `rar4-pack` over `h264-fast-pack`: a video in one | 0.4 to 1.1 | 1,450 |
| `rar4-pack` over `h264-pack` | not measured | 4,420 |

Any other takes fewer steps than those of `gcz`, but `adpcm` 230 million
and `adx` 370 million.
A 7z of PPMD at its strongest setting that hardly shrinks takes 12 s
(section 6.3), as shorter reads would need checkpoints larger than it. A
whole photo of 18 megapixels, of 8.8 MB, opens in 8 s on one core and in
2.2 s on four; with the small level it took 28 s and 8.5 s. A progressive
one of 4 MB takes 7.6 s and 2.4 s; with the small level a read at a new
place was over the 5 s where its scans are coarse, as the store reads 256
KiB at once and that is much of the picture; the steps are those for one
byte. An archive over sound or video can be over it too: one chunk of an
archive lies on some chunks of what it holds. Archives in archives
multiply this once more for each layer, up to 8 deep. Such a plan is
changed as above. The chunks that one read needs are made on several
processors at once, which the times in this table are without.

### 6.1 Layers

A source is a chain of layers. Each layer turns something below it into
something above it, and layers nest in any order and to any depth (a zip
holding an ISO holding a tar.gz). The kinds:

| Kind | Turns |
|---|---|
| Stream codec | a byte stream into a byte stream |
| Container | a byte stream into named members |
| Join | several files into one byte stream |
| Disc or disk image format | a file (or several) into a sector-addressed image and its tracks |
| Filesystem in an image | an image into named members |
| Partition table, virtual disk format | a disk image into partitions; a file into a raw disk image |

A layer implementation provides: a probe, listing (for ingest),
sequential decode (the baseline), and, where the format allows, random
access. The daemon and CLI compose them; a read at the top becomes reads
of byte ranges at each layer below.

**Formats are recognised by content, not by file name.** Extensions lie
and many formats share one. In the surveyed collections most files named
`.iso` are not ISO 9660 at all (console disc images with their own
layouts, or the bare data track of a disc whose audio tracks sit beside
it), `.img` is usually a CloneCD image, `.bin` can be anything, and a
`.cbr` is sometimes a zip. Each layer supplies a probe; ingest records
which layer it chose, and the operator can override it.

Two consequences of the model:

- **The decoded form of any layer can itself be a view file**: the
  `.iso` inside a `.chd` or `.cso`, the `.tar` inside a `.tar.gz`, the
  `bin`/`cue` pair of a CHD. A program that needs the plain image reads
  it from the view while only the compressed original is stored (and
  seeded). Acceptance for every such layer is byte equality with the
  reference tool's output for that format.
- **A manifest can be built from the source alone**, when there is no
  loose tree: `ingest --from-source` takes names and metadata from what
  the format records (tar headers including pax times, xattrs, ACLs and
  sparse maps; Rock Ridge owners, modes and symlinks; zip extra
  fields). What a format does not record is absent or defaulted, and the
  report says which. With a loose tree, the tree's metadata wins, as
  before.

### 6.2 Supported formats

The supported set is what a survey of one large real library found, at
the top level and inside other containers (a census of every file name,
then the member lists of about 8,000 archives sampled across all
collections). Everything else that was considered is kept in section
6.6 as future work. "Baseline" means whole-unit decode into the block
cache; every format gets it first, and the faster schemes below are
optimisations that must be provably equivalent (section 7).

**Stream codecs**

| Format | Random access |
|---|---|
| gzip, zlib, raw deflate | checkpoints with 32 KiB windows (the well-known zran scheme); windows can be sparse as in 6.3 |
| bzip2 | independent blocks (at most 900 KiB): an index of block bit offsets |
| xz, lzma | xz with several blocks: by block. A single large block, and the legacy `.lzma` format: sparse checkpoints (6.3) |
| zstd | independent frames or the seekable format: by frame. One large frame: window checkpoints, sparse as in 6.3 |
| compress (`.Z`, LZW) | baseline; the dictionary resets when it fills, so an index of reset points is possible if a large file needs it |

**Containers**

| Format | Random access |
|---|---|
| zip: stored | member offset + file offset. About half of all zip members surveyed are stored |
| zip: deflate, deflate64, bzip2, lzma, ppmd, and the legacy shrink and implode methods | per member, with the codec's scheme for large members; legacy methods baseline only |
| 7z, non-solid (about half of those surveyed) | per member, as zip |
| 7z solid, LZMA / LZMA2, Deflate, Deflate64 | sparse checkpoints (6.3) |
| 7z with BCJ, ARM64, Delta filters | filter state is a few bytes plus position; part of the checkpoint |
| 7z BCJ2 (four streams) | sparse checkpoints, with the state of all four decoders |
| 7z PPMD | checkpoints where the model begins anew (6.3), as elsewhere they hold all of it, up to its memory setting |
| rar (RAR4 and RAR5), stored (`m0`) | member offset + file offset |
| rar (RAR3 to RAR5), compressed, solid or a long member | sparse checkpoints (6.3), those of PPMD in RAR3 as for 7z |
| rar (RAR7, or RAR5 with a dictionary above 1 GiB) | not unpacked |
| tar (ustar, GNU, pax, with long names), cpio, ar | members are contiguous and uncompressed: member offset + file offset. All the cost is in the stream codec underneath |
| lha / lzh (`-lh0-`, `-lh5-`, `-lh6-`, `-lh7-`) | per member, baseline |
| cab (MSZIP, LZX) | per folder, baseline |
| arj | per member, baseline |
| nested source | the inner source is a virtual file served by the same machinery, with its own index |

tar has no directory: listing one means reading it end to end, and for
a compressed tar, decompressing all of it. (In the survey, listing a
single multi-hundred-gigabyte tar had to be abandoned.) Listing a tar
is therefore an indexing pass whose result is kept, never a casual
operation.

Composite formats are chains of the above and need only recognition:
`.deb` (ar holding tar.gz, tar.xz or tar.lzma), `.rpm` (header plus a
gzip- or xz-compressed cpio), `.tar.gz`/`.tgz`/`.tar.bz2`/`.tar.Z`,
`.cbz`/`.cbr`, `.jar`/`.apk`/`.epub` and office documents (zip), `.msi`
(cab streams inside a compound document), `.zipx` (zip with newer
methods).

**Joins**

| Format | Random access |
|---|---|
| split files (`.001`, `.002`, ...) of any format | arithmetic: which piece, which offset |
| multi-volume rar (`.rar` + `.r00`..., `.partN.rar`), stored: the usual form of scene releases | arithmetic over the volumes' data areas, no decompression: a seeded release serves its media file directly |
| multi-volume rar, 7z or zip, compressed | as the single-volume format over a join |
| cue sheets with several `bin` files; `gdi` with its tracks | arithmetic over the track files |

Sets of 2 to nearly 100 volumes are common. A set is one source made of
several files: its identity (section 4.2) covers every piece. A piece that changes
or goes missing after ingest fails the whole source. A set that is
incomplete when it is ingested is a damaged container (section 6.7).

**Disc images**

| Format | Random access |
|---|---|
| raw images: `iso` (2048-byte sectors), `bin`/`cue`, CloneCD `img`/`ccd`/`sub`, `mdf`/`mds`, `nrg`, `cdi`, `toc`, BlindWrite | arithmetic: 2352-byte sectors hold 2048 or 2336 user bytes at a fixed offset; track boundaries and subchannel files from the descriptor |
| bare data track + audio tracks as separate files (wav, or lossless-compressed: FLAC, Monkey's Audio, WavPack) + cue | arithmetic over the track files, through an audio decoding recipe for compressed tracks (section 6.5) |
| CHD | fixed-size hunks compressed independently (zlib, LZMA, FLAC, Huffman, zstd; CD codecs split data and subcode) with a hunk map: by hunk. Parent/child CHDs: follow the chain |
| CSO | fixed-size zlib blocks with an offset table: by block |
| GCZ, RVZ, WBFS | block- or chunk-based with tables; RVZ regenerates removed padding deterministically: by block |
| PBP (disc images inside) | block-compressed with tables: by block |
| DMG | chunk table (zlib, bzip2, ADC, raw, zero): by chunk |
| ECM (found inside archives) | removes and regenerates sector error-correction data; a sequential format, so an index of record offsets |
| virtual disks: VHD, VMDK (found inside archives) | the format's block map; presented as the raw disk image. Filesystems inside them are future work (6.6) |
| WIM (found inside disc images) | chunked resources (XPRESS, LZX): by chunk |
| console package and cartridge formats: NSP, XCI, NSZ, NCA; ZArchive (`wua`); CIA, 3DS; NDS; PKG | container structure parsed where it is in the clear (partition tables, file tables, compressed blocks: by block); encrypted content is passed through as stored bytes, not decrypted |

**Filesystems in images**

| Format | Random access |
|---|---|
| ISO 9660 with Rock Ridge and Joliet; UDF | files are extents of sectors: extent offset + file offset (multi-extent files: a list). All the cost is in whatever holds the image |
| HFS, HFS+ (inside DMG, with or without an Apple partition map) | extent lists from the catalog; HFS+ compressed files: baseline per file |
| disk images of 8-bit and 16-bit computers with a simple filesystem (Commodore D64/D81/T64, Atari ATR, Atari ST and MSA, Amiga ADF and DMS, ImageDisk, D88, generic `dsk`/`ima`) | small enough for the baseline; parse the directory, serve from the decoded image |

FUSE passthrough of file data to the kernel is possible only when a view
file is, byte for byte, one whole file on disk (which is then not worth
a view). All other reads go through the daemon.

Most image formats were designed for random access, so they are cheap,
and stored members of zip and rar are free. The expensive cases are
long single compressed streams: solid 7z and rar, and large tar files
written as one compressed stream. Section 6.3 is about those.

What the survey says about priorities (shares of what was sampled, not
of bytes):

- zip dominates by count; half its members are stored, and about four
  in ten zip files carry the TorrentZip mark, which matters for exact
  re-encoding (section 6.5).
- 7z is half solid, almost entirely LZMA or LZMA2; BCJ2 chains are a
  noticeable minority; PPMD and Delta are rare.
- rar is mostly compressed (`m3`, `m5`); about one member in eight is
  stored; multi-volume sets are common.
- Patches found, loose and inside archives: IPS, BPS, UPS, PPF, APS,
  xdelta (VCDIFF), bsdiff. They are the transformation recipes of section 6.5 to
  support first.
- Encrypted members exist (zip AES, 7z AES). Without a key they are
  opaque stored bytes, which is always correct; decryption is future
  work.

Fidelity notes that ingest must respect:

- A disc image is more than its filesystem: audio tracks, subchannel
  data, mixed-mode layouts, boot areas, data outside any file. A view of
  the files inside an image does not replace the image; presenting the
  decoded image as a file does.
- One image can hold several filesystems or several views of one
  (ISO 9660 with both Joliet and Rock Ridge names, UDF bridge discs,
  multi-session discs). Ingest names which one a view uses.
- tar and zip can hold the same path more than once, absolute paths and
  `..` components. A member is identified by its position in the
  archive, never by its name alone, and ingest refuses or maps unsafe
  names explicitly.

### 6.3 Sparse checkpoints for long streams

The technique applies to every dictionary coder (deflate, LZMA, zstd,
lz4): what differs is the window size and the decoder state to save. It
is described and measured here for LZMA in a solid 7z block, the hardest
case because the window is largest; a `.tar.xz` written as one block is
the same problem.

In a solid block all files are one stream. To start decoding in the
middle, a decoder needs its state at that point and the dictionary: the
last D bytes of output, where D is the dictionary size (16 MiB to 305 MiB
in this data). Storing full windows is hopeless. But later data does not
read the whole window, and which bytes it reads is known exactly from
the stream. So:

- Choose checkpoint positions in the block's output, every S bytes.
- A checkpoint holds:
  1. the decoder state: probability tables, range coder registers, the
     four rep distances, the state machine value, the previous byte, the
     input position (and for LZMA2 the chunk position; for filters their
     state);
  2. the **needed bytes**: exactly those output positions before the
     checkpoint that decoding from this checkpoint to the next one
     reads. "Reads" means every dictionary read: match copies and the
     matched-literal lookups at the rep0 distance.
- To serve a read at output offset x: take the last checkpoint at or
  before x, restore state, place the needed bytes at their positions in
  the dictionary buffer, decode forward to x. Bytes the segment itself
  produces are regenerated, so copies of copies need nothing extra.
- Decoding past the next checkpoint: begin anew from that one. A decoder
  lacks the older bytes that the next segment needs, so each segment is
  decoded for itself.
- The whole index is a **cache**: one sequential pass over the block
  produces every checkpoint, since the decoder sees each read as it
  happens. There is no smaller durable form worth keeping: a list of
  byte ranges without the bytes can only be filled by decoding from the
  start, which is the same pass that rediscovers the ranges.

**Measured** on the content of one solid 7z archive (45,792 files,
1,027 MiB unpacked, one solid block, 64 MiB dictionary):

| checkpoint every | checkpoints | full windows | needed bytes | of unpacked | separate ranges |
|---|---|---|---|---|---|
| 16 MiB | 64 | 4,000 MiB | 122 MiB (113 MiB distinct) | 11.8% | 1,462,487 |
| 64 MiB | 16 | 1,024 MiB | 58 MiB | 5.6% | 736,858 |
| 256 MiB | 4 | 256 MiB | 9.5 MiB | 0.9% | 133,996 |

- The ranges are short (about 80 bytes on average) and scattered:
  rounding to 4 KiB pages would need 436 MiB at 64 MiB spacing. Store
  byte ranges, not pages.
- Counts are before compressing the index; the bytes are file content
  and will compress.
- **Caveats:** one archive; and the stream measured was the archive's
  content recompressed with `xz --format=lzma` at the same dictionary
  size (157 MiB against the original 151), because the measuring tool
  reads a bare LZMA stream. The reference pattern of 7-Zip's own encoder
  is close but not identical. The first implementation milestone
  repeats this on real 7z streams across the whole set.
- Method: a small LZMA decoder with a hook in the one function every
  dictionary read goes through, counting per checkpoint spacing the
  distinct earlier positions each segment reads.

Policy for when to checkpoint (`refold/checkpoints.h`):

- What a reader waits for is time, and the same number of bytes takes some
  LZMA streams 15 times as long as others: mostly the packed bytes cost it.
  So a segment ends when it takes about 4 seconds of a processor core, by an
  estimate from its packed and unpacked bytes and the method, and at 128 MiB
  of output at the latest. Both are settings of ingest.
- A block that is within both gets no checkpoints: the baseline decodes it in
  one go. Most blocks in the measured collection are this small.
- A PPMD model begins anew whenever its memory is full, and a checkpoint just
  after that holds next to nothing, while one of the whole model may be
  larger than the packed bytes that it saves decoding. So a segment ends at
  such a place, once it is half as long as it may be, and only a segment that
  takes 4 times the limit ends anywhere else.
- RAR 3 and 4 go back and forth between PPMD and LZ, and may use a model again
  long after: each of many small files ends a block. So a segment that used
  the model waits for it to begin anew, wherever it could end, and one that
  did not does not wait. A checkpoint outside of PPMD has the model only if
  the segment behind it uses it. How long a segment takes is counted for each
  method by itself, as PPMD is many times as slow.
- Ingest makes the checkpoints once it knows which blocks the tree needs, and
  that the store does not have them.
- LZMA2 note: its chunks can reset decoder state or the dictionary, and a
  checkpoint at a dictionary reset would need nothing at all. The index is
  small without that, so refold does not look for such places.

**Measured** on 2026-12-28 with the above settings, on a cloud machine with 4
cores of which 2 to 4 were at work: "source" is the first 400 MiB of the
source of Linux 6.12 as a tar file (200 MiB for PPMD with 192 MiB), and
"packed" is 34 to 90 MiB of what `xz` had made of it, which hardly shrinks. A
read is from a checkpoint to the end of its segment, with nothing cached. The
index is packed with xz, as refold stores it.

| method | data | longest segment | longest read | index, of the archive |
|---|---|---|---|---|
| LZMA, 64 MiB dictionary | source | 128 MiB | 1.2 s | 3.0% |
| LZMA, 64 MiB dictionary | packed | 44 MiB | 2.7 s | 0.06% |
| Deflate | source | 128 MiB | 1.0 s | 0.01% |
| PPMD, order 6, 16 MiB | source | 109 MiB | 1.4 s | 0.08% |
| PPMD, order 6, 16 MiB | packed | 3 MiB | 1.8 s | 0.04% |
| PPMD, order 32, 192 MiB | source | 18 MiB | 2.7 s | 0.12% |
| PPMD, order 32, 192 MiB | packed | 10 MiB | 12 s | 0.01% |
| RAR 4, LZ (`-m3`) | source | 128 MiB | 0.6 s | 0.5% |
| RAR 4, LZ (`-m3`) | packed | 96 MiB, all | 1.1 s | none |
| RAR 4, PPMD (`-m5 -mct+`) | source | 17 MiB on average | 1.3 s | 0.25% |
| RAR 4, PPMD, order 32, 128 MiB | packed | 7 MiB on average | 5.5 s | 0.02% |
| RAR 5 (`-m3`), 128 MiB dictionary | source | 128 MiB | 0.9 s | 4.2% |
| RAR 5 (`-m5`), 512 MiB dictionary | source | 128 MiB | 1.0 s | 6.5% |
| RAR 5 (`-m1`), 128 MiB dictionary | packed | 96 MiB, all | 1.5 s | none |

With PPMD checkpoints at a fixed distance instead, the index of the first
400 MiB took 56% of the archive at 64 MiB, with reads of 3.2 s, and 27% at
128 MiB, with reads of 8.8 s (order 6, 16 MiB). With order 32 and 192 MiB on
packed data the model begins anew every 12 s; an index with shorter reads
would be many times the size of the archive.

### 6.4 Block cache

- Holds decompressed blocks or members for the baseline path, and may
  hold recently decoded segments for the checkpoint path.
- On disk, not in RAM: a configured directory, best on storage outside
  any parity scheme and outside the backup, with a size limit and
  least-recently-used eviction.
- Entries are written to a temporary name and renamed when complete and
  checked; a partial entry is never served.
- Concurrent readers of the same block wait for one decode, they do not
  start a second.

### 6.5 Recompression: deriving originals from a better encoding

**Choosing the encoding.** The ratio decides: the default is the
strongest compressor there is for the content (russ, 2026-12-26). For each kind of content
refold tries several candidates and keeps the smallest that passes the
round trip, however long encoding takes. That means strong settings,
large dictionaries, a codec made for the content where there is one
(audio, images, machine code), and similar objects compressed together,
also across archives. A slow decoder is no reason against a candidate, up to
the limit of section 6.0. A decoder that has to start at the beginning is:
each candidate is measured
with the blocks or checkpoints that make its reads constant (section
6.0), index included. It also has to run in the memory that the operator
allows (goal 7). One whose cost is extreme, in time or in memory, is not
taken or dropped on refold's or an implementer's own judgement: its
numbers go to the owner, who decides. Which candidates to try is settled
by measurement. The sound of disc images has a form of its own, below.

The use case: old formats compress badly. A CD image with audio tracks,
distributed as a zip, is mostly raw PCM that deflate barely shrinks,
while a lossless audio codec removes a third or more of it. The owner
wants to store the FLAC, and still have the exact original image and the exact original zip
(for seeding, and for hash-verified preservation sets).

**The image** is the easy half. Only decoding must be deterministic, and
it is: raw CD audio sectors are exactly the decoded samples; the sync,
header and error-correction bytes of data sectors are regenerated from
the user data, with exceptions stored for discs where they are
deliberately or accidentally wrong; the track layout comes from the cue
sheet.

**Discs are stored as CHD, with FLAC for the audio, for now** (russ,
2026-12-26: "For now let's use CHD for stored discs, and accept FLAC").
CHD with its CD codecs already does all of the above. This is an
exception to the strongest-compressor default: other audio codecs can be
smaller than FLAC, and small independent hunks cost ratio. What it gives
is an existing format that other tools read, and reads of constant cost
by hunk (section 6.0). Within it the default holds: the strongest of
CHD's own codecs and settings, by measurement. What a CHD does not carry,
such as the text of the cue sheet and how the tracks were split into
files, is stored beside it, so that the original files come back byte for
byte. So is what it carries badly: subchannel data is much smaller in an
encoding of its own. The CHD that has it inside, which chdman can read,
is then derived from the two (see "Recursion"). An image for which that fails the round trip stays stored. The
encoding is a recipe like any other, so a later one can replace it.

**Where another form is smaller, it takes the place of the CHD** (russ,
2026-12-27, asked "Store discs in a smaller form than CHD, where it saves
space?", chose "Yes, use whichever is smaller"). That form is what the
sectors hold, taken apart by its kind: the data, which is what an .iso has,
the sound, the rest, and a record of what each sector is. So the data is
packed in blocks of up to 64 MiB, and not in hunks of 19 KB, and what lies
in it can be planned in turn. In exchange a read in a new place unpacks more.
A disc of 60 MB of data took 15.6 MB, and 21.7 MB as a CHD. An image that no
sheet describes is always stored so. Of one with a sheet both forms are made,
and the smaller is kept. An image that begins with
sound and has data too is not taken apart yet, and stays a CHD.

**The image of a data disc** (ISO 9660) is stored as its files, in the order in which
they lie, and what is between them (`refold/iso_plan.h`). Each file is planned as a
loose one is: sound, videos, photos and archives get their forms, and a file of 4 MiB
or more is an object of its own, which other discs and archives with the same file
share. The directories are only read to find the files (`refold/iso_image.h`), so a
damaged one costs room and never a byte. The image is packed whole too, which takes that
time twice, and the smaller of the two is kept. This holds for the data track of a CD
image too, if its data has no gaps: sound or film of Mode 2 Form 2 between the files, or
a damaged sector, is kept apart from the data, and then the directories speak of other
places than those in it. Such data is packed as it is.
By itself it saves little: three images of 150 MB took 0.2% (an installer), 0.3% (the
data of two games) and 0.7% (programs) less than the same images packed as they are
(2026-12-28). Not read yet are UDF without ISO 9660 beside it, and files that are
interleaved. The names are those of the primary volume, and only say which files are
packed beside each other.

**Sound** of 16 bits, in one channel or two, is stored under a model of our own, from
a WAVE file, from the sound of a disc's image and from a disc that has nothing else.
What else is in a WAVE file is packed as other files are. It takes the place of FLAC,
which was accepted "for now", because it is smaller; if xz makes sound smaller still,
as of music that repeats a short piece, it is packed, and so are the WAVE files of an
archive together, if they are nearly the same. The model (`refold/sound_model.h`)
foresees each sample from the 16 before it, from 16 of the other channel around it,
and from four stretches long before it that are like this one, with weights that are
solved for every 32 samples. Three filters over the last 2,048, 256 and 32 samples
look for what is left. Only how wrong all of that is gets coded, in choices with
chances that learn. The packer looks for the stretches and writes where they are, so
how it looks may change. A recording that was made louder leaves values out: those
that there are get numbered, and the numbers are what is stored.

This uses floating point by the rules of section 6.8, mostly of 64 bits: with 32 the
weights of sound without high notes cannot be solved for. A chunk is 6 seconds
of a CD, and a read in a new place makes a whole one, which takes about 1.5
seconds. Chunks twice as long take up to 1% less, but made a read of a WAVE file
in a zip take over 3 seconds. To pack a chunk takes about 6 seconds of one
processor. With chunks twice as long, on 16 public recordings of 30 seconds, of
bands, drums and pianos, the records took 84.2% of what FLAC takes at its
strongest preset (2026-12-28). On the 11 of them that the others were tried on
too, it was 85.4%, Monkey's Audio at its "insane" level took 94.8%, and Sac at
its normal one 83.7%, which takes 6 times as long to read and may compute
something else on another machine.

For the deep archive (section 6.7) `sound-deep` stores the same samples with another
model (`refold/sound_deep_model.h`). Four models foresee each sample, which differ in
how far they look back and how fast they forget; three of them copy what was left of
the stretches that are alike. What they say is weighed, and each of them has a say in
how likely every choice is that the sample is written as. A chunk is three minutes of
a CD, which is all of most songs, since a chunk that begins anew has all to learn.
On four public recordings of 30 seconds the records took 1.3% (piano) to 4.8%
(drums) less than the normal ones, and on three minutes, a whole chunk, 1.5% (piano)
and 10.9% (drums) less. To make or read the samples takes 3 to 8 times as long as they
play, by the machine. To look for the stretches takes the longest, as each is looked
for in all before it: 25 minutes for a whole chunk, and 54 for the longest that there
is, the last of a recording, which may have half as many samples more. All of them
came back exactly (2026-12-28).
How a sample is split into choices is proven
(`refold/core/proof/sound_split_proof.cc`), and integers compute the same bytes.

**Sound that a game has packed** for the PlayStation family (ADPCM of 4 bits,
also named VAG) is stored as `adpcm` (`refold/adpcm_pack.h`). A frame has a
filter, a scale, and 28 numbers of 4 bits for how wrong the filter was. The
reader computes the sound that comes out, foresees the next sample from it as it
does for other sound, and from that how likely each number is
(`refold/adpcm_model.h`).

Games keep such sound in files of their own kinds, mostly without a name for it,
so it is looked for in all bytes that have no better form, by what frames look
like (`refold/adpcm_find.h`). The sound of all files of an archive or a disc
goes into one record, but a file with 4 MiB of it or more gets its own, which
others with the same file share. Sounds that are there twice behind each other
go in once, from 64 KiB on: who reads a repeat makes a chunk for it, so shorter
ones would make a read slow. Other data may look like sound, and a record does
not see files that are nearly the same: if it is not 2% smaller than the same
bytes packed, all stays as it was.

Of three public recordings of 514 kB in this form (drums, a piano and speech)
the records took 25%, 33% and 18% less than xz (2026-12-28). A chunk is 256 KiB,
and a read at a new place makes one, in about half a second. With one chunk for
the whole file they were 0.5% smaller. Not known yet is sound whose channels
take turns in a file: it is taken as one sound, and gets less from it.

**CRI ADX**, which games for many machines have, is stored as `adx` under the
same model (`refold/adx_model.h`). Its filter is the same for a whole sound, and
a frame has a step of two bytes. It is found by its header
(`refold/adx_find.h`). All sounds with the same filter and as many channels go
into one record. The two channels of a sound foresee each other. Of five public
recordings that FFmpeg packed so, the records took 26% (drums), 32% (a piano)
and 20% (speech) less than xz, and in two channels 21% (a piano) and 24% (drums)
less (2026-12-28).

Not known yet are samples of 8 or 24 bits, more than two channels, and sound
that is compressed in another way, such as FLAC or Monkey's Audio, which stays
as it is.

**The archive** is the hard half. A zip's bytes depend on exactly how
each deflate stream was encoded, so decoding and compressing again does
not give the same file. Split it:

- the **container** (local headers, central directory, order, extra
  fields, comments, data descriptors) is small: stored verbatim as a
  skeleton with holes where the compressed streams go;
- each **compressed stream** is made again from what it unpacks to and a
  *record* of its packer's choices, or stays stored. preflate, a library,
  predicts what zlib would have done at each step, and the record is
  where the packer did otherwise (decided 2026-12-27, by measurement:
  `third_party/preflate/README.md`). For zlib, and so for TorrentZip, it
  is next to nothing: a known deterministic packer needs no way of its
  own. For 7-Zip, libdeflate and zopfli it is 1 to 7% of the stream. A
  stream whose record would be more than half of it stays packed, and so
  does any other method than deflate.

The archive is then three objects: the **contents**, which are all that
the members unpack to, the stored members and the skeleton, one after
another; the record; and, from these two, the packed streams. The archive
is gathered from the contents and the packed streams. The contents are
planned by what they are: a disc image among them becomes a CHD, an
archive among them is planned in the same way, and all the rest is packed
together as an `.xz` file in blocks of 64 MiB: in the order of the archive,
and within a block like beside like, so that who reads the archive from
front to back decodes each block once. The files of a GameCube disc are packed
in the same way. Each block is packed by LZMA in the best of three ways: with
xz's own settings, with those and the filter for x86 code, or with settings for
data of 8-byte units (lc=1, lp=3, pb=3). A block of up to 128 KiB is packed in
all three. For a longer one a sample from all over it chooses: a quarter of it
up to 1 MiB, and a sixteenth of what is longer. On 250 blocks of 128 KiB to 1
MiB from pictures, source code, programs and sound, that made at most 0.05% more
of each kind than packing them in all three ways, in 53 to 65% of the time
(2026-12-28). Data that is very regular can come out much larger: 400 KB of
numbers in equal steps took 38 KB instead of 21 KB.

These were chosen by measurement (2026-12-28), on 3,030 MiB of files of four
real GameCube discs. Samples of each kind of file were packed with nine
compressors or settings (`refold/packing_ways.h`):

| Way | Packed to |
|---|---|
| xz's own settings | 48.10% |
| lc=1, lp=3, pb=3 | 47.03% |
| The best of eight xz settings for each kind of file | 46.95% |
| zpaq at its strongest | 44.81% |

zpaq takes 11 times as long to pack, and as long again to read. It is not used.
The filters for PowerPC code and for differences saved nothing on these discs.
A file of 4 MiB or more is an `.xz` file of its own, so that the store has
it once however many archives have it, unless those of one block take over
1% less together: then some are nearly the same. An archive with such a file
is taken apart even if it saves nothing by itself, as long as it takes no
more than a thousandth more. Each such file is an input to open, which takes
some 5 ms.

For the deep archive (section 6.8) all that is packed so is also packed by
`general-deep-pack`, and the smaller form is kept. It is a context-mixing model of our
own (`refold/general_model.h`): each of 88 contexts, such as the last bytes, the bytes
above in a table, words, or the place in an instruction of x86, remembers which bits
came after it, and sets of weights that learn as they go mix what they say. Calls in
code of x86 and PowerPC are written as places first, if a sample gets smaller by it.
On 16 public samples of 256 KiB each, together 4.19 MB (2026-12-28):

| Way | Bytes |
|---|---|
| `general-deep-pack` | 1,039,659 |
| zpaq at its strongest | 1,259,595 |
| kanzi at its strongest | 1,330,646 |
| The best of eight xz settings | 1,390,924 |
| bsc-m03 | 1,466,764 |
| PPMd of the best order | 1,494,939 |

The contexts were chosen on these samples, so other data may gain less. paq8px took
968,375 bytes, but its license, the GPL, does not allow refold to link it. It takes
about 90 us for each byte, both ways, so a GB takes about a day.

A chunk is 256 MiB, and nothing is learned from one for the next. A read makes a whole
one, in at most 1 GiB for what the contexts remember and twice the chunk. Up to 1 GiB of
chunks that were read is kept, as objects may be read in turn, such as those of a disc
whose sectors are of two kinds. A chunk says
how much memory it needs, so another choice needs no new version. More would help
large chunks: on 2 MiB of two files, a table with as little for each byte as 1 GiB has
for 256 MiB took 329,672 and 335,531 bytes, one with four times as much 313,748 and
319,025, and one with 64 times as much 295,027 and 300,084. xz took 405,772 and 473,288.

**What Deflate packed in any other file** is found by looking through the whole
file for the headers of gzip, zlib and PNG (`refold/deflate_find.h`), so a
`.tar.gz`, a PDF, a pack of Git and a program with pictures in it are stored by
what they hold, and their containers are not parsed. A stream counts if the
checksum of what it unpacks to is behind it, or if at least 64 KiB of it can be
unpacked before it is cut or damaged. It is made again by `deflate-pack` from
what it unpacks to, as the member of a zip is. That is planned by what it is,
and searched for streams again, once. Streams of files under 4 MiB are packed
together. If that takes no 2% less than packing the streams as they are, they
stay. Raw Deflate has no header to be found by, so it stays packed. The
search gives up after 64 MiB, and 16 bytes for each of the file, of work on what
turns out to be no stream, as a file made for that could keep it busy for hours.

A stream that lies in what is packed above it, however far above, stays if it
unpacks to more than 8 times its size; an upgrade keeps to that too. A read
makes much of what is above, and so would make a lot of this again: 10 s of work
in a `.tar.gz` of pictures of flat colours. Of public files (2026-12-28):

| File | Bytes | Stored | `xz -9e` of the file |
|---|---|---|---|
| A pack of Git's own source | 17,312,818 | 10,313,785 | 17,261,300 |
| `grep-3.11.tar.gz` | 2,823,526 | 1,816,370 | 2,806,512 |
| Seven PDFs in a tar | 7,383,040 | 2,582,402 | 5,084,524 |
| PNG pictures in a tar | 33,433,600 | 27,656,971 | 32,088,816 |

A read at a new place took 0.2 to 0.8 s, and up to 3 s in pictures of flat
colours, as one block of zlib's can have 4 MB of them.

**A rar archive** that RAR 3 or 4 packed is stored in the same way, all of its
volumes from one contents object, inside another archive too. No free program
packs as RAR does, so refold has its own record: which matches, codes, filters
and models the packer chose, each foreseen as well as possible and written by
an arithmetic coder. On 32 public archives of 203 MB it takes 2.4% of the
packed bytes. Files are cut into **chunks** of about 4 MiB of contents, each a
whole number of blocks, or cut anywhere within PPMd. A chunk is made from its
record, its contents and at most 4 MiB before them.

In sound, video and what was packed before, hardly any match reaches far, and
the contents are slow to make. There a chunk ends after 512 KiB, or 768 KiB
within a block, and is made without anything before it: a match that reaches
there is written with its length, which takes 3 to 4 bytes more. A chunk is of
this kind if there are at most one for each 128 of its packed bytes
(`refold/rar3_chunks.cc`). A WAVE file in a rar took 0.1% more so, and 1.6% if
rar had not used its filter for sound. Four public archives of programs,
source and git's packs took 0.02% to 0.3% more. Source without the bytes
before would take 10% to 19% more, so it keeps its long chunks. Small files
that are not solid share chunks of 512 KiB if none has PPMd: 1,275 files of
source took 0.3% more so.

A chunk that goes on with a model of PPMd also needs the symbols that the
model has learned from: these are found from the chunks before it, at most 32
Mi of them in 128 MiB. That is the worst case of a read, and a file that would
need more stays packed. A first read in a new place took at most 2.8 s in two
archives that were measured (2026-12-27). What the filters cannot give again
is stored as patches. Before a plan is made, each chunk that goes on with a
model is made by itself and compared, as a read in the middle does it: a read
from front to back would not show that. A run of solid files is kept up to the
first one that does not come back.

**H.264 video** is stored in 3% to 5% less, as its slices' syntax elements
under a better model than CABAC's (`refold/h264_fast_model.h`); those that
CAVLC wrote, the older way of the two, in 12% to 13% less. Containers are
not parsed: refold looks through the whole file for units with a length before
them that are slices of one of the file's decoder configurations, or for start
codes. So MP4, Matroska, FLV and a damaged file of any of them are one case.
The file is then made from two objects: the **rest**, which is all that is not
a slice, mostly sound, stored as it is; and the **record**, with the slices and
where they go. Only a slice that comes out again of its elements is taken.
Fields and 4:4:4 are not known yet and stay in the rest. The record is
cut into chunks of about 500 kB of the file, each starting its model anew, and
a read makes only the chunks that it touches. Each slice says which parameter
sets it needs, so a chunk needs no other. Longer ones save more: 1 MB takes
0.24 points less than 500 kB, and 250 kB 0.26 more, on six streams
(2026-12-27). A chunk begins with a picture, so it is longer where a picture
is, up to four times that. It ends also after 5 million macroblocks, of the
smaller level below after 2.5 million, and the reader of `h264-fast-pack`
refuses more: a picture of 1080p in which nothing moves has 40 bytes, so 500 kB
could be 12,000 of them. A macroblock without a bit of its own takes 200 ns to
read, or 370 ns.

The model has two levels, each a function of its own (`H264Level` in
`refold/h264_pack.h`). `h264-fast-pack` is the one that is used, as a film has
to play from it ([the limits](docs/performance.md)). It foresees each decision
from three contexts at most, of four bytes each, and signs and the low bits of
large coefficients not at all. `h264-pack` has twelve contexts of a larger
kind. Of four public clips (2026-12-28, one core of a cloud machine, for each
MB of the video):

| | Saves | Read | Write |
|---|---|---|---|
| `h264-fast-pack` | 3.4% to 4.7% | 0.35 to 0.48 s | 0.31 to 0.43 s |
| `h264-pack` | 5.4% to 6.1% | 2 to 4 s | 2 to 4 s |

Reading what CABAC stored and writing it again takes 0.22 to 0.23 s of either.
With one context for the coefficients instead of three, the fast one saved
1.3 to 1.6 points less.

To store a MB at the fast level takes 0.9 to 1.2 s, all together: to find the
slices, to store them and to compare the file that comes back. A slice is read
and stored in one walk, as one of H.265 is (below), without writing it with
CABAC to compare it. That took 1.2 to 1.4 s.

`h264-pack` begins with version 2, whose coder keeps what it knows of one number
in one line of the processor's cache. Version 1 took 0.04% of the video less and
1.7 times as long. No store has it, so it was taken out (russ, 2026-12-27,
asked whether to replace it or to keep both for good: "Replace it").

For the deep archive (section 6.7) `h264-deep-pack` stores the same two objects
with another model (`refold/h264_deep_model.h`), which makes the pictures and
foresees each element from them. On the first pictures of 12 real clips it took
83.8% to 92.6% of the slices' bytes (2026-12-28). It makes and reads some 10 kB a
second. Its chunks are about 64 MB, as beginning anew costs some 30 kB. Whoever reads
one has all of it in memory, and also its coder's memory, of 64 to 128 bytes for each byte of the chunk but at most
1 GiB, and the pictures. An 8 MB clip took 0.04% more with 256 MiB than with 1 GiB. How long a chunk takes has no limit, as a few bytes may begin a picture.
It computes with the processor's floating point, and does a chunk that comes out
wrong again with integers. It does not know fields, nor frames of which each pair of
macroblocks may be either (MBAFF), nor streams that may have blocks without a
transform. It knows the other frames of a stream that may have fields, as many Blu-ray
discs have them. For what it does not know the normal form may be less, so `recompress` makes both forms and
takes the smaller one.

Sound has many bytes that could be the start of a slice, most with a length of
megabytes. Such a one is followed only until it shows that it is none, which takes a
few kilobytes, and how much may be read in vain grows with how far the search is.
Past that only slices are looked at whose picture number goes on from the last one,
and for some time after one is missed all of them. A file may have up to 16
configurations, as one with two tracks does, and a candidate is tried with each.
What is overlooked costs space and no data. Not found so far are the slices of
AVI, and of files with lengths of two bytes or whose sets are only
among the units.

**H.265 video** is stored in the same way, but with models of its own, at one
of two levels. Each is a function: `h265-fast-pack` (`refold/h265_fast_model.h`)
and `h265-pack` (`refold/h265_model.h`), which saves more and takes about ten
times as long. What both left of the slices, in percent of their bytes, and how
much of them one core of a cloud machine read in a second (2026-12-28), in
public clips, encoded by x265 where no other encoder is named:

| Clip | Fast | kB/s | Small | kB/s |
|---|---|---|---|---|
| Tears of Steel, 1080p, some seconds | 86.2 | 950 | 81.2 | 270 |
| Cosmos Laundromat | 92.3 | 1,710 | 88.0 | 280 |
| A race, by Kvazaar | 94.5 | 1,700 | 91.5 | 340 |
| Sparks, 45 Mbit/s | 94.4 | 3,100 | 90.8 | 320 |
| A street, 60 Mbit/s | 95.2 | 3,120 | 91.9 | 320 |
| A street, by SVT-HEVC | 95.2 | 2,660 | 92.6 | 350 |
| Sol Levante, 50 Mbit/s | 96.3 | 3,350 | 93.9 | 330 |
| A street, 45 Mbit/s | 96.4 | 3,210 | 94.6 | 390 |
| A dinner, by HM | 98.5 | 1,230 | 95.7 | 280 |

New files get the fast level. The small one takes 6.6 s of one core of the
machine that [docs/performance.md](docs/performance.md) has in mind for each MB,
to store or to read, where the limits are 1 s and 0.8 s at 40 Mbit/s. The fast
one takes 0.6 to 0.8 s of a core of the cloud machine to store a MB, with the
check that it comes back, and 0.3 to 0.4 s to read it. So films of up to some 50
Mbit/s can be played. For 80 Mbit/s it would take 0.2 s.

To read a slice and to store it are one walk, as for H.264. That CABAC would
write the same bits again is not tried, but proven, and the reader notes what
the proof needs: that the first offset is in the range, and that the last bit is
a stop bit. If a slice turns out to be none, the slices of its chunk are written
again without it, and later ones of the chunk are first written with CABAC and
compared, and then stored. Either way the store makes the whole file again and
compares it. Should a fault in refold show there, the file is stored as it is,
and the command says so and fails.

Most of a film of a high bitrate are coefficients. The fast level takes each bit
of them from one context and one counter, without mixing: whether one is 0 from
CABAC's own context, from the sizes around it and from those in the same place
of the blocks to the left and above. Signs and the lower bits of large ones it
stores as they are. A second context, mixed, saved 0.4 points more and took 20%
longer. The other elements have three mixed contexts each.

A read at a new place takes 0.2 to 0.5 s at the fast level. At the small one it
took 1.2 to 1.8 s, and up to 2.5 s where the picture hardly changes. For that a
chunk ends not only by its bytes, as one of H.264 does, but also after 40
million cells of 4 by 4 samples, some 270 pictures of 1080p. A chunk has at most
4 MiB of the file, a record of 8 MiB and 80 million cells, and its reader
refuses more.

It knows version 1 of the standard, and of the range extensions the other
formats of colour (4:0:0, 4:2:2 and 4:4:4), up to 16 bits, quantizers of chroma
by the block and larger blocks without a transform. A stream with another tool
of theirs, or with one of a later version, stays as it is. Tiles, wavefronts and
dependent slices are known too. The sizes of the parts of a slice are not
stored, if they are those that its parts have. Slices of other layers stay in
the rest. The parameter sets may also be among the units, as in a transport
stream. Some hardware encoders fill up the sets in the header of a file with
zeros, for H.264 too: those are not taken for a part of the set.

**Transport streams** (`.ts`, and `.m2ts` as on a Blu-ray disc) cut everything
into packets of 188 bytes, each with a header, so no slice lies in one piece.
`transport-stream` (`refold/transport_pack.h`) makes the file from three objects:
the **video**, which is the largest video stream without any headers, and is planned
as any other file, so its H.264 or H.265 is found; the **rest**, with all other
streams and what is no packet, stored as it is; and the **record**, with the headers of the
packets, those of the video's PES packets, and the times at which a Blu-ray disc
has its packets arrive. Each part of a header is foreseen from those of the packets
before it. In two files that FFmpeg made, the headers were 2.4% of a `.ts` and
4.8% of an `.m2ts`, and their records 0.08% and 0.10%
(2026-12-28); the times on a real disc are less even, so there it will be more. That
part is saved whatever the video is, so also for VC-1. A chunk of the
record has 4096 packets, some 770 kB, and says where its bytes of the video begin. So
a read makes the chunks that it touches, and the video's behind them. Bytes that are
no packets cost only their place, and a file is taken if it begins with packets.

**Program streams** (`.mpg`, `.vob` as on a DVD, `.pmf` as on a PSP disc) are
cut into packs, mostly of 2,048 bytes as a disc's sectors, so most slices lie in
several pieces. `program-stream` (`refold/program_stream_pack.h`) makes the file
from the same three parts. A pack may be of either standard, MPEG-1 or MPEG-2,
and a file may have up to 4,096 bytes before the first, as a `.pmf` has. The
time in a pack's header is foreseen from the last two steps, and a packet's
length from where the last ones ended in their packs. A chunk has 256 KiB, as a
read makes all of the video behind one. With 1 MiB the records were 0.03% of the
file smaller, and a read at a new place took 1.9 to 3.0 s, and not 0.7 to 1.6 s.
Of 40 s of H.264 that FFmpeg made in the size of a PSP's screen, the headers
were 1.4% and the records 0.18%; the file took 5.5% less, and before that
nothing less (2026-12-28). Of 30 s of MPEG-2 as on a DVD they were 1.6% and
0.10%.

A second video is in the rest, which is planned as any other file too. What of a
transport or program stream is not stored as video is packed as other files are:
a DVD's video is filled up here and there, and 30 s of it took 2.5% less so.

**Raw photos** are stored as the samples of the camera's sensor, under a model that
is made for each photo, and the rest of the file, packed as other files are. The
samples of an uncompressed ARW lie one after another, so the file is a gather of the
two. The model (`refold/sensor_model.h`) is made anew for each 256 rows. It foresees
a sample from 40 before it, with weights that were fitted to the chunk for each of
the four colours and for how restless the place is, and foresees too how wrong that
will be. What it is wrong by is then coded in a few choices, each with a chance that
learns. All that a reader computes is in integers, so every processor gets the same;
only the fit, which is done once, uses floating point. On rows 1,000 to 1,256 of
seven public photos of a Sony A7S II, the records took 33.5% of the samples
(2026-12-27). A median predictor as FFV1 has, with a perfect coder, would take 36.4%.
Chunks of 512 rows save 0.1 points, and more neighbours or classes 0.3.

A photo of a **Lytro Illum**, an `.lfr` file, has samples of 10 bits without
compression, 4 in 5 bytes, beside JSON that says how many (`refold/lytro.h`). Over
the sensor are small lenses, 14.3 samples apart, and a sample is much like the one at
the same place under the lens before it or above it. So the model has 72 neighbours
more, in 9 places around those, and the first 13 rows of a chunk, which have no lens
above them, have weights of their own. On the one public photo that was measured the
samples took 50% of their size, and with the model of other cameras 58% (2026-12-28).
Two places more would save about 0.4 points, and the errors under the lens before 0.2.
The files of Lytro's first camera, with 12 bits, stay as they are.

A **DNG** of Adobe's DNG Converter can have the camera's own file inside, in blocks
that zlib packed, and beside it the same picture again, as tiles of lossless JPEG.
The file inside becomes an object, as if it lay beside the DNG, so the two share all.
The blocks are made from it as the members of a zip are. The tiles are made from
the samples of its picture (`refold/lossless_tiles.h`): with the Huffman tables, which
are in the record, there is one way to write them. The DNG's picture may have less at
the edges, so refold looks for its place in the other one. A DNG without a file inside
has its own samples stored in the same way as an ARW. A tile that does not come out
again, as a damaged one, is stored as it is. Other ways to compress, more than one
sample per pixel, strips of lossless JPEG, a row of
tiles of more than 33 million samples and samples of 16 bits are not known yet and
stay as they are.

**JPEG pictures** are stored in about 25% less, and come back byte for byte.
Containers are not parsed: refold looks through the whole file for the tables
that a scan needs, and so finds a photo, its thumbnails and the pictures in a
PDF, a camera's file or a damaged one. Zips and rars are taken apart first.
The file is made from the **rest**, with all headers, which is planned as any
other file, so a film behind a phone's photo is found; and the **record**,
with the scans (`jpeg-pack`, `refold/jpeg_pack.h`). A scan is taken as far as
its coefficients, written with its own tables, give the same bytes. Known are
8 bits and Huffman codes. Pictures with arithmetic codes stay in the rest.

**Progressive** pictures, common on the web, have some ten scans, each with a
part of all the coefficients. Such a file is made from another
(`jpeg-scans`, `refold/jpeg_scans.h`) in which the picture has one plain scan,
and that is stored like any photo. A small record has the headers of the
scans, and where the encoder ended a run of empty blocks elsewhere than the
library of the Independent JPEG Group does. Pictures with a scan for each
component are stored so too. Of 79 progressive files that were found in public
repositories, most of them test pictures of decoders, 26 were damaged or too
small to gain. The other 53 took 68% of their size, and half of them less than
71% (2026-12-28).

Each coefficient of a block is foreseen from those of its neighbours, the other
components and what is known of the block, by least squares that learn as they
go (`refold/jpeg_around.h`). It is then coded bit by bit with a few contexts
that a small network mixes. That computes with the processor's floating point,
and with integers where that is not exact. There are two levels, each a
version of `jpeg-pack`:

| Level | Seconds of a core for each MB, to pack or read | Of the size |
|---|---|---|
| quick, version 5, what refold writes (`refold/jpeg_quick_model.h`) | 0.7 to 0.9 | 75% |
| small, version 4 (`refold/jpeg_model.h`) | 3.8 to 4.3 | 72.5% |

The seconds are those of a core of a cloud machine, for photos of 7 MB. The
small level works out the chance of each bit from what is foreseen; the quick
one only chooses contexts by it, and mixes 6 of them instead of 9. Packing is
done twice, as each record is read again before it is trusted, so the small one
is far from the second for each MB that new files may take
(`docs/performance.md`). Both were tuned on other pictures than the 106 public
ones they were measured on: with the quick level those of 34 cameras took 74%
of their size, of a phone 76%, of the web 82%. JPEG XL's transcoder took 81%,
80% and 85% of the same (2026-12-28).

A chunk is whole rows of MCUs, about 750 kB of the scan, and a read makes only
those that it touches, each from its own record and the scan's headers. That
takes about 0.6 s on one core, and 2 to 3 s with the small level. Chunks of
250 kB would take 0.4% more, and one for the whole photo 0.2% less. The reader
refuses chunks of more than 2^18 blocks, or more than 4 MiB, 1 MiB at the small
level. A file of which less than a thousandth would be saved is left, as a film
with a picture of its cover: each read would go through one layer more.

What a chunk takes follows from its bytes of the scan and from the numbers of
its blocks, each up to the last that is not 0. On a core of a cloud machine it
is about 0.4 s for each MB and 0.2 s for each million numbers, or 1.8 s and
0.8 s with the small level, measured with one picture at eight qualities.
So the record of a chunk says how many numbers it has, and the reader refuses
more than 2^22, and any other count than what it finds. Photos have some 2 for
each byte. A row of MCUs that has more alone stays as it is; those of the usual
ways to sample colours have 2.1 million at most.
Versions 2 and 3 took a block whose numbers are all 0 for one of 64 numbers, so
pictures of low quality took 2 to 15 times as long (2026-12-28). No store has
them, so they were taken out.

The chunks of a progressive picture's scans are cut at the same rows as those
of its plain scan, so each takes one of them. But the store reads 256 KiB at
once, and coarse scans have only some kB of each chunk, so a read near them
makes most of the plain scan. For a picture of 18 megapixels and 4 MB, all of
it takes 7.6 s on one core. There is a limit:
pictures with more than 2^21 blocks, some 90 megapixels, stay as they are.

Ingest reports per archive which path each stream took and what is
saved. A stream is only ever derived when the saving is worth the risk
(a threshold, default to be set from measurements).

Safety rules for exact re-encoding recipes, on top of section 7:

- **The encoder is part of the format.** Each recipe version names one
  vendored encoder implementation, built reproducibly, never the system
  library, with frozen settings and test vectors that may never change.
  A new encoder version is a new recipe version; old ones stay.
- **Determinism is tested, not assumed:** across CPU models, thread
  counts and memory limits, as part of the build.
- **A conversion commits only after a full round trip.** The original is
  rebuilt from the new stored objects by the same code that will serve
  it, and compared byte for byte and by strong hash; where a torrent file exists, its
  piece hashes are checked too, as an independent witness. Only then may
  the original be marked removable. Removing it is still the operator's
  separate step.
- **`restore` is always possible while the store is intact:** it turns
  any derived object back into a stored one.

Serving a re-encoded stream is slower than decoding one, as strong
deflate settings encode at a small fraction of decode speed, and a
torrent client asks for random pieces. It has to be constant all the same
(section 6.0). So a deflate stream is made in **runs** of about 256 KiB,
each a whole number of its blocks, and each has a record that needs no
other: a run is made from its own contents and the 32 KiB before them. An
encoder that cannot be stopped and resumed in some such way is not used
for a member longer than the spacing, and that stream stays stored.

The block cache then only saves work. An archive that is requested often
can end up living in it, and then recompressing it saved nothing:
`status` reports, per archive, how much the cache holds against how much
recompression saved, so the operator can `restore` the busy ones. Whether
a torrent client tolerates the constant is to be measured (section 13).

**Recursion** (russ, 2026-12-26: "refold should support recursion"). The
input of a recipe is an object, never "a file on disk", so each stored
object can be converted again, whoever made it and however many layers
are above it: a zip becomes a skeleton and a disc image, the image a CHD,
the CHD a smaller CHD and its subchannel data. That another tool can read
an intermediate form is no reason to store it: refold can always derive
it, and `restore` makes it a file.

- **What is compared is the whole plan.** Opening a container or a codec
  makes the bytes more before the next step makes them fewer. So a
  candidate is a tree of recipes down to the objects it would store, and
  what counts is the size of everything it adds to the store, indexes
  and corrections included, less what it makes needless. An object that
  others use too is counted once.
- **It ends**, for two reasons. A plan is taken only if the store gets
  smaller by at least the threshold (question 10), and a size cannot
  shrink for ever. And refold records which version of its candidates an
  object was tried with, so it is not tried again until there is a new
  one.
- **No circles.** A commit is refused if a new recipe reaches, through
  its inputs, the object that it is to derive.
- **Reads stay constant.** Each recipe states its worst case: to make any
  k bytes it reads at most p ranges of its inputs, of u + v·k bytes
  together. The numbers of a chain follow from those of its layers. They
  do not just add up: each of the p ranges pays the constant of the layer
  below, and an encoder needs more bytes than it gives (v is up to about
  1032 for deflate). So there is no limit on the depth but one on the
  result: a plan is refused if it takes any object that is derived from
  it over the limit, for bytes decoded or for memory held by all the
  layers at once. The default is set from measurements, and a plan that
  is much smaller but over it goes to the owner, as an extreme cost.
- **Each layer has its own commit.** The object that is replaced is
  rebuilt from the new stored objects and compared with its old bytes, as
  above. Everything over it is a pure function of the same bytes, so it
  stays right. That is the argument to prove (section 7.1). The code is
  checked too: what was replaced becomes removable only after every
  object over it that a manifest names was rebuilt through the whole
  chain and verified.
- **A damaged stored object harms everything over it.** `status` says for
  each stored object how much that is.

Other transformations the same model carries, each a recipe with the
same proof obligation: a binary patch applied to a base file (IPS, BPS,
UPS, PPF, APS, xdelta, bsdiff, all found in the surveyed library); a header added or
removed; byte order swapped; lossless audio decoded back to raw samples
(FLAC, Monkey's Audio and WavPack are all found beside cue sheets);
lossless image transcodes that are reversible by design (JPEG to and
from JPEG XL's lossless JPEG mode).

### 6.6 Future work: formats not in the surveyed library

Considered, designed for by the layer model, and left out of the first
versions because the survey found none (or, where noted, a handful).
Each needs only a layer implementation; nothing else in the design
changes.

| Kind | Formats | Random access, when added |
|---|---|---|
| Stream codecs | lz4, lzip | lz4: by block, or 64 KiB window checkpoints for linked blocks. lzip: sparse checkpoints (6.3) |
| Containers | xar, zoo, ace, arc and StuffIt with BinHex and Compact Pro (a handful found), InstallShield and script-driven installers | per member, baseline |
| Web archives | WARC (usually one gzip member per record), ZIM | WARC: an index of record offsets (a `.cdx` beside it can seed it). ZIM: clusters compressed independently, with a directory |
| Windows imaging | ESD (solid LZMS) | baseline |
| Compressed disc images | ZSO, DAX, JSO, CISO, ISZ, WIA, WUX, XCZ, Xbox CCI | block tables: by block |
| Filesystems | FAT, exFAT, NTFS, ext2/3/4 (whatever the found virtual disks hold), APFS (a few DMGs found), squashfs (two found), cramfs, romfs, Xbox XDVDFS | extent lists from the filesystem's own structures; compressed files baseline |
| Partition tables | MBR, GPT (Apple partition map is supported with DMG) | arithmetic |
| Virtual disks | VHDX, QCOW2, VDI | the format's block map; backing-file chains |
| Encryption | zip AES, 7z AES, rar encryption, console content keys | with keys supplied by the operator |

Deliberately out of scope unless a real collection needs them:
flux-level floppy and tape images (they describe a signal, not files),
game-engine asset archives (hundreds of formats), chunk-deduplicating
backup repositories, and the tracks and attachments inside media
containers.

### 6.7 Damaged and partly unreadable containers

A container that is cut short, has wrong bytes, or uses something refold
does not know is still worth compressing. The rule: **what parses is
compressed, and only what does not is stored as it is.** The original,
damage included, is rebuilt byte for byte like any other.

- **A container becomes a list of pieces** that covers its bytes from
  the first to the last, with no gap and no overlap. A piece is either
  *derived*, by a recipe from stored objects, or *raw*: the bytes
  themselves, kept in the store. A sound container has no raw pieces
  but its skeleton; one that refold cannot parse at all is a single raw
  piece. There is no third outcome: nothing is refused for being
  damaged, and nothing is repaired.
- **The damage is held to the smallest unit** that the format lets a
  parser leave and enter again:

  | Container | What one bad spot makes raw |
  |---|---|
  | zip | one member's compressed stream; without a central directory, the members are found by their local headers |
  | a deflate stream with a bad spot | what follows the last block that decodes; what came before is derived |
  | tar, cpio | one header, up to the next that is valid |
  | CD image | one sector of 2352 bytes |
  | CHD, CSO and others with a block table | one block |
  | 7z, rar | one block (all of a solid archive), for as long as no exact re-encoder exists for them (section 6.5) |
  | anything cut short | the unfinished unit at the end |

- **A wrong checksum is not by itself unparseable.** If a member decodes
  and re-encodes to the same bytes, it is derived, and its wrong
  checksum is part of the skeleton. The round trip decides, never the
  container's own test.
- **Raw pieces are compressed too,** with a general codec, when that
  makes them smaller.
- **Unpacked files.** A damaged archive can still be the source of the
  members that are sound: each needs its own checksum to agree and the
  comparison by content of section 7. The files of its damaged members
  go to the content store or stay loose (section 4.3).
- **The report** says for each container which ranges are raw, why, and
  what they cost.

The same path serves formats that refold knows only in part: an unknown
method inside a known container is a raw piece, and a later version can
convert it.

### 6.8 Better compression in later versions

"We do need to come up with a scheme that allows us to apply better
compression algorithms in newer versions of Refold" (russ, 2026-12-27).
What is stored today must stay readable for ever, and yet get smaller
with every better codec. Not built yet: candidates that pack an input
again, the two modes, and the models.

**What is frozen** is what turns stored bytes back into the original:
decoders, predictors, and the writers that pack a zip or rar again
exactly. A recipe names it by function and version, and that pair makes
the same bytes in every release (section 7.0 says how a change is
noticed). What would make other bytes, or needs another stored form, is a
new version beside the old one.

**From when.** "If a future version of Refold cannot reconstruct data
generated by an older version, that's a data loss bug" (russ, 2026-12-27).
Until the owner stores the first file whose original may be deleted, a
function, and the form of the store, may still change or go. Just before that
file, all that refold then has is *released*, and it is frozen from then on.
What is added later is released before the first such file is stored with it.
Then:

- **A released function does not change,** and neither does what it is made
  with: each borrowed library stays at its version, with its patches. An
  encoder that wants a newer one gets a copy of its own.
- **It may be replaced** by other code, a newer version of the library
  included, only if a proof shows that the new code gives the same bytes, and
  refuses the same input, for every input. The old code then stays in the
  repository, for the proof to compare with, but need not be in the program
  (russ, 2026-12-27: "we only need to keep the old decoder in our repo. We
  don't need to ship it."). Tests alone are not enough: they have few inputs.
- **The sources of the libraries and the compiler are archived,** not only
  pinned by a hash and a URL, which may stop answering. So an old refold can
  always be built, and a wrong rebuild, which the check of each read finds, can
  be mended. The proof is of what clang makes before its last stage, so a new
  compiler is not covered by it: before one is taken, `verify` reads the stores
  with the new program, and the old one is kept until then.
- **Every released form of the store can be read** by each later refold. A test
  (`refold/store_sample_test.cc`) has a small store of each, which is never made
  again, with what it has: every object, note, former form and manifest.
  `bazel run //refold:make_store_sample` writes the next one just before the freeze.

A proof of "the same" is easier than one of "right". Both codes begin in the
same state, which may be any, take one small step, and have to end in the same
state with the same output; by induction they agree on a file of any length
(section 7.1). What the old code does needs no description. On 2026-12-27 this
was tried with crux-llvm on steps of zlib's `inflate` and of preflate's search
for a match and its hash table. Those were proven, but for zlib's reading of a
distance, of which only some cases were run, and six planted bugs were found.
zlib's fast loop and the making of its tables, and most of preflate, were not
tried.

Since 2026-12-28 there is a tool for this
([bedrock/equivalence](https://github.com/eatnumber1/bedrock/blob/main/bedrock/equivalence/README.md)).
It walks two versions of any C or C++ code side by side, from one turn of a loop
to the next, and joins the steps itself. It was made for a real update, zlib
1.3.1 to 1.3.2, and `//third_party/zlib:update_test` is that proof: all of zlib
that refold calls, for input of any length, the fast loop and the tables among
it. [Its page](/third_party/zlib/README.md) says what differs and what is taken
for granted. Preflate has no such proof, since it had no update.

`//refold:frozen_sources_test` fails if what a released function reads with
changed ([README.md](/README.md#freezing)). Of refold's own code it compares what
clang makes of the released version and of today's, not the text, so that a comment
or a better encoder does not fail it (russ, 2026-12-27: "we do need a test to say
that the code involved in reconstruction is unchanged, but how do you do that in a
way that's not going to get a huge number of false positives?"). The archive is
part of every release on GitHub, and a copy of it lies next to each store (russ,
2026-12-27: "a tarball that's part of every release")
([README.md](/README.md#releases)).

**What is free** is everything that looks for a small form: match
finders, parameters, models of cost, the choice between forms. It may
change in any release without a new version, as long as the old function
reads what it writes. The proof of each conversion, not trust in the
encoder, makes that safe.

**Candidates.** An encoder is offered to the store as a candidate, with a
name and a number that goes up when it may find something smaller than
before. There are two kinds:

- one that finds a better form *of an object*, from its own bytes: a file
  that is stored whole becomes a recipe;
- one that packs *an input* again, for every recipe that uses it: a CHD
  that a hundred tracks are made from becomes a better one, or another
  format, and the hundred recipes change with it.

Either gives new objects to store and new recipes of objects that the
store has. It never decides that they are right.

**The command** is `upgrade`:

1. Without anything else it lists which objects a candidate of this
   refold has not been tried on, and their sizes. That is cheap.
2. With `--dry_run` it also encodes them, in a scratch directory, makes
   the originals from that, compares, and says what would be saved. That
   takes as long as the upgrade, since nobody knows how small a thing gets
   before it was packed.
3. With `--apply` it does so one object, or one input with all that is
   made of it, after the other. A form is taken only if the store gets
   smaller, with the recipes and hashes counted, and what other objects
   still need. An archive that is stored whole and has a file of 4 MiB or
   more may take up to a thousandth more, so that others can share the file.
   The former forms are not counted: they go with `gc`.

The first candidate, `contents`, looks at the bytes of an object as
`recompress` looks at a file: for what is in it, and else for the best
general compressor. Its number goes up whenever one of the formats that
it knows may come out smaller.

A file that was made from an archive may be what the archive is now to be
made from. Then the store first has the file's own bytes, checked on the
disk, and drops its recipe, so that there is no circle. A plan like that
is tried as a whole before anything is dropped. If the archive's upgrade
is undone, the file stays as its own bytes.

A step commits as every conversion does: the new objects are written,
synced and read back from the disk, every object that gets a new recipe
is made by it and compared with its id and with what the store had of it,
and only then does the recipe take the place of the old one, by a rename.
A crash leaves the old recipe or the new one, and both work.

**Stopping.** The store remembers for each object the candidates that it
was tried with, whether or not they helped. So `upgrade` may be stopped at
any time, and goes on where it was. What was packed for the object in
hand is lost, and its leftovers are unreachable (below).

**The old form stays** until the owner frees it. When a recipe takes the
place of another, or of an object's own bytes, the store keeps a note of
the *former* form beside it. The command `undo` puts that back, after it
looked that the bytes are still the right ones. Until it is freed the
store is larger than before, by the new form.

**Freeing** is a command of its own, `gc`, and the only one that deletes
an object. Alone it lists what it would delete, and `--delete` does it:

- **Roots.** The store marks what it was asked to keep: what `put`,
  `locate` and `recompress` were given, and each manifest. `forget` takes such
  a mark away. An object is
  *needed* if a root is, is named by a needed manifest, or is an input of
  the recipe of a needed object. All others may go.
- **Proof first.** Every object that has a former form is read from the
  disk, made by its present recipe, and compared with its id. One that
  fails keeps its former form and everything which that needs, and is
  reported. Only when it passed is the note removed, and then the bytes
  that nothing needs.
- An object that was given back its bytes by `restore` has no former form,
  and keeps them.
- No conversion makes an object need a file outside the store that it did
  without: the file may go away. Such a recipe is proved and then not taken.
- That deleting what is not needed leaves every root as it was is an
  argument about graphs, which Lean checks (section 7.1).

**An older refold** that opens a store may meet a function or a version
that it does not have. Then the read of that object fails, and the error
names the object, the function, the version, and the refold that wrote the
recipe. Everything else can still be read. The form of the store itself
has a number too, and a store of a later form is refused as a whole.

**Which functions a store needs** is listed by the command `functions`:
each function and version, how many needed objects are made by it, and
whether this refold has it. A function is not taken out of refold unless
the owner says so, and then only once no store lists it. `upgrade` can
make that so: a new version of a function comes with a candidate that
turns the forms of the old one into its own.

**Two modes** (russ, 2026-12-27: "Agreed to the two modes"):

| | normal | deep archive |
|---|---|---|
| for | everything, unless said otherwise | roots that the owner picks |
| packing | as slow as it takes | as slow as it takes |
| reading | of constant cost, with a limit (section 6.0) | without any bound |
| indexes, checkpoints, small blocks | kept, and counted as stored bytes | left out where the form is smaller without |
| what decides | the size, among forms of constant cost | the size alone |

"In the deep archival level, there is no bound on time to compress or
decompress. Size is the only thing that matters" (russ, 2026-12-27). Exact
rebuilds, the checks of section 7.0 and the proofs are the same in both.
The memory that reading takes must still be there: a form says how much it
needs.

The mode is a mark on a root. An object that a normal root needs is
normal, whatever else needs it. The store holds to that: a function says
whether it is only for the deep archive, no recipe with such a function
anywhere below it is taken for an object that a normal root needs,
unless nothing else is left to make it from, and `gc` keeps the bytes of
an object that would be deep without them. An object that was deep
before a normal root needed it stays so until the next `upgrade`, which
gives it its smallest normal form, or its bytes if it has none, though
that is larger. To change the mode of a root is an upgrade like any
other: `upgrade --mode=deep` takes the candidates that only a deep root
may use, and `--mode=normal` goes back, by the same proof, former form
and `gc`. A check of a deep object that reads a part makes all of what
comes before it, so `verify` reads such an object once and whole.

**Models that use floating point,** such as neural predictors, are
allowed as functions under these rules (russ, 2026-12-27: "I like your
float idea too"):

1. The format fixes the exact order of its basic operations: add,
   subtract, multiply, divide, square root and fused multiply-add of
   IEEE 754, with the width and the rounding of each. These have one right
   answer on every chip. Nothing may reorder, fuse or widen them, neither
   the compiler nor a library nor the number of threads; the order of each
   sum is part of the format. Subnormal numbers are kept, and the bits of
   a NaN never matter.
2. `exp`, `tanh` and the like are written by us from those operations, and
   the math library is never called.
3. It runs on the floating point of the machine, which is fast.
4. A version that computes the same with integers alone (softfloat) is the
   reference. The tests compare the two, operation by operation and over
   whole objects, on each kind of machine.
5. If what the fast one makes fails its check, or refold does not know the
   chip, the reference makes it again. The check of section 7.0 only finds
   a wrong rebuild; the reference recovers the file.
6. The weights of a model are an input of the recipe: a stored object, with
   its size counted among all that use it.

`refold/exact_float.h` has the numbers for rules 1 to 5: `ExactFloat`, which uses
the processor, and `SoftFloat`, which uses integers alone (Berkeley SoftFloat), both
of 32 bits, and `ExactDouble` and `SoftDouble` of 64.
A model is a template over the two. It has no fused multiply-add, which not
every processor that refold runs on can do.

## 7. Integrity

The archive formats give per-member checksums (CRC-32), the manifest
gives a strong hash per file taken from the loose bytes at ingest. Use
both:

- **Ingest** maps a loose file to a member only when size and the
  archive's recorded CRC agree with the loose file, then **confirms by
  content**: before a
  view is declared ready, `verify` reads every file through the same
  read path the daemon uses and compares the strong hash with the loose
  file's. CRC-32 alone is not accepted as proof.
- **Index equivalence:** for every block with checkpoints, `verify`
  decodes from each checkpoint to the next and compares the output with
  the baseline's. A debug build poisons dictionary positions that no
  checkpoint filled and aborts on any read of one.
- **At run time:** no byte is given out before it was checked against the
  original's hash ("Every read is checked", below). A mismatch returns
  `EIO`.
- **Failure is always loud:** a missing or changed archive, an unreadable
  index, a cache error: `EIO` for the affected files, one log line, a
  nonzero `status`. Never zeros, never short reads, never stale data.
- An archive that fails its own test is used for the members that are
  sound, and for nothing else (section 6.7).
- refold never deletes a file outside its store, and an object of the
  store only by `gc --delete` (section 6.8). Removing the loose files is a
  separate step the operator takes after `verify` passed on the mounted
  view (`list-loose`, section 10). Until then loose tree and view
  coexist, with the view mounted elsewhere for comparison.

### 7.0 Every read is checked

The id of an object is the BLAKE3 of the original. It is compared not only
by `verify` but by every read, of `cat`, `materialize`, `restore`,
`recompress` and the daemon alike (russ, 2026-12-27: "when a file is
reconstructed, check it against the stored checksum"), because the store
gives out nothing else (`Store::Get`).

- **A part of a file too.** BLAKE3 is a tree of hashes, whose top is the
  id. When an object is stored, located or gets a recipe, the store keeps
  the hashes from parts of 256 KiB upwards (`refold/core/hash_tree.h`).
  A read makes the whole parts that it touches and goes down the tree from
  the id to each of them. The cost of a read is still constant, but for
  the way down, which is as long as the logarithm of the size. The kept
  hashes are not trusted: damaged ones prove nothing, and `verify` makes
  them again.
- **The size of a part** weighs space against what a small read costs.
  Kept hashes take 64 bytes for each part. Measured on 2026-12-27, one
  thread:

  | part | kept, of the object | to check one part |
  |---|---|---|
  | 16 KiB | 0.39% | 4 us |
  | 64 KiB | 0.098% | 20 us |
  | 256 KiB | 0.024% | 87 us |
  | 1 MiB | 0.006% | 254 us |

  The check itself is cheap at any size. What a small read pays for is
  making the whole part, some milliseconds of LZMA for 256 KiB. That is
  less than one seek of a disk, and 1 MiB would be more.
- **Each layer is checked,** the inputs of a recipe as well as what it
  makes. So an error can say what is wrong. If the bytes of a stored
  object differ, the disk damaged them. If the inputs are right and the
  output is not, the function makes something else than it did.
- **Two versions of refold** that make different bytes by one recipe are
  the worst bug there could be. A recipe has the commit of the refold that
  proved it, and the error names the object, the function with its version,
  that commit and the one that runs now.
- **Before a release** `function_outputs_test` finds such a change. For
  every function and version it pins the hash of what it is given and of
  what it makes, and it fails for a function that has no pin.
- **No file has its name too early:** `materialize` and `restore` write
  under another name, and give the file its own only when all bytes
  passed.

### 7.1 What is proven

**The requirement** (russ, 2026-12-26): the core library is proven with
crux-llvm to be lossless, byte for byte, in both directions. Where that
rests on a third-party library, such as an audio codec, the library is
part of the proof. He wants certainty that no data is lost by
recompressing it, and formal verification to be a big part of refold.

**Two different promises.** *Nothing is lost* rests on the commit gate and
on the code that serves and restores, and on no codec: the gate refuses
whatever a codec got wrong. *Every sound input converts* rests on the
codecs. The first is what certainty is needed for, and it is the smaller
proof, so it comes first.

**What the tool can do.** crux-llvm runs a program on symbolic input. It
shows that an assertion holds for every value of that input, and that no
access is out of bounds, or gives a counterexample. It has no loop
invariants: it follows a loop as often as the input makes it turn, so
the input needs a bound. dcfs uses it for its FUSE request parser, through
`bedrock/proof`, which refold uses too. There a proof covers every message
up to a length, and one loop over 32 symbolic bytes did not finish in
200 s until a contract took its place. So running the whole program on
every file of every size is out of reach.

**How a proof covers any length all the same.** By induction, whose two
halves are programs without a long loop, which crux-llvm can take:

- a loop in the pure core is a small state and a `Step` that takes one
  unit: a byte, a word, a sample, a sector, a piece of a container;
- the proof starts from *any* state that the invariant allows, not only
  the first, runs one `Step` on any unit, and shows that the invariant
  still holds. It also shows it for the first state, and that it gives
  the claim at the end;
- a claim about all bytes is made about one position k that may be any:
  "if the gate has passed k and still says equal, byte k was equal".

This was tried on 2026-12-26 with crux-llvm 0.12, on a model of the
commit gate and not yet on refold's code. With a `Step` of one byte the
gate is proven for files of any length below 2^63 in 0.4 s, and three
planted bugs are found (a difference ignored at one offset, a difference
forgotten later, the length not compared). A fourth order predictor, as
in FLAC, is proven to undo itself for any history and sample in under a
second. The unit has to be small: with a `Step` of a chunk that has a
loop inside, 8 bytes took 24 s, 16 took 142 s, and 32 did not finish in
400 s.

**What is to be proven**, each for every value of its input:

1. **The commit gate.** A conversion commits only if the bytes that
   were rebuilt equal the original's. The codecs are stand-ins here that
   may return anything, wrong output and errors included. This is the
   most valuable proof: it holds whatever a third-party library does,
   and for any length. In the code, the permission to commit is a value
   that only the gate can make, so no other path can commit.
2. **The list of pieces** (section 6.7) covers the container exactly:
   no gap, no overlap, no byte twice. Putting the pieces together gives
   back what was split, for damaged input too.
3. **Every transformation of refold's own** undoes itself, both ways:
   rebuild(split(x)) = x for every x, and split(rebuild(y)) = y for
   every y that split can produce. A CD sector, for example, has a fixed
   size and depends on no other sector, so a proof of one is a proof of
   an image of any length. That proof is
   `refold/core/proof/cd_sector_proof.cc`: every sector comes back,
   whatever its codes are computed to be. The subchannel data of a sector
   depends on the sectors before it, so it is proven by induction, in
   `subchannel_sector_proof.cc` beside that. The numbers of which the
   recipes of a zip and the records of its packer's choices consist come
   back for every value, and of damaged bytes the reader takes none that
   are not there and refuses what is cut (`number_proof.cc`,
   `short_number_proof.cc`, `any_short_number_proof.cc` and
   `any_bytes_proof.cc`).
   So are the map of a GameCube disc and the table of blocks in a GCZ
   (`gamecube_map_proof.cc`, `gap_run_proof.cc`, `gcz_table_proof.cc`),
   the runs of sectors of a CD image (`cd_runs_proof.cc`) and the numbers in
   the table of chunks (`chunk_places_proof.cc`), of which none that is
   accepted leads outside of the files.
   Of the record that makes a rar again, the arithmetic coder's step
   (`coder_range_proof.cc`), its numbers (`choice_number_proof.cc`) and
   the steps of RAR's filters (`rar3_filter_proof.cc` and
   `rar3_bundle_proof.cc`) are proven. The choices of RAR's packer are
   written and read by the same lines of code. That these give the
   packed bytes again is tested and not proven; the round trip of each
   rar covers it.
   What H.264's arithmetic decoder reads, refold's encoder writes again bit for
   bit (`cabac_step_proof.cc`, `cabac_ahead_proof.cc` and
   `cabac_byte_proof.cc`), and the bytes that keep a payload from looking like
   the start of a unit are taken out and put back (`nal_proof.cc`). So are the
   codes of CAVLC (`cavlc_step_proof.cc`); the compiler proves those that are in
   tables (`refold/h264_cavlc.h`).
   The bits that the quick level of `jpeg-pack` makes of a number give that
   number again (`jpeg_quick_number_proof.cc`). So do those that a progressive
   JPEG sends (`jpeg_part_step_proof.cc`), and where a run of its empty blocks
   ends is found as its library counts it (`jpeg_run_ends_proof.cc`, for 3
   blocks).
   Of the coder for data that has to be read fast (`fast_coder.h`), the range
   is the same one as above, and what one context learns
   (`fast_step_count_proof.cc`, `fast_step_one_proof.cc` and
   `fast_step_zero_proof.cc`) and the bits that it stores as they are
   (`plain_bits_proof.cc`) are proven. The arithmetic of three contexts is in
   vectors, which crux-llvm cannot follow, so a test tries every value.
   How the fast H.264 model writes the size of a coefficient is proven too: each
   size comes back, and whatever a damaged file has is a size in range
   (`level_size_proof.cc`).
   Of the models that store the elements of a slice in less (`h264_model.cc` and
   `h264_fast_model.cc`), none is proven to undo itself, as it learns from all
   that came before and has up to megabytes of memory. What speaks for each is
   how it is built: the same lines
   write and read, the coder foresees a bit before it is given the bit, and
   its step is proven for any chance. Its arithmetic is in integers and the
   same on every machine: `mixing_step_proof.cc` proves that of its counters
   defined for all values, and `mixing_step_test.cc` tries every opinion with
   every error. A poor guess costs space and no data. The
   tests have slices with the largest numbers that there are, and the round
   trip of each stream covers the rest. The record around it
   (`h264_pack.cc`) has no proof either, for the same reason: it is coded with
   the same model. Its table of chunks is the one that deflate's and RAR's
   records have, and its reader refuses what does not add up.
   H.265's arithmetic decoder and its bytes are H.264's, so those proofs hold
   for it. Its model (`h265_model.cc`) and record (`h265_pack.cc`) are built as
   H.264's are: the same lines walk a slice for whoever reads and whoever
   writes, and a slice is taken only if the walk gives its bytes again, which
   follows from the proofs of the decoder if each element is read in only one
   way. That is not proven, for neither format: a test of each compares it with
   writing the slice, for random and damaged ones. Tests have slices of random
   elements that no encoder makes, and FFmpeg finds the same samples in them.
   The model for data of any kind (`general_model.cc`) is as that one is: one class
   writes and reads, all in integers. That its arithmetic is defined for all values,
   and that no number leaves its range, is proven (`general_seen_proof.cc`,
   `general_chance_proof.cc` and `general_weight_proof.cc`), and so is that a call
   that was written as a place comes back (`branch_step_proof.cc`). The rest was
   tested with damaged and random input, also under the address and undefined
   behaviour sanitizers.
   The pictures that a model may foresee from (`h264_decoder.cc`) are not proven
   to be those of the standard: a wrong one costs space and no data, as whoever
   reads makes the same one. They have to be the same each time, whatever
   a stream has. They are made in integers, and `h264_transform_proof.cc`
   proves that the transforms cannot overflow. That nothing else does, or reads
   outside of a picture, is tested with numbers that no stream should have, which
   also ran under the address and undefined behaviour sanitizers. That they are
   the standard's is tested against x264 and FFmpeg.
   The headers of transport and program streams (`transport_pack.cc`,
   `program_stream_pack.cc`) have no proof either: they are coded as the slices are,
   by one class that writes and reads. The tests have packets of random bytes and those at every limit of their fields.
4. **Every long loop of the pure core**, by induction as above. The tool
   checks the start, the step and the end. That these add up to the whole
   file, and that layer upon layer adds up to the whole chain, is for
   Lean (below).
5. **The graph** (section 6.5, "Recursion"): a commit never makes a
   circle, so rebuilding ends; and replacing a stored object by a recipe
   that gives the same bytes changes no object over it. By induction over
   the graph, this carries the commit gate's promise to any depth. The
   check for circles is proven with crux-llvm, up to a stated size of
   graph; the induction is for Lean.
6. **Third-party decoders and encoders:** no access out of bounds, and
   decode(encode(x)) = x, for the units that the codec works in, up to a
   stated size. For an audio codec those are the predictor, the entropy
   code of the residual, and one short frame. The proof is of the
   portable C code, so that is what refold must build: the SIMD and
   assembly variants are left out, or tested against it. A library's
   loops were not written as steps, so its proofs keep their bounds
   unless refold changes the library.

Each proof states its bounds, and has a planted bug that it must find.

**What stays unproven,** and what covers it:

| Not proven | Covered by |
|---|---|
| third-party units larger than the bounds | the commit gate refuses what came back wrong |
| preflate, zlib, FLAC, libarchive and the LZMA libraries, at any size: nothing of them is proven yet, though point 6 asks for it. (That two versions of zlib do the same is proven, section 6.8, not that either is right.) Nor is what refold does around them, such as where a run of a Deflate stream ends | the commit gate and the check of every read refuse whatever wrong bytes come out of them, and they run where they can reach nothing else (below). There are also tests of every stream of 2 bytes, of every wrong bit in a small zip and of random damage, which also ran under the address sanitizer; and when a file is made again, a hash is checked before preflate gets a record |
| that nothing else in the process that decides has a fault of memory: the hash, Abseil, the reading of recipes and notes | crux-llvm for the steps that are proven; tests |
| that the premises and the models in Lean say what the C++ does | reading them beside each other; the full round trip of every conversion, before it commits |
| that the bytes a `Bytes` reads are the same each time, and those of the file | the full round trip; the hash |
| that a later run, or a later version, of refold rebuilds what the run at the commit rebuilt | the check of every read (section 7.0); pinned outputs; frozen recipes (section 6.5), no threads, clock or global state in the core; a proof that other code gives the same bytes before it replaces a released function (section 6.8); `verify` of the store with a new version before the old one is given up |
| the machine code: the proof reads LLVM bitcode, built with other flags than the program | the same round trip, made by the program that will serve the bytes; its tests |
| crux-llvm, its model of memory, the solver and the stand-ins | the planted bugs; the round trip |
| the disk, the memory and the kernel | at the commit, the stored objects are synced and read back; afterwards the strong hash, checked on read and by `verify`. A hash finds damage and repairs none: that takes parity or a second copy, which is not refold's |
| the hash itself: two contents with one hash | comparing the bytes, not only the hashes, at the commit |

So the two work together. The round trip shows that this file came back,
on this machine, on this day. The proof shows that the code which decided
so cannot be fooled, and that a unit cannot be lost for some input that
nobody has met yet. **Neither replaces the other: no proof lets a
conversion skip its round trip.**

**A process of its own for what is not proven.** A library that writes
over other memory could change what the gate compares or what `gc` holds
for needed, and no check in the same memory is safe from that. So every
function that unpacks or packs runs in another process
(`refold/isolated.h`). Before the function starts, that process gives
up, through seccomp, every file of refold, every name on every disk, the
network, and the right to signal, start or change a process. It asks for
its inputs, and refold reads and checks them. It gives bytes back, and
refold hashes and compares those itself, in memory that the library
never had. One more process, which has a single thread and does nothing
else, starts them all (`refold/starter.h`): so refold itself may have
several threads, as the daemon has to. All that a fault can do then is
to give wrong bytes, which the hash finds, or no bytes. This holds for a
library of any size and for faults that nobody thought of, which a
bounded proof of the library would not; such a proof is still what shows
that every sound input converts.

What decides about deleting has to be sound itself. `gc` is a run of its own
that never calls a borrowed codec in its own process, and it reads the
stored bytes from the disk again and makes every object again before anything
goes. A run that packs, such as `ingest` or `recompress`, does call
some while it looks for a form, before it commits. So nothing it did is
relied on when something is deleted: before originals outside the store
are removed, `verify` has to pass in a run of its own.

What this rests on: the kernel's separation of processes and its seccomp
filter, and the short code that answers the other process, which takes
nothing that it says for granted. `isolated_test` tries what a library
gone wrong could try, and sends 648 answers that make no sense.

**Lean 4 puts the steps together** (russ, 2026-12-26), in
`refold/core/proof/lean`. A theorem there takes what crux-llvm shows of a
step as its premises, check by check, and a model of the loop around the
step, and holds for files of any length that 64 bits can count:

- `compare_same`: only the same bytes pass the commit gate.
  `compare_passes`: the same bytes do pass, if no read fails.
- `checkPieces_together`: the pieces that are kept of a container are the
  container, whatever a splitter proposed.
- `join_has`: objects put one after another read as their bytes, one
  after another.
- `reaches_not`: if the search for a circle does not find an object, no
  recipe under the new one needs it.
- `commit_makes`: what a commit took, the store answers with the bytes
  of the original that the gate compared.
- `check_proves`: whatever the kept hashes say, a part that passes the check
  of a read is the original's, as long as no two contents have one hash.
  `check_passes`: with the hashes that were kept, every part passes.
- `nothing_is_lost`: whatever is put, committed, restored and removed, in
  any order and at any depth, the store still answers every object that
  it answered before, with the same bytes. It takes for granted that the
  disk keeps what was synced, so it says nothing of damage and its
  repair; that a function stays in the program and gives the same bytes
  each time; that two contents never have one id; and that there are
  files and memory enough for all that lies under an object.
- `no_root_is_lost`: nor does `gc --delete` change anything of an object that
  the store was asked to keep, however often it comes between those. It rests
  on the set of what is needed having the roots and the inputs of each
  recipe in it, which `Store::Free` checks before it removes anything.

- `cost_is_constant`: if each part of an object takes at most a fixed amount of
  work and needs at most a fixed number of other parts, then one number
  bounds every read of every object with the same number of layers, however
  large it is. The
  versions of `unpack`, `unrar` and `unrar4` without checkpoints have parts
  of any size, so it says nothing of them.
- `calculated_is_enough`: a read is over no later than `refold/read_time.h`
  calculates, if none of its parts takes longer or needs others than were
  calculated, in whatever order the cores make them, as long as none waits
  while there is one to make. What a part takes is not proven, but tested
  (section 6.0). That a part which two others need is made once is taken for
  granted, and what the functions take that only pass bytes on is left out.

Two things stay by hand: that a premise says what the check in C++ says,
and that the model of a loop is that loop. A test fails if the code of
the files that they were written from changes, so that somebody looks. Like crux-llvm, Lean is pinned and run by Bazel, and it is
a tool of the tests only: nothing that refold ships depends on it.
Whole codecs are proven this way:
[lean-zip](https://github.com/kim-em/lean-zip) has a theorem that
decompressing what it compressed gives back the data, at every level, for
any input up to the size limit that it is given. That is a proof of Lean
code and not of the C and C++ that refold runs, so it replaces nothing
here. It shows that the tool is up to it.

Tools that were read about and left aside: CBMC proves loops of any length
with loop contracts, but its documentation shows them for C only; the
loop invariants in crux-llvm's own library are described there as highly
experimental, and the induction above does without them.

## 8. Deployment under a union filesystem

The intended setting is a file server whose data disks are pooled by a
union filesystem (mergerfs), exported over NFS and SMB, protected by a
parity tool that reads the disks directly (SnapRAID), and backed up by
disk path.

Placement:

- One daemon, one mount, for example `/mnt/views`, holding each view at
  its union-relative path.
- That mount is added to the union as one more branch, read-only. The
  union then shows view files and residue in the same directories.
- The daemon reads archives through their disk paths, never through the
  union it is a branch of: a view reading through the union would loop
  back into itself.
- Mounted from `/etc/fstab` as a `fuse.refold` type with a mount
  helper, so the service manager owns the daemon's lifetime.

Interactions, each **to verify** by test before relying on it:

- **A FUSE branch in mergerfs.** Lookups, `readdir` merging, inode
  calculation, `statfs`, and that mergerfs's own I/O passthrough simply
  falls back to normal I/O for files on this branch.
- **New files from an rsync.** With a path-preserving create policy, a
  file created in a directory that exists only on the read-only view
  branch should be created on a writable branch with the path cloned.
  rsync writes a temporary file in the target directory and renames it;
  that should stay on the writable branch. Deleting or changing a view
  file through the union must fail cleanly (`EROFS`) and leave the view
  intact (see the open question on whiteouts, section 13).
- **rsync's quick check** (size and mtime) finds every view file
  unchanged against a source tree identical to the ingested one,
  including directory times, with `-a`, and with `-H` for hard links.
  `rsync -c` reads everything and must also pass, slowly.
- **NFS and SMB** export of the union with view files: stable handles
  across a daemon restart, no stale-handle errors.
- **Parity and backup** tools that read disk paths do not see the view.
  The archives stay ordinary protected files. The manifest lives on a
  protected path; index and block cache do not. Backup file sets should
  exclude the view mount explicitly, so the unpacked content can never
  be backed up a second time.
- **Drive spin-down.** Serving metadata must not touch the archives: a
  directory listing or `stat` storm (rsync's quick check, a media
  scanner) reads only the manifest. Archives are opened on first data
  read, and closed again when idle so a disk can spin down.
- **A torrent client** seeding the same archives concurrently: both only
  read.
- **Writers of xattrs** (checksum taggers) get `EROFS` on view files and
  must tolerate or skip the branch.

## 9. The daemon

- Built on fusewire (section 11), which speaks the FUSE protocol to
  `/dev/fuse` itself, without libfuse. Read-only (`EROFS` for every
  modifying operation), `default_permissions` with `allow_other`, as a
  union branch needs. Section 9.1 lists what fusewire still lacks.
- Immutable content while a manifest version is live: long attribute and
  entry timeouts, `FOPEN_KEEP_CACHE`, so the kernel page cache does the
  work for repeated reads and the daemon is not asked twice.
- Multi-threaded: metadata never waits behind a decode. One decode per
  block at a time; other readers of the block wait on it.
- Several blocks at once: `refold/read_ahead.h` makes all the parts that one
  read needs at the same time, those of the inputs too, and the next parts where
  somebody reads on and on. There are as many threads as cores, but 16 at most,
  each with a process of its own at every layer. At most 32 MiB of an object are
  read ahead, once somebody has read a MiB on end, and 128 MiB of parts are kept
  for all objects. A part of more than 16 MiB, as a block of an .xz may be, is
  made by itself, and stays with the process that made it. Measured on 4 cores
  (2026-12-28), with one core before: 24 seconds of 1080p at 4 Mbit/s took 15
  seconds instead of 54, and at 11 Mbit/s 27 instead of 99.
- Memory: metadata from the manifest by lookup, not loaded; decoder
  dictionaries are the unavoidable cost (up to the archive's dictionary
  size per active decode: 305 MiB for one archive here). Limit
  concurrent decodes so the total stays under a configured budget, and
  queue beyond it.
- Readiness and shutdown by events, not sleeps: the mount helper returns
  when the filesystem is serving (`Type=notify` or the fuse mount
  completing), unmount drains in-flight reads.
- Reload on `SIGHUP` or a control command: pick up new or replaced
  manifests without remounting.
- Logs to the journal; a `status` command and a metrics file for the
  Prometheus textfile collector (views, files, archives missing or bad,
  cache size, decodes, errors).
- Runs as any user: nothing in the daemon, the CLI or the store assumes
  root or a particular account. The usual deployment is a dedicated
  unprivileged user that can read the stored objects; `allow_other`
  mounts then need `user_allow_other` in the FUSE configuration.
  Presenting recorded owners, modes and ACLs to other users, and
  enforcing them, is done by the kernel (`default_permissions`), not by
  the daemon's own identity.
- All locations (manifests, content store, index, block cache) and the
  caches' size limits are configuration, with no built-in paths.

### 9.1 What fusewire still lacks

fusewire was written for dcfs, a single-threaded daemon that runs as
root. Read from its source on 2026-12-27 (dircachefs `6504d4e9c`), it
needs the following before the daemon above can be built on it:

- **Use from another project.** Its Bazel targets are visible only inside
  the dircachefs repository, and its code is in the namespace `dcfs`.
- **The mount type.** It is the constant `fuse.dcfs`; refold's is
  `fuse.refold`.
- **Serving more than one request at a time.** `SessionLoop` reads,
  serves and answers on one thread, so a slow decode would hold up every
  `stat` and `readdir`.
- **Mounting without root.** It has the data for a direct `mount(2)`,
  which needs root, and neither runs `fusermount3` nor takes a
  `/dev/fuse` descriptor that a privileged parent has already mounted.
- **`FOPEN_KEEP_CACHE`.** The reply to an open carries passthrough and no
  other open flag.
- **Birth time.** It answers `FUSE_STATX` with `ENOSYS`, so `statx`
  reports no birth time (section 5.1).

It serves FUSE protocol 7.41 (Linux 6.12) and later, so that is also the
oldest kernel the daemon can run on. The library and the command-line
tool do not use fusewire.

## 10. The command-line tool

One program, `refold`, with subcommands. Everything the daemon can do
the CLI can do without it; everything that changes the store or a
manifest is CLI only. Every subcommand has a dry run that reports what
it would do, machine-readable output (JSON lines), and an exit status
that reflects any mismatch.

Building views:

- `ingest --tree DIR --archives DIR [...] --view NAME`: read-only over
  both. Pairs archives with directories (same stem, several archives
  per directory, nested archives, a common top directory dropped),
  matches files to members, writes a manifest and a report: files
  mapped, files no archive reproduces with the reason for each, sources
  failing their own test. Never modifies the tree. Until views have names it is
  `--archives=DIR,... ingest TREE`, which prints the manifest's id. It pairs
  nothing: it unpacks every 7z, zip and rar archive and finds the files by their
  hashes. An archive that it needs is located where it is, or copied into the
  store if the tree has it too. What the store has without a located file is not
  made to need one.
- `ingest --from-source SOURCE... --view NAME`: a manifest from what the
  sources themselves record (section 6.1).
- `index VIEW`: build or rebuild indexes; resumable; idle priority.

Changing what is stored:

- `recompress OBJECT|VIEW [--to ENCODING]`: plan and carry out section
  6.5 for the named objects: store the better encoding, prove the round
  trip, report the saving. Does not remove the original; prints what
  became removable. Until there are manifests, it takes the path of a
  disc's `.cue`, `.gdi` or `.ccd` file.
- `restore OBJECT|VIEW`: make derived objects stored again.
- `list-loose VIEW` / `list-removable`: print the loose files, or stored
  objects, that a passed `verify` proved redundant, for the operator's
  deletion step to consume. Print only.
- `upgrade [OBJECT...]`: find better forms for what is stored; lists, and
  with `--apply` changes (section 6.8). `--mode=deep` or `--mode=normal`
  changes the mode of the roots that are named, and never that of all.
  `put`, `locate` and `ingest` take it for what they store.
- `roots`: each file and tree that was asked for, and its mode.
- `limits`: how long a read may take in what the store packs from now on.
  `--open=TIME`, `--play=TIME` and `--cores=NUMBER` change them.
- `gc`: list the cache entries, former forms and objects that nothing needs,
  and with `--delete` remove them (section 6.8).

Reading without a mount:

- `cat OBJECT|VIEW:PATH [--range A-B]`: the bytes to standard output.
- `extract VIEW[:PATH] DEST` / `materialize VIEW DEST`: the reverse of
  ingest. Rebuilds a loose tree, or part of one, into an empty
  directory from the manifest, the stored objects and the recipes,
  checking every byte, with all metadata a real filesystem accepts
  (section 5.1). A view is therefore never a one-way door. Then it reads the
  whole tree again and reports every difference. Until views have names, it
  takes the id of a manifest. It does not share extents between files yet.
- `ls`, `stat`: names and recorded metadata from a manifest.
- `forget OBJECT`: what `put`, `locate`, `recompress` or `ingest` kept is no
  longer asked for. `gc` can then remove it.
- `functions`: each function and version that the store's recipes need, how
  often, and whether this refold has it.
- `explain OBJECT|VIEW:PATH`: the chain of recipes and stored objects a
  file depends on, and which of them are cached.

Checking:

- `verify VIEW [--against TREE]`: section 7.
- `status`: views, sources missing or changed, cache use, per-archive
  saving against cache held (section 6.5), errors.

Serving:

- `mount` (the helper used by the mount unit), `reload`.

## 11. Implementation constraints

- **Repository:** its own, `github.com/eatnumber1/refold`, with this
  document as the first file. Each component (dcfs, bedrock, fusewire,
  refold) is a separate GitHub project; the plan of one private monorepo
  that exports them is dropped (decided 2026-12-26).
- **Build:** a Bazel module, dependencies through Bazel, tests that run
  the real programs.
- **Shared libraries:** refold depends on two sibling projects.
  - *bedrock:* system calls with typed descriptors, `absl::Status`
    helpers, child processes and `/proc`, and the pinned C++ toolchain.
    `MODULE.bazel` pins a commit of `github.com/eatnumber1/bedrock`, and
    targets are written `@bedrock//bedrock:status`.
  - *fusewire:* the FUSE protocol layer, for the daemon only. Not ready
    (section 9.1).
- **Licence:** PolyForm Noncommercial 1.0.0 (`LICENSE`), as dcfs and
  bedrock have.
- **Language:** C++; `-Wall -Werror`; two-space indentation; no trailing
  whitespace.
- **Decoders:** do not write compression codecs or format parsers from
  scratch where a maintained library exists. Candidates: the
  public-domain LZMA SDK (its decoder exposes the state needed for
  checkpoints, and it parses 7z containers and filter chains), liblzma
  (0BSD), zlib, bzip2, zstd (BSD; has a seekable format),
  libarchive (BSD; lists and sequentially reads tar, cpio, zip, 7z, rar
  including RAR5, cab, lha, xar and ISO 9660 with Rock Ridge and
  Joliet: good for ingest and the baseline, not for random access),
  libchdr (BSD) for CHD. Some formats have only copyleft reference
  implementations (RVZ/WIA in Dolphin, several image formats in libcdio
  and libmirage). GPL code cannot be linked into refold, because the GPL
  does not allow the noncommercial restriction to be added: for such a
  format, reimplement from its documentation or leave it out. Layers are
  plug-ins behind one interface so that such a choice stays local.
  Checkpointing needs decoder internals, so expect to vendor the LZMA decoder with a small, clearly
  separated extension rather than patch a system library. Check each
  licence before vendoring; unrar's own source carries a restriction,
  prefer libarchive for rar.
- **No sleeps or timeouts as logic** in code or tests: wait for the
  event itself; a timeout may only turn a hang into a failure.
- **Proofs:** crux-llvm through `@bedrock//bedrock/proof`, as test
  actions in the ordinary build (section 7.1). New code of the pure core
  comes with its proof, or with the reason why it has none.
- **Tests** must be able to fail, and never depend on machine speed. They
  use archives of made-up data, which the real programs, pinned by hash,
  pack during the build: TorrentZip's own for a zip with its mark, not zlib
  in its place (decided 2026-12-27). A test that has to use a stand-in says
  for what and why. No archive is checked in without the owner's approval
  (`docs/rules/data`). RARLAB's own program makes the `rar` files; the
  owner reviewed its licence and allows it (2026-12-27).

## 12. Milestones and acceptance

librefold comes first (russ, 2026-12-26). Milestones 2 to 6 need the
command-line tool only; the daemon follows.

1. **Measure for real.** Parse 7z containers; run the sparse-checkpoint
   measurement on actual 7z streams across a whole collection, per
   method. Deliver the table of index size against spacing, the share of
   blocks small enough to need no index, and what PPMD and BCJ2 archives
   cost under the baseline. Decide default spacing. *Accept:* numbers
   recorded; go/no-go on checkpoints confirmed.
2. **librefold, the core library, with the layer interface, manifest,
   ingest and materialize** for zip, 7z, rar, several
   archives per directory, nested archives, hard links, non-UTF-8 names,
   the content store, and every row of section 5.1. *Accept:*
   deterministic output; files no archive reproduces listed with
   reasons; results agree with an independent size-and-CRC comparison;
   a fixture tree holding every kind of data in section 5.1 survives
   ingest then materialize unchanged, apart from what a real filesystem
   cannot be told to set; the proofs 1 and 2 of section 7.1 pass, and so
   does 3 for each transformation that exists; the build check of
   section 4.4 fails for a tool that uses a codec directly.
3. **Checkpoints** for LZMA and LZMA2 with simple filters, and deflate.
   Done for 7z and zip, with PPMD and BCJ2 too, and for RAR 3 to 5.
   *Accept:* the equivalence proof of section 7 passes on every block of
   a real collection; random-read tests compare against the baseline
   byte for byte; the bytes decoded for a
   read stay under the constant of section 6.0, counted, on streams of
   growing length.
4. **Recompression** (section 6.5): disc images stored as CHD,
   with FLAC audio; damaged containers (section 6.7); zip skeletons; the deterministic packer and reconstruction
   data paths for deflate; `recompress`, `restore`, `explain`.
   *Accept:* for a set of real archives, the rebuilt archive equals the
   original by strong hash and by torrent piece hashes; determinism
   tests pass across machines; the report states saving per archive and
   which streams stayed stored; every kind of damage in section 6.7's
   table, made on purpose in generated files, comes back byte for byte
   with no more raw bytes than the table says; the proofs of section 7.1
   pass for the codecs in use, and Lean checks that the
   steps add up; a generated zip of a disc
   image with subchannel data comes back through at least three layers
   of recipes, and `restore` of the CHD between gives one that chdman
   verifies; a random read of a rebuilt
   archive stays under the constant of section 6.0.
5. **tar and stream codecs:** tar, cpio, ar; gzip, bzip2, xz, zstd with
   their indexes; `ingest --from-source`. *Accept:* fixtures made with
   the real tools, including pax archives carrying xattrs, ACLs, sparse
   files and hard links; random reads equal the baseline; index size
   and seek cost measured on a large single-stream `.tar.gz`, `.tar.xz`
   and `.tar.zst`.
6. **Images:** ISO 9660 (Rock Ridge, Joliet) and UDF; raw `bin`/`cue`;
   CHD and CSO first among the compressed formats, then the others of
   section 6.2; joins, including stored multi-volume rar; the decoded
   image presented as a file. *Accept:* the presented image is byte for
   byte what the format's reference tool extracts; files inside match a
   kernel loop mount of the same image, names and metadata included;
   audio and mixed-mode discs round-trip as images.
7. **Baseline daemon:** read-only FUSE over a manifest, every format that
   librefold reads, by its index or whole. Needs fusewire with the gaps of
   section 9.1 closed; nothing before this milestone does. *Accept:* `diff -r`
   and a comparison of everything in section 5.1 between the loose tree and
   the mounted view show nothing, on fixtures and on one real archive; `rsync -aHAX -n --itemize-changes`
   from the loose tree to the view lists nothing; faults (archive
   removed, truncated, replaced; cache full; cache corrupted) give `EIO`
   and never wrong data.
8. **In a union:** the section 8 interactions under mergerfs, with NFS,
   and a torrent client that seeds a rebuilt archive.
   *Accept:* each item verified, or its limitation documented.
9. **First real deployment** of one small-file collection: mount beside
   the loose tree, full `verify`, then remove the loose files. *Accept:*
   union tree identical before and after.
10. **Large and seeded packs:** measure one; extend formats or tuning as
   it requires.

## 13. Open questions

1. When a mirror's source changes or deletes a file that the view
   serves, rsync cannot change it in place. Accept the error, or support
   "whiteouts" so the union can shadow a view file with a loose one?
2. Should `user.shatag.*` xattrs be presented (read-only) so checksum
   taggers see view files as already tagged?
3. Size limits for the index and block cache, and the eviction policy
   when the limit is smaller than what active use needs.
4. Security attributes at mount time: are `security.*` labels and file
   capabilities honoured or only reported; are setuid bits and device
   nodes ever live, or is the mount always `nosuid,nodev`?
5. Files with hard links outside the ingested tree: which of the two
   choices in section 4.1 is the default?
6. Owner and group: present the recorded numeric ids always, or offer a
   mapping by name for a view moved to another machine?
7. **Proof before an original may be removed** (section 6.5): is the
   round trip plus the torrent's piece hashes enough, or must the
   original also be known to exist on a verified backup?
8. **Which exact re-encoders first?** Proposed: the TorrentZip packer,
   the common deflate encoder through reconstruction data, and CD images
   with compressed audio; then measure how much of a real collection those
   cover before adding more.
9. **Seeding from derived archives:** how large may the constant of
   section 6.0 be before a torrent client gives up on a piece?
10. **The saving threshold** below which a stream is left stored rather
   than derived.
11. *Settled 2026-12-26:* librefold, with recompression, is built before
   the daemon (section 12).
12. *Settled 2026-12-27:* the licence is PolyForm Noncommercial 1.0.0
   (section 11).
13. **The supported set** (section 6.2) follows one library. Is
   anything in section 6.6 wanted sooner, or anything in 6.2 too rare to
   carry in the first versions (the 8-bit and 16-bit disk images, `arj`,
   the legacy zip methods, WIM, the virtual disks, each found only a
   handful of times)?

14. *Settled for now, 2026-12-26:* stored discs are CHD, and their audio
   is FLAC (section 6.5). *Changed 2026-12-27:* of a CHD and what the
   sectors hold, the smaller one is stored. *Since 2026-12-28* the sound in the
   latter has a form of its own, which is smaller than FLAC.
15. *Settled 2026-12-26:* a read may be slow by any constant, never by
   an amount that grows with the size (section 6.0). The strongest
   compressor is the default, and one of extreme cost is the owner's
   decision (section 6.5).
16. *Settled 2026-12-26:* Lean 4 is added beside crux-llvm, for the
   argument that the proven steps add up to whole files, after the first
   steps are proven (section 7.1).

17. **May an upgrade free space as it goes?** Until `gc` the old and the new
   form are both there, so to upgrade a whole store needs room for the new
   forms of all of it. Proposed: no, and a store that is nearly full is
   upgraded in rounds, some objects and then `gc`.

## 14. Related work

- **ratarmount, rapidgzip, indexed_gzip, zran:** checkpoint indexes for
  gzip, bzip2, zstd and xz, where a checkpoint is small. They do not
  give random access inside a 7z solid LZMA block; their index designs
  (and rapidgzip's sparse windows for deflate, the same idea as 6.3)
  are worth reading first.
- **archivemount, fuse-archive, avfs, fuse-zip** (the first, third and
  fourth are in Ubuntu's archive): mount one archive, sequential
  decompression underneath, no layout manifest, no metadata override.
- **fuseiso, the kernel's loop mounts, cdemu, chdman, maxcso, Dolphin:**
  each handles one layer (a filesystem in an image, or one image
  format). None composes layers, serves a recorded layout, or presents
  the decoded image from a compressed one as a file without writing it
  out.
- **7-Zip / p7zip:** no random access within a solid block.
- **squashfs, EROFS, DwarFS:** repacking formats; see section 1.

## 15. How well this document has been checked

So that the implementer knows what to trust:

- **Surveyed on real data:** which formats exist and in what
  proportions (sections 3 and 6.2), from a file-name census of a whole
  library and the member lists of about 8,000 sampled archives, listed
  with 7-Zip and Python's zipfile, one level deep (two for zips inside
  zips). A sample, so a rare format inside some container can have been
  missed; about 1,000 files named `.iso`
  could not be opened by the lister and were classified by where they
  sat, not by content.
- **Measured on real data:** the figures in sections 1, 3 and 6.3. The
  checkpoint figures have the caveats stated there (one archive, and a
  recompressed stream rather than the original); milestone 1 repeats
  them properly.
- **Checked against the Linux kernel source (7.0):** what a FUSE
  filesystem can present in section 5.1: `statx` with birth time, file
  attribute flags, `SEEK_HOLE`, POSIX ACLs, special inodes, and the
  absence of `fiemap`. Section 9.1 comes from reading fusewire's source;
  fusewire has not been run with refold.
- **Built and exercised as a prototype** (a script, not this design's
  code): matching loose files to archives by content, recording
  metadata including xattrs and ACLs, storing unmatched files by hash,
  and rebuilding a tree that compares equal. That is the basis of
  sections 4.3, 5.1 and `materialize`.
- **Written from memory of the formats, not from their specifications
  or reference implementations:** every per-format statement in the
  tables of sections 6.2 and 6.6 other than zip, tar, gzip, bzip2, xz
  and 7z with LZMA. In particular the block structures of the disc-image formats
  (CHD, CSO, GCZ, WIA, RVZ, WBFS, DMG, PBP and the console formats),
  and LZMA2 chunk resets. Verify each before implementing it. The raw CD
  sector is verified (2026-12-27): `refold/cd_sector.h` rebuilds every
  sector of two public images that other tools wrote, one of mode 1 and
  one Video CD of mode 2 in both forms, which had no headers.
- **Written from memory of the tools:** what TorrentZip guarantees, what
  the preflate and precomp tools can reconstruct and at what cost, and
  how stable the common deflate encoder's output is across versions
  (section 6.5). The whole of section 6.5 is reasoning, with no
  measurement behind it yet.
- **What crux-llvm can do** (section 7.1): from its README and its
  limitations page, and from dcfs's notes on using it, read 2026-12-27.
  No proof of refold's code exists yet, so which bounds are practical
  for a codec is unknown. The table of section 6.7 is reasoning from the
  formats, with nothing built.
- **Not tested at all:** every interaction in section 8, the memory
  behaviour in section 9, and the seeding behaviour in section 6.5.

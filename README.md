# refold

refold stores data in one encoding and presents it, byte for byte, in any other
that it can derive. [DESIGN.md](DESIGN.md) says what it is to be. What exists so
far is `measure_7z`, the tool of its first milestone.

## Measuring archives

`measure_7z` answers whether an index into a long 7z block is small enough to
be worth keeping ([the design](DESIGN.md), "Sparse checkpoints for long
streams"), and what else a collection of 7z, zip, rar and tar archives holds. Each
member of a zip archive counts as a block, and so does a whole rar or tar
archive. For each block of each archive it

- decodes the whole block, checks it against the CRC-32s in the archive, and
  takes the time and the decoder's memory;
- counts what checkpoints at each spacing would store in its LZMA, LZMA2 and
  Deflate streams;
- finds the settings with which zlib makes a Deflate stream again, bit for bit;
- hashes each member, recognises its type by its content, and does all of this
  again for a member that is itself such an archive, also one of rar in several
  volumes;
- counts the sectors of a member that is a raw image of a CD, and how many can
  be made again from their user data.

It reads the packed bytes once. Only an archive's headers, a small part of it,
are read twice, and the packed bytes of a zip member that is damaged.

It opens archives read-only and writes nothing but its records, and copies of
archives inside archives, which have no names and are gone when it ends. It
needs no root, and an x86-64 Linux machine with
[Bazel](https://github.com/bazelbuild/bazel/releases) 9.2.0 or
[bazelisk](https://github.com/bazelbuild/bazelisk):

```bash
bazel build //refold:measure_7z
nice -n 19 ionice -c3 bazel-bin/refold/measure_7z \
    --json="$HOME/7z-survey.json" --paths_from=paths > 7z-summary.md
```

`paths` has archives and directories, each ended by a NUL byte, as
`find -print0` writes them. They can also be arguments. A directory is searched for
names that end in `.7z`, `.zip`, `.rar`, `.tar`, or in what a compressed tar
archive is called, such as `.tar.gz` or `.txz`. The volumes of a rar archive
have to be given together, with `--sets_from`: one that is given alone is not
unpacked. That list also takes [loose CD images](#loose-cd-images). The other
options:

| option | default | |
|---|---|---|
| `--spacing` | `4MiB,16MiB,32MiB,64MiB,128MiB,256MiB,1GiB` | distances between checkpoints |
| `--sets_from` | | a file of archives in several volumes and of loose CD images: the path of each file ended by a NUL byte, in any order, and each set of files by one more |
| `--jobs` | 1 | archives measured at the same time |
| `--memory` | `4GiB` | about the most that all jobs take together; a block that needs more is not measured |
| `--spool_dir` | `/var/tmp` | where archives inside archives are copied to |
| `--spool_limit` | `4GiB` | the most of them for one block; more is counted as not measured |

The program counts the archives on standard error as it finishes them. Ctrl-C
ends the run and still prints the summary of what was finished. **The same
command goes on from there**: it passes over the archives and the blocks whose
records are in the file, unless the archive's size or modification time has
changed. Only one run at a time can use the file. Only the blocks that were being measured are lost. It tries again what
failed for want of memory or because of an input or output error, for which it
reads the whole block again, also if it was an archive inside that failed. With `--json`
and no archive it only prints the summary.

The summary, on standard output, **names no file**, archive, directory or
member, and neither does standard error unless it reports an error of the
records' own file.

The exit status is 0 if everything was measured, 1 if something was not (the
summary counts it by reason, and the records say more) or a result could not be
written, and 2 for a wrong command line or a records file of another kind or
other spacings. A run whose records can no longer be written stops and prints
its summary.

### The records

The file that `--json` names has the archives' paths, so only its owner can read
it. Each line is a JSON object:

- The first has the version of the form and the spacings.
- One with a `block` and a `record` is written as each block is finished.
- One with an `archive` ends an archive.
- One with a `failure` says why a path could not be opened or searched, or is
  null when it could be again.

The record of a zip archive has a `mark` that says whether it has TorrentZip's,
and whether the directory still matches it. Its members are taken in the order
in which they lie in the file, in groups of up to 1,000 members or 256 MiB, and
a `block` line has such a group: its `streams` are the records of the members
that are not empty, each like that of a block, with a `zip` for what the
headers say of it. In the record of a Deflate stream, `zlib` lists the
`settings` that make the stream, and has the `longest_prefix` that any of them
makes. If more than the first 64 MiB of the output would have to be compared,
`complete` is false.

A rar or tar archive has one block, which is unpacked from front to back: RAR 3
and 4 by refold's own decoder, RAR 5 and tar by
[libarchive](https://www.libarchive.org/). Its record has the
`packed_blake3` of each volume, and for rar the settings of the members, each
with how many `members` have it. `failed_members` counts by reason those that
could not be unpacked; those behind a fault that libarchive does not get past
are `not reached`. A member of a rar archive `could not decode` if a decoder
failed on it or its checksum is wrong, which may be the decoder's fault. Only what
is stored, and read without libarchive, is called `damaged`. What it cannot unpack by the word of the headers is not read
at all: an archive of RAR 7, one with a dictionary of more
than 64 MiB, or one with metadata of itself (RAR's `-ams`). `links` counts the
symbolic and hard links, which have no contents. A sparse file in a tar archive
is unpacked with its holes, if all holes of the archive are less than 256 GiB.
`bytes_after_end` counts the bytes behind the end of a tar archive that are not
zero: there may be another one, which was not read.

A tar archive may be compressed with gzip, bzip2, xz or zstd. Its archive record
then has the `compression`, and its block the `tar_bytes` that the file unpacks
to and their `unpacked_blake3`, which is that of the same archive without
compression. `packed_after_end` counts bytes behind the compressed data. For gzip,
`gzip` has what the header says of the program, and `zlib` is as for a member of
a zip archive; it can match only a file that gzip made in one piece. A compressed
file that holds no tar archive is only recognised, and as a member just counted;
so is a member that is damaged before the archive's first file.

Volumes that lie in another archive are `in_volume_set`, and the
records of the archives that they make are in the `volume_sets` of the block or
group that has them, or of the 7z archive if they lie in several of its blocks.
A run that goes on with such an archive reads those blocks again.

The `path` of a set given with `--sets_from` is that of the volume whose name
sorts first, and says how many more there are.

Those of blocks and archives begin with the archive's `path` (with what is not printable
ASCII escaped), `size` and `modified_ns`. What was not measured has a `reason`
and a `detail`. The record of a block has its coders and their settings, the
times, a `spacings` list and a `members` list. A member has no name, only its
size, CRC-32, BLAKE3 hash, type and, if it is an archive, an `archive` with
that archive's record and, in `block_records`, those of its blocks. An image of
a CD has a `cd_image` with the counts of
[cd_image_scanner.h](refold/cd_image_scanner.h). After the first 100,000
members of a block, with those of the archives inside it, only these two kinds
are listed, and `more_members` counts the others by type and by the number of
bits in their size. After 20,000 of the two kinds, `unopened_members` counts
those that were not looked into. After 20,000 blocks of archives inside, or 256
GiB of what they unpack to, `unmeasured_blocks` counts an archive's others. The
summary has both under "Not measured".

An archive's `content_id` depends on every byte of the file, so that two copies
have the same one. It is the BLAKE3 of the BLAKE3 hashes of its packed streams
and of its headers, and not that of the file: a block may have several streams,
which are read side by side. It is missing if a block could not be measured.

### Loose CD images

A CD image that is in no archive is given with `--sets_from`, as the set of its
sheet (`.cue`, `.gdi` or `.ccd`) and all the files that the sheet names. They may
be in different directories. A set is taken for a CD image if a name in it ends
in one of these, or in `.bin`, `.img` or `.iso`, so an image without a sheet can
be a set too. A directory is not searched for them. If an image has several
sheets, they belong in one set, as each set is read by itself. The first of them,
by name, that says something of a file is taken for it. Of two files with one
name, a sheet means the one in its own directory.

Each file is read once, but for the sheet and the headers of a WAVE file. The
record of the set has its `sheets`: how many tracks of each kind, files that are
missing, sessions, and the sectors of gaps that are in no file, or the `reason`
why a sheet was not understood. If a sheet cannot be read, nothing of its set is
until a run can. Each file has a `block` line, whose record has
the file's name as `loose_file`, its size, BLAKE3 hash and type, and:

- `cd_image` if its sectors are raw, by the word of the sheet or its front, or by
  its name and size if no sheet says what it is.
- `may_have_subchannels` if each sector may be followed by subchannel data, by
  the word of the sheet or by its name and size. It is not scanned.
- `samples` for a WAVE file with the samples of a CD: where they are. Its
  `cd_image` counts them alone.
- `subchannel` for a `.sub` file: how many bytes it takes as refold stores it.

The summary has a part of its own for them, and names no file there either.

### Cost of a run

On 2026-12-27, on a 4-processor cloud machine, one solid LZMA2 archive of 700
MiB unpacked and a dictionary of 64 MiB took 34 s with the default spacings, 11 s
of it for the plain decode, and 230 MiB of memory. At most, a block takes its
dictionary twice, an eighth of it more for each spacing, and twice the
dictionary, up to 1 GiB, for the bytes to compress with zstd. It does without
zstd if the memory limit is too small for that. The list of an archive's files
and the records of a block's members are not counted against the limit: 150,000
small files took 200 MiB.

A zip archive with one member of 668 MiB, packed at zlib's level 9, took 11 s, 2
s of it for the plain decode, and 13 MiB of memory. One with 20,000 small
members took 5 s: each is compressed again with 18 settings of zlib.

### What the numbers leave out

- The index is counted before any compression, and with zstd at its default
  level in a column of its own.
- Checkpoints stand at exact multiples of the spacing. LZMA2 streams often
  begin a new dictionary (7-Zip does it by default at every fourth dictionary
  size), and a checkpoint moved to such a place stores nothing. "Index if moved"
  is the size if each checkpoint less than half a spacing after such a place
  moves to it. A place where only the decoder's state begins anew is not used,
  as it saves no more than the state, about 16 KiB.
- For BCJ2, the spacing is measured in each of its LZMA streams' own output,
  not in the block's.
- A checkpoint in a Deflate stream may stand anywhere in a block of it. Its
  state is 24 bytes: decoding from it begins with the header of that block,
  which is read again from the archive.
- Methods other than Copy, Deflate, Deflate64, LZMA, LZMA2, PPMd (in 7z), Delta,
  BCJ2 and the branch filters are counted as not measured, and so are encrypted archives,
  multi-volume archives other than rar and blocks of more than four coders.
- An image of a CD that begins with audio and has subchannel data in the same
  file is not recognised. Members that may be one, by name and size, are counted
  and have `may_have_subchannels` in their record.
- A rar or tar archive gets no index: its checkpoints are not measured, those of
  a compressed tar archive neither. The memory of its decoder, at most 64 MiB for
  the dictionary, or 256 MiB if RAR 4 used PPMd, is not counted against the limit,
  and the record has the dictionary's part. For a tar archive compressed with xz
  or zstd it is the dictionary's size, which is not in the record. One of over
  1 GiB is unsupported.
- The members of a RAR 2 archive are not unpacked if they are compressed.
- Members that are archives of other kinds are counted, but not opened.
- The 7-Zip SDK passes over access times, so no record says whether an archive
  has them.

## CD images

The first parts of the CD image codec ([the design](DESIGN.md), section 6.5) are
libraries that no program uses yet:

- `refold/cd_sector.h` takes a raw 2352-byte sector apart into its address and
  its payload, and rebuilds the same bytes from them. Where the EDC or the
  ECC is not what the standard says, the payload is the sector as it is.
- `refold/cd_image_scanner.h` reads an image once, as a stream, and counts its
  sectors by kind, those that can be rebuilt, the faults of the others, and the
  size of its audio as FLAC.
- `refold/cd_sheet.h` reads a cue sheet, a GDI or a CloneCD control file into
  the list of the image's files and where its tracks are in them.
  It also reads a cue sheet's titles, performers and other fields, as
  [cue2pb](https://github.com/eatnumber1/cue2pb) does. The sheet itself has to
  be stored as it is.
- `refold/chd_reader.h` reads a CD image out of a CHD, MAME's compressed format,
  at any offset. Tests compare it and `refold/chd_writer.h`, which writes one,
  with MAME's own tool, chdman. It is one of the two forms of a stored disc.
  Subchannel data, as in a CloneCD image's `.sub` file, is kept with its sectors.
  A GD-ROM (`.gdi`) is written as chdman writes one.
- `refold/disc_set.h` puts the files of a cue sheet, a GDI or a CloneCD image
  into one CHD and says where each piece of them is in it. Of WAVE files it takes
  the samples. Other audio files, the sheet and subchannel data are not in it.
  If some of the files are missing, it takes the rest. A track that the sheet
  names as `.wav` may be there as `.ape` or another kind of audio file.
- `refold/subchannel_codec.h` stores subchannel data (a CloneCD `.sub` file): it
  predicts each sector from the one before and keeps the differences.
- `refold/disc_functions.h` has librefold's functions that make a disc's files
  again from the CHD and from the stored subchannel data.

A raw image is stored by what its sectors hold (`refold/cd_image_plan.h`), in an
archive or loose. One with a sheet is a CHD if that is smaller:

- `refold/cd_image_split.h` takes such an image apart into the data, the sound, what
  else there is, and a small record of what the sectors are, and makes it again. The
  data is packed in blocks of up to 64 MiB, and the sound is a record of its own. A
  sector in which something is wrong is kept whole.

It has to begin with a data sector, and subchannel data between the sectors is not
understood yet: such an image is stored as other files are, or, if it is loose, as
it is, and counts in `unplanned_cd_images`.

## GameCube discs

`refold recompress` stores a disc once, whether it is given as an image or as a GCZ
(`refold/gamecube_plan.h`). A second form of a disc that the store has needs a few
kilobytes more: the header, the table and the map, and 8 bytes for each block of a
GCZ, before they are packed. Of that it uses:

- `refold/gamecube_padding.h` makes the padding between a disc's files again. It
  looks random, but a known generator made it.
- `refold/gamecube_disc.h` takes the image of a disc apart into its data and a
  small map of the padding and of stretches of one byte, and makes it again. The
  images of one disc have the same data whether the padding is there or was wiped.
- `refold/gcz.h` reads a GCZ, the compressed image of the Dolphin emulator, and
  makes the same file again from its image and a record of 8 bytes for each block.

## The core library

librefold ([the design](DESIGN.md), section 4.4) begins in `refold/core`:

- `bytes.h`: `Bytes`, what everything is read through, stored or derived, and
  `Slice`, a range of one.
- `join.h`: `Join`, objects one after another.
- `pieces.h`: what a format provides so that its containers can be stored in a
  better form (`Splitter`, `Function`), and `CheckPieces`, which reads each
  proposed piece back and keeps as raw bytes what did not come back right.
- `gate.h`: `Compare`, the only maker of the evidence that a commit needs.
- `recipe.h` and `reach.h`: how an object is made of others, and the search that
  keeps an object from being needed to make itself.
- `manifest.h`: a tree of files with all their metadata, in which a file's bytes
  are an object.

`refold/store.h` keeps objects and recipes in a directory. An object's name is
the BLAKE3 of its bytes. A recipe is taken only after the object was made by it,
from what the disk has, and is byte for byte the original. Only `RemoveStored`
removes an object's bytes, and only after the recipe made them once more.

`refold/functions.h` lists every function that a recipe may name: a new one goes
there. `refold/planner.h` turns files into recipes, each as a list of pieces that
are made from stored objects or kept as they are, and has the store take them
all or none.

`refold/recompress.h` stores a disc: the sectors as a CHD or by what they hold,
whichever is smaller, subchannel data in a form of its own, and the sheet as it
is. It also stores a zip archive: what its
members unpack to, each in the best form for what it is, and a small record of
what the zip's packer chose, from which the same archive is made again. A rar
archive is stored in the same way, in one file or in volumes, if RAR 3 or 4 packed
it: what RAR 5 packed stays packed. Of a video, in whatever container, the H.264
slices are stored in about 5% less, those of H.265 in 2% to 14% less, and all
else as it is: `refold/video_pack.h` finds them, and `refold/h264_pack.h` and
`refold/h265_pack.h` store them. A transport stream (`.ts`, or `.m2ts` as on a
Blu-ray disc) is taken apart first by `refold/transport_pack.h`, so that its video lies in one
piece; its headers, about 4% of it, take almost nothing. So is a program stream (`.mpg`,
`.vob` as on a DVD, or `.pmf` as on a PSP disc), by `refold/program_stream_pack.h`. Of a camera's raw file, `refold/raw_photo_plan.h`
stores the samples of the sensor in about a third of their size
(`refold/sensor_pack.h`), if it is an uncompressed TIFF, as Sony's ARW is, or a
DNG, and in about half in a photo of a Lytro Illum. A DNG that has the camera's own
file inside takes little more than that file, which is stored once, also if it lies
beside the DNG. Of a JPEG picture, by itself or in any other file such as a PDF,
`refold/jpeg_plan.h` stores the scan in about a quarter less
(`refold/jpeg_pack.h`), also if it is progressive (`refold/jpeg_scans.h`). Of a
WAVE file with samples of 16 bits,
`refold/wave_plan.h` stores
the sound as a record (`refold/sound_pack.h`), as is done with the sound of
discs, and for the deep archive as a smaller one (`refold/sound_deep_model.h`).
Sound that a game has packed as on a PlayStation, or as CRI ADX, is found in any
file, and stored in about a quarter less than xz takes (`refold/adpcm_pack.h`).
What gzip or zlib has packed is found in any file too, as a `.tar.gz`, a PDF, a
PNG picture or a pack of Git, and stored by what it unpacks to
(`refold/deflate_find.h`).
An ISO
9660 image, as data discs have it, is stored as its files (`refold/iso_plan.h`),
each in the best form for what it is, so a large file that several discs have is
stored once. A disc, a photo, a WAVE file, a video or an archive inside an
archive is stored as it is outside of one, and a damaged archive as far as it
can be unpacked. The volumes of a rar inside an archive are stored together if
none between them is missing. The files themselves stay where they are.

`refold/record.h` reads a tree of files, with all that the file system says of
each, and `refold/ingest.h` has the store take its contents and its manifest. The
tree stays as it is. What cannot be read whole, or changes meanwhile, is an error
that names the file.

With `--archives`, a file that a 7z, a zip or a rar archive has is made from that archive
and not stored itself. The archive stays where it is, so it has to be kept: the
store has its path, its size, its time and its hash (`refold/core/place.h`), and
`explain` shows the path. After it was moved, `locate` tells the store where it is
now, and `put` copies it into the store. An archive that the tree has too is copied
at once, so that nothing is lost with the tree. What the store already makes
without such a file is not made to need one. The command names each file that has
to stay. `refold/archive_index.h`
unpacks all archives, and those in them, and finds files by their hashes, whatever
they are called. The volumes of a rar archive are known by their names and are
each listed. The command lists each archive with what in it cannot be read, and
each file that no archive has.

A read of a file in a solid block of a 7z or rar archive, or of a long
member of one or of a zip, unpacks from the last checkpoint before it
(`refold/checkpoints.h`), which `ingest` stores: `--checkpoint_seconds` and
`--checkpoint_spacing` say how much a read may have to unpack, about 4 seconds
of a processor core or 128 MiB by default, and `checkpoint_size` in the last
line how many bytes the checkpoints take. What is unpacked goes into a file
without a name in the store's directory: that file system has to have
`O_TMPFILE`, and room for the block. What RAR 7 packed is not unpacked, nor what
RAR 5 did with a dictionary of more than 1 GiB that the files fill.

`refold/materialize.h` makes a recorded tree again in an empty directory, reads
all of it back, and says every difference from what was recorded
(`refold/compare_trees.h`), such as an owner that only root may give.

`refold/measure_packing_main.cc` compares ways to pack the files of GameCube discs
(`refold/packing_ways.h`), for each kind of file by itself. It only reads the discs, and
its output names neither them nor their files, and has rounded sizes. For a disc, 64 MiB of each kind are
packed in each way, which takes a few minutes for each kind:

```bash
bazel run -c opt //refold:measure_packing -- --jobs=4 ISO_OR_GCZ...
```

`refold/refold_main.cc` is the `refold` command, which so far puts files, trees and
discs into a store, gives files and trees back, and explains, verifies and restores objects.
A disc is named by its `.cue`, `.gdi` or `.ccd` file, and any other file that
`recompress` gets has to be a zip archive, a rar archive, a raw CD image, an ISO
9660 image, a GameCube disc, a raw photo, a file with JPEG pictures, a
transport or program stream with video, another video with H.264 or
H.265, a file with sound packed as on a PlayStation or as CRI ADX, or one
with data that Deflate packed, such as a `.gz`.
For a rar in volumes
name one of them: the others have to be beside it, and all are stored. If one
of them is
damaged so that its headers cannot be read, all are stored as they are. With `--dry_run` it stores nothing: it
makes what it would store in files without a name in DIR, compares what comes out
of that with the original byte for byte, and says how many bytes it would take.
If a file would not come back from what it was packed to, which is a fault in
refold, the file is stored as it is, and the command says so and fails.
With `--mode=deep` too it says that for the deep archive, whose forms take the least room
and are very slow to make and to read: some 10 kB a second. So far that is only for a
dry run. Videos and sound have such a form, and all else that is packed is packed by
`refold/general_pack.h` too, if that is smaller. A file of any other kind is then packed
as a whole, and named `other`.
Of those, `shared_size` counts what the archives and GameCube discs named before it
on the same command line are made from too. `packed_size` is how many bytes had to be
packed, which takes most of the time: what the store has packed already is taken from
it, and in a dry run what the file just before was packed to. What the deep archive packs in
two ways counts twice. So name the forms of one
disc one after the other. A GameCube disc that no plan can be made
for, such as a GCZ that is cut short, counts in `unplanned_discs` and is stored as it
is.
DIR has to be a store, and needs room for about three times what the file unpacks
to, and in a dry run for the same of the file before it:

```bash
bazel run //refold -- --store=DIR put FILE...
bazel run //refold -- --store=DIR locate FILE...
bazel run //refold -- --store=DIR [--archives=DIR,...] ingest TREE...
bazel run //refold -- --store=DIR materialize MANIFEST DIRECTORY
bazel run //refold -- --store=DIR recompress SHEET|FILE...
bazel run //refold -- --store=DIR upgrade [--dry_run|--apply] [--mode=normal|deep] [OBJECT...]
bazel run //refold -- --store=DIR roots
bazel run //refold -- --store=DIR [--open=TIME] [--play=TIME] [--cores=N] limits
```

`limits` shows how long a read at a new place may take in what is packed from
now on, and changes it: `--open=10s` for any file, `--play=5s` for sound and
films, and with `--cores` how many processor cores one read may use. A file that
takes longer in its smallest form is stored in a faster one. The times are
calculated for the machine of [docs/performance.md](docs/performance.md). For
another, run this once on the machine that is to read the store, while it has
little else to do. It takes a quarter of an hour, and notes in the store how
fast each format is there. If that machine has fewer than four cores, set
`--cores` too:

```bash
bazel run //refold:benchmark -- DIR
```

With `--mode=deep`, `put`, `locate` and `ingest` mark what they store for the deep
archive, where only the size counts and reading may take any time. `roots` lists what was
asked for, with its mode, and `upgrade --apply --mode=deep OBJECT...` changes the mode of
what is there: a file that the store has as normal already stays so if it is put again. So far nothing gets smaller by it: `upgrade` has no form of the deep
archive yet.

A program over the library may use no codec or format library itself:
`thin_test` (`refold/thin.bzl`) fails if one does.

Each loop in them is made of small steps, which crux-llvm proves for objects of
any size in `refold/core/proof`, as tests of the ordinary build. That a loop
around its step does what the proof takes for granted is an argument in the
proof's comment, and is tested. Each proof has planted bugs that the tool has to
find. The first run of all of them takes a few minutes; after that they come
from the cache.

## BuildBuddy

Builds and tests run on [BuildBuddy](https://app.buildbuddy.io), so that they
cost the machine little. The key is not in the repository. A machine that builds
has these lines in the `~/.bazelrc` of its user, with the key from BuildBuddy's
settings, and the file is readable by nobody else (`chmod 600 ~/.bazelrc`):

```text
common:remote --remote_header=x-buildbuddy-api-key=KEY
common:remote --bes_header=x-buildbuddy-api-key=KEY
common --config=remote
```

The last line makes it the default for every project on the machine. Without it,
give `--config=remote` to each command. `--config=local` builds on the machine
and sends nothing out.

A remote build sends out sources, command lines, outputs and logs. So never give
Bazel private data: not as a source, not as a test's input, and not as an
argument of `bazel run`. Run `bazel-bin/refold/measure_7z` itself, as above.

## What the build takes from the machine

No build step or test may use a program of the machine it runs on: no shell, no
coreutils, no python, no compiler, and no shared library
([the rule](/AGENTS.md#what-protects-the-product)). `bazel test //...` fails for a
target that names one, or that depends on a target of another module that does
([the shared checks](#the-checks-of-the-shared-rules)). In place of a `genrule`, run a pinned program with
`run_in_directory` (`tools/run_in_directory.bzl`). A script that bedrock packs for a
guest is allowed: the guest's shell runs it.

This is what is still taken, and why:

- Bazel, and the bash script in which it starts each test. That script needs
  bash and coreutils, and Bazel gives no way to replace it.
- The kernel.
- git, which reads the repository's commits: for the Weakens check, in the first
  steps of `//:presubmit` and `//:sanitize`, and in `tools/workspace_status.sh`.
  Bazel runs that
  script outside the build, so it can't be a program that the build makes.
- Java's version: when Bazel fetches its rules for Java, they run the machine's
  `java`, if it has one, to ask for it. Nothing here is written in Java.
- The machine's filesystem: a step may still read a file that it does not
  declare. This build hides the machine's programs and libraries, so a step
  that uses one of those fails. It does not hide other files, such as those in
  `/etc` and `/usr/share`:

  ```bash
  bazel build //... --config=local --sandbox_block_path=/usr/bin \
    --sandbox_block_path=/usr/lib/x86_64-linux-gnu --sandbox_block_path=/usr/lib64
  ```

  It shows only the steps that are not in the cache. No test can run so, as
  Bazel's script needs bash.

The check does not see everything: not a target tagged `manual`, even if
another needs it; not a toolchain, nor a step that another rule's aspect adds; not a
script whose name does not end like one, nor any script of another module; and not
what a program runs once it is started. A reviewer looks for those.

Everything that the build and the tests run is linked statically, so it needs no C
library of the machine. The `refold` that people run is not: to find the name of a
file's owner, glibc loads the libraries that the machine's `/etc/nsswitch.conf`
names, and those crash a program that is linked statically with another glibc.
Another program that is given to others needs `features = ["-fully_static_link"]`
too: glibc's license, the LGPL, lets whoever gets it replace the library.

## Submitting a change

[Mergify](https://docs.mergify.com/merge-queue/)'s merge queue (`.mergify.yml`)
submits pull requests to `master`. When one is reviewed and its checks
`//:presubmit` and `//:sanitize` pass, ask Mergify's API to queue it (below).
The queue tests it on top of `master` and of the pull requests ahead of it, and
submits its commits by a rebase: each keeps its message, but its id changes. So
each has to be fit for `master`, and none may be another pull request's.

One step measures with `bazel coverage //refold/...` how many of the lines and
branches of `refold/` the tests run. It fails below `refold/coverage_floor.txt`,
and for a change that lowers that floor. When the tests run more, raise it.

CI also fails for each line or branch of `refold/` that a commit adds or
changes and no test runs ([the rule](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/never-lower-coverage.md)).
It passes over the files that the floor names as unmeasured. For a line that no
test can run, add a row to `refold/coverage_exempt_lines.md`.

```bash
curl -sS -w '%{http_code}\n' -X POST \
    https://api.mergify.com/v1/repos/eatnumber1/refold/merge-queue/pull/NUMBER/queue
```

202 says that the request is recorded. A pull request that is reviewed before
its checks have passed waits for that. In a cloud thread the environment adds
the key, and no thread sees it; russ's machine has none yet, and russ can
comment `@mergifyio queue` instead. The same call brings a pull request back
that left the queue for a failure that is not its own.

- A push [cancels the request, or takes the pull request out of the
  queue](https://docs.mergify.com/commands/queue/). Ask again once the new
  commits are reviewed. Dequeue a pull request before you close it (`POST` to
  `.../pull/NUMBER/dequeue`): GitHub reports no push to it while it is closed.
- The check fails if that rebase would give other files than the branch has, as
  when a merge commit resolved a conflict. Rebase the branch on `master` then.
- The queue takes no pull request from a fork, whose code could then read the key
  for BuildBuddy. Read it, and push its commits to a branch of this repository.

`//:presubmit` (`buildbuddy.yaml`) builds everything, runs every test, checks
coverage and makes the Weakens check below; `//:sanitize` runs every compatible
test in parallel under `--config=sanitize` (ASan and UBSan).
[BuildBuddy](https://www.buildbuddy.io/docs/workflows-config) runs it on a saved
machine, whose Bazel has read the tree already; `master`'s run once a day
keeps the machine fresh. A step that fails lets the next ones run, and the last
step lists those that failed. A pull request from a fork gets no key and fails
at once. Any other runs its own version of the check, so whoever reviews one
reads what it changes in `buildbuddy.yaml` and under `.github`.

### The checks of the shared rules

[Programs](https://github.com/eatnumber1/bedrock/blob/main/groundrules/README.md#the-checks-of-the-files)
check some of the rules in `AGENTS.md`. Each build runs them on its C and C++,
and the presubmit runs them on every file. To do that here:

```bash
bazel run @bedrock//checks:tree_checks
```

`source_checks.txt` lists what was there before a check came. It only shrinks:
who mends such a place lowers the count of its row, or deletes the row. A new
check arrives with bedrock's pin.

The presubmit also reads the commits of a pull request. It refuses a message
that breaks [the rules for one](https://github.com/eatnumber1/bedrock/blob/main/groundrules/README.md#the-other-checks-of-a-range),
and one that adds to a list that only shrinks without a line `Grows: PATH REASON`.

The shared C++ lint reads each C++ target, as
[dircachefs](https://github.com/eatnumber1/dircachefs) does. The test
`//:style_checks_test` is its verdict. `lint/style_checks_allow.txt` lists what
was there before the lint came, by file, function and check. It only shrinks:
who mends such a place lowers the count or deletes the line, as the test says,
and new code is mended or carries a `NOLINT` with its reason. A new package with
C++ ends with `style_findings_here()` and is named in `BUILD.bazel`.

### The Weakens check

A commit that takes something from a test needs a line `Weakens: REASON` among the
last lines of its message, beside `Co-Authored-By`
([the rule](/AGENTS.md#what-protects-the-product)). The check finds the deleted
cases, the lost assertions and the looser values of each commit, and fails if
nothing answers for one. A line in another commit of the pull request answers too
if it names the file or the test. Make the check before you push:

```bash
bazel run @bedrock//weakens:weakens_tool -- \
  --base=origin/master --last=HEAD --config=weakens.conf
```

It only sees that there is a reason: the reviewer judges it. `weakens.conf` says
which files of refold are tests. It is read where the branch left `master`, so a
branch that is older than the file fails with `NOT_FOUND`: rebase it.

Of a proof (`refold/core/proof/`) it sees that a whole target, a `Check` of a
harness for crux-llvm or a planted bug is gone. It also sees that a `Check`
changed, or a text in quotes that has a line to itself, such as a planted bug's:
that needs a `Weakens` line too, also when nothing is weaker. A reviewer looks for
what it does not see:

- a theorem in Lean that says less;
- an `Assume` of a harness that says more, or an input or a stand-in that is no
  longer any value;
- a function that `read_cost_test` now lets grow (`Known`), that
  `read_work_test` now lets take more, or whose objects are smaller;
- a function that says less: `Check` itself, or one that a `Check` calls;
- a test that the macros in `proofs.bzl` and `lean.bzl` no longer make, or
  that expects less;
- a line of `refold/frozen_sources.txt` that is gone or has another hash, a name
  that is gone from `_FROZEN_FUNCTIONS` in `refold/BUILD.bazel`, a library that is
  gone from `_FUNCTION_LIBRARIES` there, another `before` of `function_code`, a
  change of `frozen_refold` in `MODULE.bazel` or of one of its patches, or a change
  of `_OUTSIDE` or `_FLAGS` in `tools/changed_code.bzl` or
  `tools/source_hashes.bzl` ([Freezing](#freezing)).

## Freezing

What rebuilds a file whose original is gone may never change
([the design](/DESIGN.md), section 6.8). Nothing is frozen yet, so no original
may be deleted yet. To freeze all functions and the form of the store as they
are, just before the first such file is stored:

1. Freeze the borrowed libraries:

   ```bash
   bazel build //refold:function_sources --remote_download_outputs=toplevel
   cp bazel-bin/refold/function_sources.txt refold/frozen_sources.txt
   ```

2. Freeze the form of the store, with a small store of made-up data that later
   refolds have to read. The next form is `2.txt`:

   ```bash
   mkdir -p refold/testonly/stores
   bazel run //refold:make_store_sample > refold/testonly/stores/1.txt
   ```

   Add its name to `kSamples` in `refold/store_sample_test.cc`. Its bytes are in
   hexadecimal, which counts as a binary file, so the commit needs the approval
   of russ.
3. Once both are on `master`, freeze refold's own code as that COMMIT has it. In
   `MODULE.bazel`, with the `sha256` of that file:

   ```starlark
   # What is frozen (README.md, "Freezing").
   http_archive(
       name = "frozen_refold",
       sha256 = "SHA256",
       strip_prefix = "refold-COMMIT",
       urls = ["https://github.com/eatnumber1/refold/archive/COMMIT.tar.gz"],
   )
   ```

   In `refold/BUILD.bazel`, name in `_FROZEN_FUNCTIONS` what `functions.cc` calls
   each function, such as `"GczFunction"`, and give `function_code` what follows.
   The test fails for a function that is neither there nor in
   `_NOT_FROZEN_FUNCTIONS`.

   ```starlark
       before = "@frozen_refold//refold:functions",
   ```

4. Once that is on `master`, make a [release](#releases) of it.

From then on `//refold:frozen_sources_test` fails in two cases.

**The code of a frozen function changed.** The test compiles the frozen commit and
today's with the same compiler and options, and compares all that each function
reaches, before any optimization (`tools/changed_code.bzl`). A comment, another
name, a moved line or a change of what only writes is no difference. A type that
gets a member is one, and so is code that does the same in another way. The test
says which parts changed and which functions reach them. Then undo the change, or

- for another output, add a function, or a version of one, that has code of its
  own;
- for other code with the same output, keep the old code in the repository, prove
  that both give the same bytes and refuse the same input, for every input, and
  only then make the same change in the frozen copy, with a file in the `patches`
  of `frozen_refold`. The commit names the proof, and the reviewer looks for it.

To freeze a new function, take for `frozen_refold` a later commit of `master` that
has it, without the patches, and add its name. That commit passed the test, so all
that was frozen is the same in it. The line of each library that it borrows has to be
in `refold/frozen_sources.txt`: once one library is frozen, the test prints those
that are missing, also of a function that is not frozen yet.

**A borrowed library changed**: its files, even in a comment, its patches, the
commands that compile it or what it depends on. Both sides of the comparison above
are made with today's, so these are compared by their sources. The test prints the
new line of each. Then undo the change, give what wants the newer one a copy of its
own, or prove it as above (`third_party/zlib` has such a proof, of a real update
of zlib) and put the printed lines, and no others, in
`refold/frozen_sources.txt`, without the lines of libraries that are gone.

The test does not see the compiler, its options, its C++ library, Abseil and
bedrock, nor `isolated` and `store`, which run the functions and check what they
give. `function_outputs_test` fails if two functions have one name and version.
How `AllFunctions` calls a frozen function, or wraps it, a reviewer has to see.
Before one of those that build moves, `refold verify` reads the stores with
the new program. An option for all code changes the lines of all borrowed libraries:
that check then stands in place of the proof.

On 2026-12-28 the test was tried on 81 commits of refold, as if each had been frozen
when the next was made. It failed for 17, and one that compares the sources of all
libraries for 22. The other 5 changed only what writes, or what no function used.

## Releases

What builds a refold may stop being downloadable, and a frozen function has to
be built for as long as its data is there. So each release has an archive of
refold's history, Bazel, the compiler and every other download that building
`refold` takes. It has none that only tests use. Keep a copy next to each store:
download all files of the release into one directory of the disk that has the
store. To build refold from them, without a network:

```bash
sha256sum --check SHA256SUMS
cat refold-archive.tar.part-* | tar --extract
cd refold-archive
git clone refold.bundle refold
cd refold
../bazel build --config=local --repository_cache="$PWD/../cache" \
  --repo_contents_cache= //refold
```

It needs Linux on x86-64, git and Java 21 or later (`JAVA_HOME`).

To make a release of `master`, run the
[Release workflow](https://github.com/eatnumber1/refold/actions/workflows/release.yml)
on GitHub with the name of the new tag. It makes the archive
(`tools/make_archive.sh`), builds refold from it on a machine without a network,
compares the program with the usual one, and leaves a draft of the release. A pull
request that changes the workflow or the script does the same, without the draft.

Before you publish the draft, compare its `CONTENTS.txt`, which lists the files of
the archive, with that of the last release. Read the license of each download that
is new: everything in the archive is published again. Its text has to go along if
the license asks for that, and the source if it is the GPL or the LGPL. The script
adds the sources of Debian's packages by itself. If a download lacks the text of its
license, add it to this repository, as `third_party/rules_kotlin/LICENSE`.

## The bedrock pin

[bedrock](https://github.com/eatnumber1/bedrock) is in no registry, so
`MODULE.bazel` pins a commit of it. The compiler comes from the same pin, and so
do the shared rules in `AGENTS.md` and their checks. To move it, change the commit in the `archive_override` (its `urls` and
`strip_prefix`) and the `sha256`, then run
`bazel mod deps --lockfile_mode=update`.
[ringwork](https://github.com/eatnumber1/ringwork) is pinned below it, and moves
the same way.

## Tests

```bash
bazel test //...
```

Most tests run on the host, without root. Those of `guest_test`
(`refold/testonly/guest.bzl`) run as root in QEMU guests, on disks of btrfs, ext4 and
XFS: all of `materialize_test`, and what takes root to make, such as devices, files of
other owners, locked files, project ids and fs-verity. The guests are bedrock's
(`test/qemu` there). They need no KVM, and
BuildBuddy has none: a guest then takes some seconds longer.

The archives that they read are made
during the build by [7-Zip's own program](third_party/7zip/README.md) and
[RARLAB's](third_party/rar/README.md), the video by
[x264](third_party/x264/README.md), and the DNG files by
[Adobe's own code](third_party/dng_sdk/README.md). The ARW files are made up: only a
camera writes real ones. [FFmpeg](third_party/ffmpeg/README.md) makes the
pictures of streams that no encoder writes, which refold's are compared with.

`//refold:read_cost_test` compares the work of a read, which it counts instead of
timing it (`tools/counted.bzl`), of a small object and of a large one. A new
function of normal mode ([constant cost](DESIGN.md#60-constant-cost)) needs a
line in the table `kForms` (`refold/testonly/cost_forms.cc`), and code that makes
such objects.
`//refold:read_work_test` holds a read of each to the limit in that table.

`//refold:instruction_counts_test` holds how many instructions some work takes
to [numbers in a file](refold/instruction_counts.txt): a read of a byte of a
small object of each function, and packing small videos and pictures. It also
holds just which system calls they make, and how often they get memory from the
heap. When instructions change by more than 1%, or one of the other numbers
changes at all, its failure has the command that corrects the file. For a number
that rises, the commit needs a line
`Grows: refold/instruction_counts.txt REASON`.

`//refold:shared_names_test` (`@bedrock//tools/type_names`) fails if two C++ types of
what is linked together have one name. The linker takes the code of one for the
other and says nothing, and the program corrupts its memory. The test compiles
everything once more with debug information, borrowed libraries too, and compares the
file, line and size of each type. It does not see functions, nor types in a target
that is defined in another package and that nothing in `refold/BUILD.bazel` links.

# refold

refold stores data in one encoding and presents it, byte for byte, in any other
that it can derive. [DESIGN.md](DESIGN.md) says what it is to be. What exists so
far is `measure_7z`, the tool of its first milestone.

## Measuring 7z archives

`measure_7z` answers whether an index into a long 7z block is small enough to
be worth keeping ([the design](DESIGN.md), "Sparse checkpoints for long
streams"). For each block of each archive it

- decodes the whole block, checks it against the CRC-32s in the archive, and
  takes the processor time and the decoder's memory;
- decodes its LZMA and LZMA2 streams again, and counts what checkpoints at each
  spacing would store.

It opens archives read-only and writes nothing but its results. It needs no
root, and an x86-64 Linux machine with
[Bazel](https://github.com/bazelbuild/bazel/releases) 9.2.0 or
[bazelisk](https://github.com/bazelbuild/bazelisk):

```bash
bazel build //refold:measure_7z
nice ionice -c3 bazel-bin/refold/measure_7z \
    --json="$HOME/7z-blocks.json" /path/to/archives > 7z-summary.md
```

Arguments are archives or directories, which are searched for names that end in
`.7z`. The program names each archive on standard error as it starts it. Ctrl-C
ends the run and still prints the summary of the blocks that were finished.

The summary, on standard output, has the tables of the milestone by compression
method and **names no file**, so it can be shared. The file that `--json`
names gets a line for each block, with the archive's path. `--spacing` chooses
the distances between checkpoints, `4MiB,16MiB,64MiB,256MiB` by default.

The exit status is 0 if everything was measured, 1 if something was not (the
summary counts it, and the JSON says why) or a result could not be written, and
2 for a wrong command line. A run whose JSON can no longer be written stops and
prints its summary.

### Cost of a run

On 2026-12-27, on a 4-processor cloud machine, one solid LZMA2 archive of 700
MiB unpacked and a dictionary of 64 MiB took 40 s with the default spacings,
12 s of it for the plain decode. Memory is the archive's dictionary, an eighth
of it more for each spacing, and the list of files in the archive's header.

### What the numbers leave out

- The index is counted before any compression.
- Checkpoints stand at exact multiples of the spacing. LZMA2 streams often
  begin a new dictionary (7-Zip does it by default at every fourth dictionary
  size), and a checkpoint moved to such a place would store nothing. The
  summary counts those places.
- For BCJ2, the spacing is measured in each of its LZMA streams' own output,
  not in the block's.
- Methods other than Copy, LZMA, LZMA2, PPMd, Delta, BCJ2 and the branch
  filters are counted as not measured, and so are encrypted archives,
  multi-volume archives and blocks of more than four coders.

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
  with MAME's own tool, chdman. It is how refold stores discs, for now.

## BuildBuddy

Builds and tests run on [BuildBuddy](https://app.buildbuddy.io), so that they
cost the machine little. The key is not in the repository. A machine that builds
has these lines in the `~/.bazelrc` of its user, with the key from BuildBuddy's
settings, and the file is readable by nobody else (`chmod 600 ~/.bazelrc`):

```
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

## The bedrock pin

[bedrock](https://github.com/eatnumber1/bedrock) is in no registry, so
`MODULE.bazel` pins a commit of it. The compiler comes from the same pin. To
move it, change the commit in the `archive_override` (its `urls` and
`strip_prefix`) and the `sha256`, then run
`bazel mod deps --lockfile_mode=update`.

## Tests

```bash
bazel test //...
```

The tests run on the host without root. The archives that they read are made
during the build by [7-Zip's own program](third_party/7zip/README.md).

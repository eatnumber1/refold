# libarchive

refold unpacks RAR 5 and reads tar with
[libarchive](https://www.libarchive.org/), which comes from the Bazel Central
Registry. `MODULE.bazel` applies two patches (BSD licence, as the rest of the
files they change).

`rar5_reader.patch` lets it unpack good archives that RARLAB's program makes
and that 3.8.1 fails on, and gives an error for a damaged one on which 3.8.1
hangs.

It refused a header of which it knows none of the extra records, which is that
of each recovery record. Its main branch has this mended on 2026-12-27.

The others it still had there. RAR 5 packs in blocks, each behind a header of 3
to 5 bytes, and a volume may end anywhere. The faults were:

- It went to the next volume in the middle of a block that began in one volume
  and ended in the next, when the block unpacks to more than half of the
  dictionary.
- It took the header of a block to be in one volume.
- It took some of a block to be in the volume of its header.
- It forgot how much of a file it had unpacked when a volume ended with a
  block.
- It did not find a last volume of less than 512 bytes.
- It read on behind the last block of a file, in archives of one file too, when
  the block had nothing left after a pause. It pauses when a block has given
  half a dictionary.
- It never came to an end when a damaged filter needs more data than it holds,
  which is half of the dictionary and a little more.
- It refused a filter for less than 4 bytes. rar makes one for the last bytes of
  a file, at least when `-mc8D+` has it filter all of it.
- In a solid archive it counted what rar adds at the end of a volume as part of
  a stored file.

The tests of rar in `//refold:survey_stream_test` fail without each
part of it.

`tar_limits.patch` limits what a small compressed tar can take, as libarchive
ends the program when it has no memory left:

- It refuses a sparse file whose map has more than 4,000,000 entries.
- It refuses pax headers of more than 64 MiB for one file, which hold extended
  attributes.
- It passes over the access control lists of a file from where they have more
  than 128 KiB together, not only one of so many bytes. The time for them grows
  with the square of their entries.

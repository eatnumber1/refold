# preflate

Splits a Deflate stream into what it unpacks to and a small record of the
choices that its packer made, and makes the same stream again from the two.
`//refold:deflate_run` uses it one part of a stream at a time. It is unmodified
but for `count_searches.patch`, which counts how much a stream needs searched for
matches, and changes nothing that it makes. The threads that it can start are never started: `deflate_run` does not call the
functions that do.

## Pin

- Version: 0.3.5.
- URL:
  <https://github.com/deus-libri/preflate/archive/609eefaa96ac6c51d7b1a3fb29e0ed94d0f3623e.tar.gz>,
  the last commit of `master`.
- sha256: `f8a34e569e764f90cbf6999e756b32fbb2f9a7ad732380e775a438b432e0ce5f`,
  measured on the download on 2026-12-27.
- Licence: Apache 2.0 (`LICENSE`).

## Why this one

[preflate-rs](https://github.com/microsoft/preflate-rs) 0.7.6 (Apache 2.0) is
the maintained one, and twice as fast. But it refuses the streams of 7-Zip and
those of libdeflate's level 12, and what it makes from the middle of a stream
depends on all that came before. preflate took every stream that was tried, and
can begin anywhere from the 32 KiB before. Measured on 2026-12-27 on 9 MB of
text and programs, in parts of 1 MB, the record is this much of the stream:

| Packer | Record |
|---|---:|
| zlib, levels 4, 6 and 9 | 0.02% |
| zlib, level 1 | 0.14% |
| zlib, level 3 | 1.7% |
| Info-ZIP, level 9 | 0.08% |
| libdeflate, level 6 | 3.0% |
| libdeflate, level 12 | 6.7% |
| 7-Zip, levels 5 and 9 | 6.6% and 7.0% |
| zopfli (on 0.4 MB) | 5.5% |

## Updating the pin

A record that is in a store has to give the same stream for good. So another
version of preflate that reads records differently is another function, and this
one stays (`DESIGN.md`, "Recompression").

# zpaq

The library of [zpaq](https://github.com/zpaq/zpaq) by Matt Mahoney. It packs by mixing several models of what the next bit
is, so it makes most things smaller than LZMA does, and takes as long to unpack
as to pack.

Only `measure_packing` uses it, to see how much smaller that would make things.
Nothing that refold stores is packed by it.

## Pin

- Version: 7.15.
- URL: <https://github.com/zpaq/zpaq/archive/refs/tags/7.15.tar.gz>.
- sha256: `64280d86cd38ad5ebc1c6415b17eb09ee292078d772176b90e16287687191efe`,
  measured on the download on 2026-12-27.
- Licence: public domain, but for `divsufsort`, which is MIT (`COPYING`).

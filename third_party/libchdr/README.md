# libchdr

Reads CHD, MAME's compressed disc images. `//refold:chd_reader` uses it.
`bitstream_shift.patch` casts the byte to `uint32_t` before shifting left by 24
in `bitstream_peek`, avoiding signed `int` overflow. It cannot write them.

## Pin

- Version: 0.3.0.
- URL:
  <https://github.com/rtissera/libchdr/archive/93d8c239ff0d4e8d7722985992649fce12d2463b.tar.gz>,
  the commit of the tag.
- sha256: `f38fb1b3e907c8927271a57ad6e3c02347eaa2d5803f910880b4b3c3021b3657`,
  measured on the download on 2026-12-27.
- Licence: BSD 3-clause (`LICENSE.txt`). Its copies of other projects: miniz
  (MIT), the LZMA SDK's decoder and dr_flac (public domain). zstd comes from the
  Bazel registry instead.

## Updating the pin

Once it is frozen, it stays ([Freezing](/README.md#freezing)). Until then,
change the URL and the sha256 in `MODULE.bazel` and above, and the versions in
the paths of `BUILD.libchdr`, then run `bazel test //...`.

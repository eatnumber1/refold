# MAME's chdman

The tool that CHD files come from. Only `//refold:chdman_test` uses it, to
compare refold's files with it. No program of refold links it.

russ, 2026-12-27, on the card "Let me run chdman, MAME's CHD tool, on fake
images in Refold's tests?": chose "Build chdman from MAME's source".

## Pin

- Version: 0.283.
- URL: <https://github.com/mamedev/mame/archive/refs/tags/mame0283.tar.gz>
  (211 MB, which Bazel downloads once for each checkout).
- sha256: `cffd615ec2e7a1c708a75ef52593f84b501ff792ebfa553bde0e20ccd5f30d07`,
  measured on the download on 2026-12-27.
- Licence: MAME as a whole is under the GNU GPL 2 or later, and most of its
  files, chdman's too, under BSD 3-clause. It is not distributed with refold.

`BUILD.mame` compiles chdman's own files with MAME's copies of the LZMA SDK and
utf8proc. FLAC, zlib and zstd come from the Bazel registry.
`chd_lzma_align.patch` aligns allocations returned by `chd_zlib_allocator` and
`chd_lzma_allocator`, selects bytewise unaligned loads in MAME's copy of the
LZMA SDK, and wraps `MatchFinder_CreateVTable` callbacks to match
`IMatchFinder2`'s `void *` function pointer types.

## Updating the pin

Change the URL, the prefix and the sha256 in `MODULE.bazel` and above, and the
version in `BUILD.mame`, then run `bazel test //refold:chdman_test`.

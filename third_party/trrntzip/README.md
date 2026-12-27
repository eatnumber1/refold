# TorrentZip

TorrentZip's own program, `trrntzip`, in the version that is still maintained.
It rewrites a zip so that everybody's zip of the same files is the same. It
makes zips for the tests (`refold/testonly/zips.bzl`). It runs during the build
of the tests. Nothing links it, and nothing of it is in what refold builds.

## Pin

- Version: 1.3.
- URL:
  <https://github.com/0-wiz-0/trrntzip/archive/refs/tags/v1.3.tar.gz>
- sha256: `bd387f2766cef535b8e0992504c0a99dd663fdcd35d447ff8cbc14a6de70aa79`,
  measured on the download on 2026-12-27.
- Licence: GNU GPL, version 2 or later, and zlib's for its minizip (`COPYING`
  in the archive). refold runs it and has none of its code, so the licence does
  not reach refold.
- It compresses with the zlib of `MODULE.bazel`. TorrentZip counts on every zlib
  compressing alike.

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //...`.

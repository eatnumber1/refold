# x264

The encoder that most H.264 video is made with. Its program makes the video that
the tests read (`refold/testonly/video.bzl`). It runs during the build of the
tests. Nothing links it, and nothing of it is in what refold builds: its licence,
the GPL, would not allow that.

It is built without its assembly and without threads, so that it writes the same
bytes on every machine.

## Pin

- Version: 0.164.3108, commit `31e19f9`, as Debian has it, without Debian's
  patches.
- URL:
  <https://snapshot.debian.org/archive/debian/20240129T091021Z/pool/main/x/x264/x264_0.164.3108%2Bgit31e19f9.orig.tar.gz>
- sha256: `41606cb8e788a7f8c4514290646d4ba5c7bc68d9e1ccd1a73f446a90546913eb`,
  measured on the download on 2026-12-27.
- Licence: GNU GPL 2 or later (`COPYING` in the archive).

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //...`.

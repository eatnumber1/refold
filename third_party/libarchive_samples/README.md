# libarchive's rar samples

Rar archives from libarchive's own tests, uuencoded there as text. Only WinRAR
can make a compressed rar archive, and it is not free, so the tests read these
for what `//refold/testonly:fake_rar`, which only stores, cannot make. They are
decoded during the build of the tests. The decoder itself comes from the module
`libarchive` of the Bazel registry.

## Pin

- Version: 3.8.1.
- URL:
  <https://github.com/libarchive/libarchive/releases/download/v3.8.1/libarchive-3.8.1.tar.xz>,
  the source that the module is made of.
- sha256: `19f917d42d530f98815ac824d90c7eaf648e9d9a50e4f309c812457ffa5496b5`,
  the same as the module's.
- Licence: BSD 2-clause (`COPYING` in the archive).

## Updating the pin

Change the URL, the prefix and the sha256 in `MODULE.bazel` and above, with the
module's version, then run `bazel test //refold:survey_stream_test`.

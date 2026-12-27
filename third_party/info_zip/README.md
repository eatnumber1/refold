# Info-ZIP

Info-ZIP's `zip`, the program that Linux and macOS have under that name. It
makes zips for the tests (`refold/testonly/zips.bzl`), with a Deflate of its own
that is older than zlib. It runs during the build of the tests. Nothing links
it, and nothing of it is in what refold builds.

## Pin

- Version: 3.0, as it was released, without Debian's patches.
- URL:
  <https://snapshot.debian.org/archive/debian/20090411T215209Z/pool/main/z/zip/zip_3.0.orig.tar.gz>
- sha256: `f0e8bb1f9b7eb0b01285495a2699df3a4b766784c1765a8f1aeedf63c0806369`,
  measured on the download on 2026-12-27. The Bazel Central Registry has the
  same for its module `zip`, whose URL is on a host that not every machine of
  ours reaches.
- Licence: Info-ZIP's own, which is like BSD's (`LICENSE` in the archive).

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //...`.

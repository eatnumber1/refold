# RAR 6

RARLAB's own `rar`, in a version that writes both formats, RAR 4 and RAR 5. It
runs in the tests that read such archives (`//refold/testonly:real_rar`), with
the pinned loader and libraries of `third_party/debian`. Nothing links it,
nothing of it is in what refold builds, and none of it is checked in: each
machine fetches it.

russ allowed its use (2026-12-27: "For RARLAB, I reviewed the license and it's
fine. You can use it.").

## Pin

- Version: 6.20, x86-64, which Debian's package `rar` 2:6.20-0.1 has unchanged.
  Version 7 no longer writes RAR 4.
- URL: `pool/non-free/r/rar/rar_6.20-0.1_amd64.deb` of
  <https://snapshot.debian.org/archive/debian/20230615T025342Z/>.
- sha256: `3ab32397df6b6bc1f7ca79581fb42a16370c94fe9aa473b616b763334e4e1747`,
  which the snapshot's `Packages.xz` gives, and measured on the download on
  2026-12-27.
- Licence: RARLAB's, a trial version (`usr/share/doc/rar/copyright` in the
  package).

## Updating the pin

Change the snapshot, the path and the sha256 in `MODULE.bazel` and above, then
run `bazel test //...`.

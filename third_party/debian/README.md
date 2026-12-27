# Debian's GNU tar and gzip

The programs with which people make most tar archives. They run in the tests
that read such archives (`//refold/testonly:tar_programs`), with the loader and the
libraries of the same snapshot, so they need nothing of the host. So do bzip2,
xz and zstd, which are built from source. Nothing links
them, and nothing of them is in what refold builds.

## Pin

- Version: tar 1.35+dfsg-3.1 and gzip 1.13-1+deb13u1 of Debian 13, for amd64,
  and the libraries they need: libacl1 2.3.2-2+b1, libc6 2.41-12+deb13u4,
  libpcre2-8-0 10.46-1~deb13u2 and libselinux1 3.8.1-1.
  libgcc-s1 and libstdc++6 14.2.0-19 are for RAR (`third_party/rar_6`).
- URL: `pool` of
  <https://snapshot.debian.org/archive/debian/20261006T082722Z/>. The path of
  each package is in `MODULE.bazel`.
- sha256: beside each path in `MODULE.bazel`. They are those that the
  snapshot's `Packages.xz` gives, and those measured on the downloads on
  2026-12-27.
- Licence: tar and gzip are GPL-3.0-or-later. The libraries are LGPL (acl,
  glibc), GPL with the runtime exception (gcc), BSD (pcre2) and in the public domain (libselinux).

## Updating the pin

Take the paths and sums from the `Packages.xz` of a later snapshot
(`dists/trixie/main/binary-amd64`), change `MODULE.bazel` and above, then run
`bazel test //...`.

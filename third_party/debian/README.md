# Debian's GNU tar, gzip and genisoimage

The programs with which people make most tar archives, and one that makes images
of data discs. They run in the tests that read such files
(`//refold/testonly:tar_programs` and `iso_programs`), with the loader and the
libraries of the same snapshot, so they need nothing of the host. So do bzip2,
xz and zstd, which are built from source. Nothing links
them, and nothing of them is in what refold builds.

## Pin

- Version: tar 1.35+dfsg-3.1 and gzip 1.13-1+deb13u1 of Debian 13, for amd64,
  and the libraries they need: libacl1 2.3.2-2+b1, libc6 2.41-12+deb13u4,
  libpcre2-8-0 10.46-1~deb13u2 and libselinux1 3.8.1-1.
  genisoimage 1.1.11-4 needs libbz2-1.0 1.0.8-6, liblzma5 5.8.1-1+deb13u1,
  libmagic1t64 5.46-5 and zlib1g 1.3.1-1+b1.
  libgcc-s1 and libstdc++6 14.2.0-19 are for RAR (`third_party/rar_6`).
- URL: `pool` of
  <https://snapshot.debian.org/archive/debian/20261006T082722Z/>. The path of
  each package is in `MODULE.bazel`.
- sha256: beside each path in `MODULE.bazel`. They are those that the
  snapshot's `Packages.xz` gives, and those measured on the downloads on
  2026-12-27.
- Licence: tar and gzip are GPL-3.0-or-later, genisoimage is GPL-2.0. The libraries are LGPL (acl,
  glibc), BSD (bzip2, libmagic, liblzma's 0BSD), zlib, GPL with the runtime exception (gcc), BSD (pcre2) and in the public domain (libselinux).

## Updating the pin

Take the paths and sums from the `Packages.xz` of a later snapshot
(`dists/trixie/main/binary-amd64`), change `MODULE.bazel` and above, then run
`bazel test //...`.

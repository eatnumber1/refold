# RAR

RARLAB's own `rar`, which makes the rar archives that the tests read
(`//refold/testonly/rar`). It runs during the build of the tests. Nothing links
it, nothing of it is in what refold builds, and none of it is checked in: each
machine fetches it.

russ allowed its use (2026-12-27: "For RARLAB, I reviewed the license and it's
fine. You can use it."). Nobody takes it apart, and refold has none of its code
or of UnRAR's: what refold knows of the packer comes from the archives that it
makes.

RAR 5 and later write the older format only up to version 6, and these are the
versions whose choices differ in it.

## Pins

Debian's packages have RARLAB's programs unchanged. Both are statically linked,
so they need no loader and no library.

| Repository | Version | Package of snapshot.debian.org | sha256 |
| --- | --- | --- | --- |
| `rar_4_20` | 4.20, x86-64 | [`rar_4.2.0-1_amd64.deb`](https://snapshot.debian.org/file/2f85b376b6d147741825b9eba3c68211e355a362) | `7b01317be8cc343dcd576268e21b93e0bd8ee50e09978c134569bca20d3780a9` |
| `rar_3_93` | 3.93, i386 | [`rar_3.9.3-1_amd64.deb`](https://snapshot.debian.org/file/d476397d43fb063dc33f9bb2c59f6ebd30289173) | `afc4fcc2aa8c9074362bd0e780c69cad65193d7c38a788e88241af565ae154b8` |

Both were measured on the downloads on 2026-12-27. rarlab.com does not say a
checksum, and has no address that keeps an old version.

- Licence: RARLAB's, a trial version (`usr/share/doc/rar/copyright` in the
  package).

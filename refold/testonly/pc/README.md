# Zips made by PKZIP and WinZip

PKZIP is a DOS program, so the build runs it in DOSBox, in a Debian guest of
[bedrock](https://github.com/eatnumber1/bedrock)'s (`guest_run`). `dos_run` in
[pc.bzl](pc.bzl) runs any DOS program so. QEMU emulates the guest's processor,
because a build machine may have no KVM. `windows_run` runs Windows programs in
Wine, in the same way. `debian_tar` in
[packages.bzl](packages.bzl) puts the guests' packages together, because the
`:flat` of rules_distroless is made by the host's shell.

## Where PKZIP comes from

It is version 2.04g, of 1993, the shareware release `PKZ204G.EXE`. PKWARE
doesn't offer it any more, so Bazel downloads the copy that
[FreeXP keeps on SourceForge](https://sourceforge.net/projects/freexp/files/tools/Packer/),
and pins its hash. It is PKWARE's own file:

- Its size (202,574 bytes), its MD5 (`1e9f704a516c4d3589985cb6543f7095`) and its
  SHA-1 (`9e7ef3dd61a790c9823e775d299b9ad94e4ec5de`) are those published for
  `PKZ204G.EXE`.
- PKUNZIP says "Authentic files Verified! # PKW655 PKWARE Inc." of what is in
  it.

PKWARE has approved this use of it, publishing it with refold included (russ,
2026-12-27: "They have approved this use" and "Their yes covers publishing it").
Nothing links it, and it runs only in the guest.

## Where WinZip comes from

Bazel downloads WinZip 17.5 and version 6.0 of its Command Line Support Add-On
from WinZip's own site, and pins their hashes. The later
versions that were tried (19, 24 and 29) don't install in Wine: they stop after
checking for things such as .NET. Wine needs its 32-bit half for the installers.

WinZip has approved this use too, and gave no registration (russ, 2026-12-27).
So wzzip says at each run that it is an evaluation version, and waits for a key.
`windows_run` presses one: "Have the build press the key" (russ, 2026-12-27).
Nothing links WinZip, and it runs only in the guest.

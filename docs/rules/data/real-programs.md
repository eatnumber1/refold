---
id: rule-real-programs
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
purpose: A stand-in makes only the archives that its author thought of (russ, 2026-12-27).
who: [everyone]
applies_when: You write a test that needs an archive or a disc image.
section: data
order: 25
layout: block
title: Real programs make the test archives
---

A Bazel target must make each test archive with the real program of the archive
format. The build must pin the real program by hash. When a test uses a
stand-in, the test must state the reason.

<!-- background -->

russ, 2026-12-27: "When you actually build these things, I'd prefer our testdata
not be stand-ins like zlib instead of TorrentZip. For generating testdata, please
use the real zip programms (or rar programs, etc)".

An archive is any file of a format that refold reads or makes again, a disc image
too. The real program is one that people make such files with: TorrentZip for a
zip with its mark, 7-Zip for a 7z. Our own code that writes the format is a
stand-in, also when it calls the library that the program uses: zlib with other
settings than the program's gives other bytes. The [members are
made up](/docs/rules/data/fake-test-data.md) all the same.

A program can be ruled out by its licence, or because it does not run in the
build. Some archives no program at hand writes, such as one with a field that only
an old version set. Then a stand-in is right, and the test says beside it what it
stands in for and why. For a damaged archive, let the real program make a whole one
and damage that.

Rar archives come from RARLAB's own program, the only one that writes them. russ,
2026-12-27: "For RARLAB, I reviewed the license and it's fine. You can use it."
Like every program here it is a pinned Bazel external and is not checked in.

`//refold/testonly` runs the pinned 7-Zip (`third_party/7zip`), and `real_tar`
there GNU tar and its compressors for the members that a test gives. `real_zip`
does the same with Info-ZIP, 7-Zip and TorrentZip.
`third_party/mame` has chdman for CHD.
`real_rar` runs RARLAB's rar 6.20 (`third_party/rar_6`), which writes
both RAR 4 and RAR 5.
`fake_zip` and `fake_rar` are for archives that no program at hand writes.
Whoever changes a test that uses one moves it to the real program, or states the
reason.

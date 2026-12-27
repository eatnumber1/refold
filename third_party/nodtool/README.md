# nodtool

The program of [nod](https://github.com/encounter/nod), a library for GameCube
and Wii discs. It makes the GCZ files that the tests read
(`//refold/testonly:gamecube_discs`). It runs during the build of the tests. Nothing
links it, and nothing of it is in what refold builds. Most real GCZ files were
made by Dolphin, whose own program is not pinned here yet.

## Pin

- Version: 2.0.0-alpha.9, the first that writes GCZ.
- URL:
  <https://github.com/encounter/nod/releases/download/v2.0.0-alpha.9/nodtool-linux-x86_64>,
  a static binary: it needs nothing of the host.
- sha256: `78bbdf9f7d535b1dca584b43c973797855439613c4789dd7752a73f77865ccab`,
  measured on the download on 2026-12-27.
- Licence: MIT or Apache-2.0.

russ allowed it on 2026-12-27.

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //...`.

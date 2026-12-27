# 7-Zip

7-Zip's own program for Linux, which makes the archives that the tests read
(`//refold/testonly:archives`). It runs during the build of the tests. Nothing
links it, and nothing of it is in what refold builds.

## Pin

- Version: 26.03.
- URL:
  <https://github.com/ip7z/7zip/releases/download/26.03/7z2603-linux-x64.tar.xz>
- sha256: `dc99eff5008f1ab79bd7084c68513701547a808a89502bf4133683535ab3c695`,
  measured on the download on 2026-12-27.
- Licence: GNU LGPL, with the unRAR restriction for its rar code (`License.txt`
  in the archive).

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //...`. A new version may compress otherwise, and then the tests
that count checkpoints and resets say so.

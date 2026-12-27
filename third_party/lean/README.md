# Lean

[Lean 4](https://lean-lang.org/), the proof assistant that checks
`//refold/core/proof/lean`. It runs during the build of the tests. Nothing links
it, and nothing of it is in what refold builds.

## Pin

- Version: 4.37.1.
- URL:
  <https://github.com/leanprover/lean4/releases/download/v4.37.1/lean-4.37.1-linux.tar.zst>
- sha256: `dd354d8f12414de3ca9c53290c70c38f4272bd6d6c9b659da24fd3438873bea1`,
  measured on the download on 2026-12-27.
- Licence: Apache 2.0 (`LICENSE` in the archive).

The download has 661 MB, once for each machine that builds the proofs. They take
about 700 MB of its files: `lean`, its shared libraries and the module `Init`.

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //refold/core/proof/lean:all`. A new version may refuse a proof that
the old one took, and then the proof is what has to change.

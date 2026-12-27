# NKit

The program of [NKit](https://github.com/Nanook/NKit), which moves the files of a
GameCube disc together. It makes the `moved` disc that the tests read
(`//refold/testonly:gamecube_discs`). It runs during the build of the tests.
Nothing links it, and nothing of it is in what refold builds.

## Pin

- Version: 3.2.2, the command line program for Linux on x86-64. Its images say
  `NKIT v01`, as those of NKit 1 do; whether each byte is like NKit 1's was not
  looked at.
- URL:
  <https://github.com/Nanook/NKit/releases/download/v3.2.2/NKit_linux-x64_CLI_3.2.2.zip>
- sha256: `5cd8fd02b9086fa25ec7f4ffc04c90afcdee414d29385d324427195f594ba426`,
  measured on the download on 2026-12-27.
- Licence: MIT.

It loads a C library and OpenSSL, and the build gives it the loader and the
libraries of the pinned toolchain, and OpenSSL 3.0.7 as conda-forge built it
(<https://conda.anaconda.org/conda-forge/linux-64/openssl-3.0.7-h166bdaf_0.tar.bz2>,
Apache-2.0, sha256
`67fc8e91186ada002682bdd125e1ceece884ba309c68e9c5c981e8412196d226`). It would load
the machine's ICU too, which `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT` keeps it from.
On 2026-12-27 it made the same image in an empty root directory that had nothing but
these. `--config n` keeps it from reading or writing a configuration.

russ allowed it on 2026-12-27.

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, then run
`bazel test //...`.

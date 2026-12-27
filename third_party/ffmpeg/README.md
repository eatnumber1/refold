# FFmpeg

FFmpeg's own program for Linux, which decodes the H.264 streams that no encoder
makes (`//refold/testonly:make_h264`), so that a test can compare refold's
pictures with it. It runs during the build of the tests. Nothing links it, and
nothing of it is in what refold builds.

OpenH264 (`third_party/openh264`) cannot do this: version 2.6.0 makes wrong
pictures of B slices that x264 does not write, for example where both halves of
a macroblock are predicted from two pictures (`GetInterBPred`).

## Pin

- Version: 7.0.2, the static build for x86-64 that the Python package
  imageio-ffmpeg 0.7.0 carries. PyPI keeps its files for good.
- URL:
  <https://files.pythonhosted.org/packages/04/96/15fe7ef562f7494c358cbd9b521d2da82d7a331b5513703756166478bd5f/imageio_ffmpeg-0.7.0-py3-none-manylinux2014_x86_64.whl>
- sha256: `4e1f36bef7bedd4bc5dc25f60a8345d88f57133fa1e754f09b411ac61b854408`,
  measured on the download on 2026-12-27.
- Licence: GNU GPL version 3 for the program, BSD for the package around it.

## Updating the pin

Change the URL and the sha256 in `MODULE.bazel` and above, and the program's
name in `BUILD.ffmpeg`, then run `bazel test //...`.

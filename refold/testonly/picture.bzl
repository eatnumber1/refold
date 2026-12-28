# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Makes a picture with a program that people make them with."""

load("//tools:run_in_directory.bzl", "run_in_directory")

_FFMPEG = "@ffmpeg"

def png_of(name, out, size):
    """A PNG picture of FFmpeg's own test pattern, `size` as in 640x360."""
    ffmpeg = "$(execpath %s)" % _FFMPEG
    run_in_directory(
        name = name,
        srcs = [],
        out = out,
        steps = [
            ["run", ffmpeg, "-v", "error", "-cpuflags", "0", "-threads", "1"] +
            ["-f", "lavfi", "-i", "testsrc2=s=%s:d=1" % size] +
            ["-frames:v", "1", "-c:v", "png", "-pred", "mixed"] +
            ["-f", "image2", "-update", "1", "{out}"],
        ],
        tools = [_FFMPEG],
    )

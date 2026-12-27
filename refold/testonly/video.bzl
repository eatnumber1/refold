# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Makes video with the program that people make it with."""

load("//tools:run_in_directory.bzl", "run_in_directory")

_X264 = "@x264"

def h264_of(name, out, video, switches):
    """An H.264 stream that x264 makes of a YUV4MPEG2 file.

    By the extension of `out` it is alone (Annex B, .264) or in a container.
    """
    path = "$(execpath %s)"
    run_in_directory(
        name = name,
        srcs = [video],
        out = out,
        steps = [
            ["copy", "video.y4m", path % video],
            ["run", path % _X264, "--quiet", "--no-progress", "--threads", "1"] +
            switches + ["--output", "{out}", "video.y4m"],
        ],
        tools = [_X264],
    )

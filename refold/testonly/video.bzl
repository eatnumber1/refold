# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Makes video with the program that people make it with."""

load("//tools:run_in_directory.bzl", "run_in_directory")

_X264 = "@x264"

def h264_of(name, out, video, switches):
    """An H.264 stream that x264 makes of a YUV4MPEG2 file.

    By the extension of `out` it is alone (Annex B, .264) or in a container, or
    it is the pictures that a decoder has to make of it (.yuv).
    """
    path = "$(execpath %s)"
    if out.endswith(".yuv"):
        output = ["--output", "video.264", "--dump-yuv", "{out}"]
    else:
        output = ["--output", "{out}"]
    run_in_directory(
        name = name,
        srcs = [video],
        out = out,
        steps = [
            ["copy", "video.y4m", path % video],
            ["run", path % _X264, "--quiet", "--no-progress", "--threads", "1"] +
            switches + output + ["video.y4m"],
        ],
        tools = [_X264],
    )

_FFMPEG = "@ffmpeg"

def stream_of(name, out, video, format, switches):
    """An MPEG stream of a video in Matroska, with sound.

    FFmpeg makes it, in one of its formats, and the sound too: a tone in AC-3,
    as long as the video.
    """
    path = "$(execpath %s)"
    run_in_directory(
        name = name,
        srcs = [video],
        out = out,
        steps = [
            ["copy", "video.mkv", path % video],
            ["run", path % _FFMPEG, "-v", "error", "-cpuflags", "0", "-threads", "1"] +
            ["-i", "video.mkv", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000"] +
            ["-map", "0:v", "-map", "1:a", "-c:v", "copy", "-c:a", "ac3", "-b:a", "192k", "-shortest"] +
            ["-fflags", "+bitexact", "-flags:a", "+bitexact"] + switches +
            ["-f", format, "{out}"],
        ],
        tools = [_FFMPEG],
    )

def pictures_of(name, out, stream):
    """The pictures that FFmpeg makes of an H.264 stream, one after another."""
    path = "$(execpath %s)"
    run_in_directory(
        name = name,
        srcs = [stream],
        out = out,
        steps = [
            ["copy", "video.264", path % stream],
            # Without its assembly, which makes other pictures of 10 bits than
            # its C code where one of two weights is negative. Strict, so that
            # it waits for each picture that comes later but is shown before.
            ["run", path % _FFMPEG, "-v", "error", "-cpuflags", "0", "-threads", "1", "-strict", "1"] +
            ["-i", "video.264", "-fps_mode", "passthrough", "-f", "rawvideo", "{out}"],
        ],
        tools = [_FFMPEG],
    )

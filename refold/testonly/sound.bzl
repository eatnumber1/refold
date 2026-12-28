# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Makes packed sound with the program that people make it with."""

load("//tools:run_in_directory.bzl", "run_in_directory")

_FFMPEG = "@ffmpeg"

def adx_of(name, out, channels, seconds):
    """A CRI ADX file of notes that fade, and noise, which FFmpeg makes.

    Each of `channels` says how loud the notes are in one.
    """
    notes = "|".join([
        loudness +
        "*sin(2000*t+%d)*exp(-3*mod(t\\,1))+0.01*random(%d)" % (i, i)
        for i, loudness in enumerate(channels)
    ])
    sound = "aevalsrc=%s:d=%d:s=44100" % (notes, seconds)
    ffmpeg = "$(execpath %s)" % _FFMPEG
    run_in_directory(
        name = name,
        srcs = [],
        out = out,
        steps = [
            ["run", ffmpeg, "-v", "error", "-cpuflags", "0", "-threads", "1"] +
            ["-f", "lavfi", "-i", sound] +
            ["-c:a", "adpcm_adx", "-f", "adx", "{out}"],
        ],
        tools = [_FFMPEG],
    )

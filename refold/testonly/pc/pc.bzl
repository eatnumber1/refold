# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs DOS and Windows programs as a step of the build, in a guest."""

load("@bazel_skylib//rules:write_file.bzl", "write_file")
load("@bedrock//test/qemu:guest_run.bzl", "guest_run")

def dos_run(name, commands, outs, files = {}):
    """Files that DOS programs make, in DOSBox.

    Args:
      name: of the target.
      commands: lines of a batch file, which runs in C:\\.
      outs: the files of C:\\ to keep. DOS writes their names in capitals.
      files: what lies in C:\\ at first: a name of up to 8.3 characters to a
        label.
    """
    batch = name + "_RUN.BAT"
    write_file(
        name = name + "_batch",
        out = batch,
        content = ["@echo off"] + commands + [""],
        newline = "windows",
    )
    guest_run(
        name = name,
        guest_script = "guest/dos.sh",
        inputs = {"RUN.BAT": batch} | files,
        outs = outs,
        rootfs = "//refold/testonly/pc:dos",
    )

def windows_run(name, commands, outs, files = {}):
    """Files that Windows programs make, in Wine.

    Args:
      name: of the target.
      commands: what cmd.exe runs, one after another, in the directory of the
        files, each in a console of its own. Each has to succeed. If one asks for
        a key, it gets a space.
      outs: the files of that directory to keep. It must have no others that are
        new.
      files: what lies in it at first: a name to a label.
    """
    write_file(
        name = name + "_commands",
        out = name + "_commands.txt",
        content = commands + [""],
        newline = "unix",
    )
    guest_run(
        name = name,
        timeout = "long",
        guest_script = "guest/windows.sh",
        inputs = {"commands.txt": name + "_commands.txt"} | files,
        mem = 2048,
        outs = outs,
        rootfs = "//refold/testonly/pc:windows",
    )

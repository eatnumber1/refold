# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Makes archives with the programs that people make them with."""

load("//tools:run_in_directory.bzl", "run_in_directory")

_7ZIP = "@7zip//:7zzs_bin"
_INFO_ZIP = "@info_zip//:zip"
_TRRNTZIP = "@trrntzip"

def _path(label):
    return "$(execpath %s)" % label

def run_7zip(command, args):
    """The step (run_in_directory.bzl) of a command of 7-Zip."""

    # More threads could split the streams in another way on another machine.
    threads = ["-mmt=1"] if command == "a" else []
    return ["run", _path(_7ZIP), command, "-bso0", "-bsp0"] + threads + args

def _copies(members):
    """The steps that copy the members, and the members' names."""
    names = [
        native.package_relative_label(member).name.rpartition("/")[2]
        for member in members
    ]
    return [
        ["copy", name, _path(member)]
        for name, member in zip(names, members)
    ], names

def made_by_7zip(name, out, steps, srcs = []):
    """An archive that `steps` make with run_7zip."""
    run_in_directory(
        name = name,
        srcs = srcs,
        out = out,
        steps = steps,
        tools = [_7ZIP],
    )

def seven_zip_of(name, out, members, switches):
    """A 7z archive of files, without their times. See zip_of."""
    copies, names = _copies(members)
    made_by_7zip(
        name = name,
        srcs = members,
        out = out,
        steps = copies + [run_7zip("a", ["-mtm-"] + switches + ["{out}"] + names)],
    )

def zip_of(name, program, members, out, switches = []):
    """A zip of files.

    It is the same on every run and every machine, with two exceptions. What is
    encrypted differs on every run. Info-ZIP writes the user's and the group's
    number into the zip unless `switches` has -X.

    Args:
      name: of the target.
      program: "7zip", "info_zip", or "torrentzip", which is TorrentZip's own,
        trrntzip.
      members: labels of files. Each lies at the top of the zip, under its own
        name. 7-Zip and TorrentZip put them into an order of their own.
      out: the zip.
      switches: of the program. TorrentZip has none that change the zip.
    """
    copies, names = _copies(members)
    arguments = switches + ["{out}"] + names
    if program == "7zip":
        tools = [_7ZIP]
        steps = [run_7zip("a", ["-tzip"] + arguments)]
    elif program == "info_zip":
        tools = [_INFO_ZIP]
        steps = [["run", _path(_INFO_ZIP), "-q"] + arguments]
    elif program == "torrentzip":
        tools = [_INFO_ZIP, _TRRNTZIP]
        steps = [
            # It only rewrites a zip that there is already. -0 because what this
            # one packs is packed again.
            ["run", _path(_INFO_ZIP), "-q", "-0"] + arguments,
            # -l and -e keep it from writing logs.
            ["run", _path(_TRRNTZIP), "-q", "-l", "-e", "{out}"],
            # It exits with 0 whatever happened.
            ["expect", "{out}", "TORRENTZIPPED-"],
        ]
    else:
        fail("%s: no program %s" % (name, program))
    run_in_directory(
        name = name,
        srcs = members,
        out = out,
        steps = copies + steps,
        tools = tools,
    )

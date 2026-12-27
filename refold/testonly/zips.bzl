# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Makes zips with the programs that people make them with."""

# What each program runs. TorrentZip's only rewrites a zip, so another makes it.
_TOOLS = {
    "7zip": ["_7zip"],
    "info_zip": ["_info_zip"],
    "torrentzip": ["_info_zip", "_trrntzip"],
}

def _zip_of_impl(ctx):
    names = _TOOLS[ctx.attr.program]
    tools = [getattr(ctx.file, name) for name in names]

    # The members are copied there, to have the same time on every machine.
    directory = ctx.actions.declare_directory(ctx.label.name + ".members")
    arguments = ctx.actions.args()
    arguments.add(ctx.attr.program)
    arguments.add(ctx.outputs.out)

    # As a string: a directory in args is replaced by the files in it.
    arguments.add(directory.path)
    arguments.add_all(tools)
    arguments.add("--")

    # -0 because what it packs is packed again.
    arguments.add_all(["-0"] if ctx.attr.program == "torrentzip" else [])
    arguments.add_all(ctx.attr.switches)
    arguments.add("--")
    arguments.add_all(ctx.files.members)
    ctx.actions.run(
        executable = ctx.executable._make_zip,
        arguments = [arguments],
        inputs = ctx.files.members,
        tools = tools,
        outputs = [ctx.outputs.out, directory],
        mnemonic = "MakeZip",
        progress_message = "Making %{output}",
    )
    return [DefaultInfo(files = depset([ctx.outputs.out]))]

zip_of = rule(
    implementation = _zip_of_impl,
    doc = """A zip of files.

It is the same on every run and every machine: no shell and no program of the
machine is run, every member's time is one in 2001, its permissions are
rw-r--r--, and the time zone is UTC. There are two exceptions. What is encrypted
differs on every run. Info-ZIP writes the user's and the group's number into the
zip unless `switches` has -X.""",
    attrs = {
        "members": attr.label_list(
            allow_files = True,
            mandatory = True,
            doc = "Each lies at the top of the zip, under its own name. 7-Zip " +
                  "and TorrentZip put them into an order of their own.",
        ),
        "out": attr.output(mandatory = True),
        "program": attr.string(
            mandatory = True,
            values = _TOOLS.keys(),
            doc = "\"torrentzip\" is TorrentZip's own, trrntzip.",
        ),
        "switches": attr.string_list(
            doc = "Of the program. TorrentZip has none that change the zip.",
        ),
        "_7zip": attr.label(
            default = "@7zip//:7zzs_bin",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_info_zip": attr.label(
            default = "@info_zip//:zip",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_make_zip": attr.label(
            default = ":make_zip",
            executable = True,
            cfg = "exec",
        ),
        "_trrntzip": attr.label(
            default = "@trrntzip",
            allow_single_file = True,
            cfg = "exec",
        ),
    },
)

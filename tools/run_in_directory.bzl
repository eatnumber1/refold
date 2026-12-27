# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs pinned programs on files, in place of a genrule's shell."""

def _run_in_directory_impl(ctx):
    # The programs run there, on copies: they see no path of the machine, and
    # each file has the same time and permissions on every machine.
    directory = ctx.actions.declare_directory(ctx.label.name + ".directory")
    arguments = ctx.actions.args()
    arguments.add(ctx.outputs.out)

    # As a string: a directory in args is replaced by the files in it.
    arguments.add(directory.path)
    for step in ctx.attr.steps:
        arguments.add(ctx.expand_location(step, ctx.attr.srcs + ctx.attr.tools))
    ctx.actions.run(
        executable = ctx.executable._run,
        arguments = [arguments],
        inputs = ctx.files.srcs,
        tools = ctx.files.tools,
        outputs = [ctx.outputs.out, directory],
        mnemonic = "RunInDirectory",
        progress_message = "Making %{output}",
    )
    return [DefaultInfo(files = depset([ctx.outputs.out]))]

_run_in_directory = rule(
    implementation = _run_in_directory_impl,
    attrs = {
        "out": attr.output(mandatory = True),
        "srcs": attr.label_list(allow_files = True),
        "steps": attr.string_list(mandatory = True),
        "tools": attr.label_list(allow_files = True, cfg = "exec"),
        "_run": attr.label(
            default = "//tools:run_in_directory",
            executable = True,
            cfg = "exec",
        ),
    },
)

def run_in_directory(name, out, steps, srcs = [], tools = [], **kwargs):
    """Makes `out` by `steps`, in a directory that is empty at first.

    No shell and no program of the machine is run. A file that a step writes has
    the permissions rw-r--r-- and a time in 2001. A program has no variable in
    its environment but TZ, for UTC, and those that a step sets.

    Args:
      name: of the target.
      out: the file that is made.
      steps: each a list of strings, done in this order:
        ["copy", NAME, FILE]: FILE, under NAME in the directory;
        ["write", NAME, TEXT];
        ["mkdir", NAME];
        ["split", PREFIX, FILE, BYTES]: FILE in parts of BYTES, whose names are
          PREFIX000, PREFIX001 and so on;
        ["env", NAME, VALUE]: for the programs that run after it;
        ["run", PROGRAM, ARGUMENT, ...]: fails unless PROGRAM exits with 0;
        ["keep", NAME]: makes `out` of the file NAME in the directory, for a
          program that chooses the name itself;
        ["expect", FILE, TEXT]: fails unless FILE has TEXT in it.
        FILE and PROGRAM are $(execpath LABEL). In VALUE, an ARGUMENT and the
        FILE of an "expect", {out} is the path of `out`, and {root} the
        directory where $(execpath LABEL) begins.
      srcs: the files that the steps name.
      tools: the programs that they name, and what those need. Each is static,
        or runs with a pinned dynamic loader.
      **kwargs: of every rule, such as `visibility`.
    """
    _run_in_directory(
        name = name,
        srcs = srcs,
        out = out,
        steps = [word for step in steps for word in step + ["--"]],
        tools = tools,
        **kwargs
    )

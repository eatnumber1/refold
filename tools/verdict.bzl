# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""For a rule of a test that knows the verdict when Bazel reads the BUILD files.

Such a test usually writes a shell script. This one runs a program of ours.
"""

VERDICT_ATTRS = {
    "_verdict": attr.label(
        default = "//tools:verdict",
        executable = True,
        cfg = "target",
    ),
}

def verdict(ctx, failure):
    """What the rule returns: a test that prints `failure`, or passes if it is empty."""
    test = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = test,
        target_file = ctx.executable._verdict,
        is_executable = True,
    )
    failure_file = ctx.actions.declare_file(ctx.label.name + ".failure")
    ctx.actions.write(output = failure_file, content = failure)
    return [
        DefaultInfo(
            executable = test,
            runfiles = ctx.runfiles(files = [failure_file]),
        ),
    ]

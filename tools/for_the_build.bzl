# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A program, as a step of the build runs it."""

def _for_the_build_impl(ctx):
    link = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(output = link, target_file = ctx.executable.program, is_executable = True)
    return [DefaultInfo(
        files = depset([link]),
        runfiles = ctx.runfiles([link, ctx.executable.program]),
    )]

for_the_build = rule(
    doc = "`program`, as a step of the build runs it.",
    implementation = _for_the_build_impl,
    attrs = {"program": attr.label(executable = True, cfg = "exec")},
)

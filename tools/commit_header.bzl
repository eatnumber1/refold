# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A header with the commit that is built, as workspace_status.sh has it."""

def _commit_header_impl(ctx):
    arguments = ctx.actions.args()
    arguments.add(ctx.info_file)
    arguments.add(ctx.attr.variable)
    arguments.add(ctx.outputs.out)
    ctx.actions.run(
        executable = ctx.executable._write,
        arguments = [arguments],
        inputs = [ctx.info_file],
        outputs = [ctx.outputs.out],
        mnemonic = "CommitHeader",
    )
    return [DefaultInfo(files = depset([ctx.outputs.out]))]

commit_header = rule(
    doc = "Makes `out`, which defines `variable`: the commit, or \"unknown\".",
    implementation = _commit_header_impl,
    attrs = {
        "out": attr.output(mandatory = True),
        "variable": attr.string(mandatory = True),
        "_write": attr.label(
            default = "//tools:commit_header",
            executable = True,
            cfg = "exec",
        ),
    },
)

# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Puts the programs that a test runs side by side."""

def _program_directory_impl(ctx):
    links = []
    for target, name in ctx.attr.programs.items():
        link = ctx.actions.declare_file(ctx.label.name + "/" + name)

        # Bazel makes this itself, where a copy would run a program of the host.
        ctx.actions.symlink(output = link, target_file = target[DefaultInfo].files.to_list()[0])
        links.append(link)
    return [DefaultInfo(files = depset(links))]

program_directory = rule(
    implementation = _program_directory_impl,
    doc = "A directory with the name of the target, of links to programs.",
    attrs = {
        "programs": attr.label_keyed_string_dict(
            mandatory = True,
            allow_files = True,
            doc = "The name in the directory of each file.",
        ),
    },
)

# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""RARLAB's rar, out of a package of Debian's."""

def _rar_program_impl(ctx):
    ctx.download_and_extract(
        ctx.attr.urls,
        sha256 = ctx.attr.sha256,
        type = "deb",
    )
    ctx.extract("data.tar.gz")
    ctx.symlink(ctx.attr.build_file, "BUILD.bazel")
    return ctx.repo_metadata(reproducible = True)

rar_program = repository_rule(
    implementation = _rar_program_impl,
    doc = "The files of a .deb package, whose archive of files is in it.",
    attrs = {
        "build_file": attr.label(mandatory = True),
        "sha256": attr.string(mandatory = True),
        "urls": attr.string_list(mandatory = True),
    },
)

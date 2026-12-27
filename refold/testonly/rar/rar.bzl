# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Archives that RARLAB's rar makes (third_party/rar/README.md)."""

def _rar_archive_impl(ctx):
    out = ctx.actions.declare_directory(ctx.label.name)
    args = ctx.actions.args()
    args.add(ctx.file.rar)
    args.add(out.path)
    args.add_all(ctx.attr.switches)
    args.add("--")
    args.add_all(ctx.files.srcs)
    ctx.actions.run(
        outputs = [out],
        inputs = ctx.files.srcs,
        tools = [ctx.file.rar],
        executable = ctx.executable._make_rar,
        arguments = [args],
        mnemonic = "MakeRar",
    )
    return [DefaultInfo(
        files = depset([out]),
        runfiles = ctx.runfiles([out]),
    )]

rar_archive = rule(
    implementation = _rar_archive_impl,
    doc = "A directory with NAME.rar, or with its volumes NAME.part1.rar and " +
          "so on, of the files in their order.",
    attrs = {
        "rar": attr.label(
            doc = "Which version packs. Both write RAR 4.",
            allow_single_file = True,
            default = "@rar_4_20//:rar",
        ),
        "srcs": attr.label_list(allow_files = True, mandatory = True),
        "switches": attr.string_list(
            doc = "Of rar, such as -m5, -s for a solid archive and -v100k for " +
                  "volumes of 100,000 bytes.",
        ),
        "_make_rar": attr.label(
            cfg = "exec",
            default = "//refold/testonly/rar:make_rar",
            executable = True,
        ),
    },
)

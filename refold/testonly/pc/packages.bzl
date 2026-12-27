# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The files of Debian packages, put together without a program of the host."""

_DataInfo = provider(
    "The data.tar of each package, as it lies in the .deb.",
    fields = {"tars": "A depset of files."},
)

def _data_aspect_impl(_target, ctx):
    # rules_distroless repacks data.tar in a genrule, whose shell is the host's.
    # An aspect sees the genrule's inputs, so the genrule never runs.
    if ctx.rule.kind == "genrule":
        return [_DataInfo(tars = depset(ctx.rule.files.srcs))]
    below = getattr(ctx.rule.attr, "srcs", None) or []
    actual = getattr(ctx.rule.attr, "actual", None)
    return [_DataInfo(tars = depset(transitive = [
        target[_DataInfo].tars
        for target in below + ([actual] if actual else [])
        if _DataInfo in target
    ]))]

_data_aspect = aspect(
    implementation = _data_aspect_impl,
    attr_aspects = ["actual", "srcs"],
)

def _debian_tar_impl(ctx):
    tars = ctx.attr.packages[_DataInfo].tars
    out = ctx.actions.declare_file(ctx.label.name + ".tar")
    arguments = ctx.actions.args()
    arguments.add("-cf", out)

    # bsdtar takes the entries of an archive whose name follows an @.
    arguments.add_all(tars, format_each = "@%s")
    ctx.actions.run(
        executable = ctx.executable._bsdtar,
        arguments = [arguments],
        inputs = tars,
        outputs = [out],
        mnemonic = "DebianTar",
        progress_message = "Putting together the packages of %{label}",
    )
    return [DefaultInfo(files = depset([out]))]

debian_tar = rule(
    implementation = _debian_tar_impl,
    doc = """One tar of all files of some Debian packages, for guest_rootfs.

It takes the place of rules_distroless's `:flat`, which bash scripts of the host
make. It lacks /var/lib/dpkg/status, which only dpkg reads.""",
    attrs = {
        "packages": attr.label(
            doc = "@SET//:packages of an apt.install with that dependency_set.",
            mandatory = True,
            aspects = [_data_aspect],
        ),
        "_bsdtar": attr.label(
            default = "@libarchive//tar:bsdtar",
            executable = True,
            cfg = "exec",
        ),
    },
)

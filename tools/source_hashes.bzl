# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What is released has to stay made of the same sources (README.md, "Freezing").

`source_hashes` hashes each C++ library that its `libraries` are made of: its
files, as the build has them, patches included, the commands that compile it, and
the names of what it depends on. frozen_sources_test compares the hashes of the
borrowed ones with those of what is frozen. Of refold's own, changed_code.bzl
compares the code.

Not in a hash: the compiler and its C++ library, and what _OUTSIDE names.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

# Errors, texts, containers and system calls. They decide nothing about the bytes
# of an object, and change too often to be frozen.
_OUTSIDE = ("abseil-cpp+", "bedrock+")

_DEPS = ["deps", "implementation_deps"]

_FILES = ["srcs", "hdrs", "textual_hdrs", "additional_compiler_inputs"]

_Sources = provider(
    "What the C++ libraries of a target are made of.",
    fields = {
        "files": "a depset of their files",
        "lines": "a depset of what HashSources reads (source_hashes.h)",
    },
)

def _argument(ctx, argument):
    # The same for each configuration, so that only its options tell them apart.
    return argument.replace(ctx.bin_dir.path, "BIN")

def _sources_impl(target, ctx):
    if target.label.repo_name in _OUTSIDE:
        return [_Sources(files = depset(), lines = depset())]
    deps = [
        dep
        for name in _DEPS
        for dep in getattr(ctx.rule.attr, name, None) or []
    ]
    files = []
    lines = []
    if CcInfo in target:
        lines.append("library %s" % target.label)
        for dep in deps:
            lines.append("dep %s" % dep.label)
        for option in getattr(ctx.rule.attr, "linkopts", []):
            lines.append("word " + json.encode("linkopt " + option))
        for action in target.actions:
            # Their includes and defines are also those of the headers that they
            # are given. A warning changes nothing that is compiled.
            if action.mnemonic == "CppCompile":
                lines.append("word " + json.encode([
                    _argument(ctx, argument)
                    for argument in action.argv
                    if not argument.startswith("-W") or "," in argument
                ]))
        for name in _FILES:
            for file in getattr(ctx.rule.files, name, []):
                files.append(file)
                lines.append("word " + json.encode("%s %s" % (name, file.short_path)))
                lines.append("file %s" % file.path)
    below = [dep[_Sources] for dep in deps if _Sources in dep]
    return [_Sources(
        files = depset(files, transitive = [each.files for each in below]),
        # One text for each library, so that the depset keeps its lines together.
        lines = depset(
            ["\n".join(lines)] if lines else [],
            transitive = [each.lines for each in below],
        ),
    )]

_sources = aspect(
    implementation = _sources_impl,
    attr_aspects = _DEPS,
)

# A run that measures coverage is given the commands of any other.
_without_coverage = transition(
    implementation = lambda settings, attr: {
        "//command_line_option:collect_code_coverage": False,
    },
    inputs = [],
    outputs = ["//command_line_option:collect_code_coverage"],
)

def _borrowed(lines):
    return None if lines.startswith("library @@//") else lines

def _source_hashes_impl(ctx):
    sources = [each[_Sources] for each in ctx.attr.libraries]
    content = ctx.actions.args()
    content.set_param_file_format("multiline")
    content.add_all(
        depset(transitive = [each.lines for each in sources]),
        map_each = _borrowed if ctx.attr.only_borrowed else None,
    )
    lines = ctx.actions.declare_file(ctx.label.name + ".lines")
    ctx.actions.write(lines, content)
    out = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.run(
        executable = ctx.executable._program,
        arguments = [ctx.actions.args().add(out).add(lines)],
        inputs = depset([lines], transitive = [each.files for each in sources]),
        outputs = [out],
        mnemonic = "SourceHashes",
    )
    return [
        DefaultInfo(files = depset([out])),
        OutputGroupInfo(lines = depset([lines])),
    ]

source_hashes = rule(
    doc = "Makes NAME.txt, with the hash of each library that `libraries` " +
          "are made of. Its output group `lines` is what was hashed.",
    implementation = _source_hashes_impl,
    attrs = {
        "libraries": attr.label_list(
            aspects = [_sources],
            cfg = _without_coverage,
            mandatory = True,
        ),
        "only_borrowed": attr.bool(doc = "Leave out this repository's own."),
        "_program": attr.label(
            default = "//tools:source_hashes",
            executable = True,
            cfg = "exec",
        ),
    },
)

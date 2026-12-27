# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The check that a program over the core library is thin.

DESIGN.md, "The core library, librefold": no format or conversion code may be in
the tool or the daemon, so neither may depend on a codec or a format library.
"""

# The library, what every program needs, and nothing that knows a format.
_CORE = [
    "//refold:compare_trees",
    "//refold/core:bytes",
    "//refold/core:place",
    "//refold/core:recipe",
    "//refold:file_bytes",
    "//refold:functions",
    "//refold:ingest",
    "//refold:materialize",
    "//refold:recompress",
    "//refold:store",
    "@nlohmann_json//:json",
    # rules_cc adds it to every program.
    "@rules_cc//:link_extra_lib",
]
_CORE_REPOS = [
    Label("@absl//absl/status").repo_name,
    Label("@bedrock//bedrock:status").repo_name,
]

_Deps = provider("The direct dependencies of a program.", fields = ["labels"])

def _deps_impl(_target, ctx):
    if ctx.rule.kind != "cc_binary":
        fail("%s is a %s: thin_test looks only at a cc_binary" % (ctx.label, ctx.rule.kind))
    attr = ctx.rule.attr
    found = [dep.label for dep in attr.deps + attr.dynamic_deps]

    # What is linked by other ways than a dependency.
    found += [src.label for src in attr.srcs if not src.label.name.endswith((".cc", ".h"))]
    if "layering_check" not in attr.features:
        fail("%s needs the feature layering_check: without it, it can include the headers of what its dependencies use" % ctx.label)
    if attr.linkopts:
        fail("%s has linkopts, which can link anything" % ctx.label)
    return [_Deps(labels = found)]

_deps_aspect = aspect(implementation = _deps_impl)

def _thin_test_impl(ctx):
    core = [Label(label) for label in _CORE]
    found = sorted([
        str(label)
        for label in ctx.attr.program[_Deps].labels
        if label not in core and label.repo_name not in _CORE_REPOS
    ])
    expected = sorted([str(label.label) for label in ctx.attr.finds])
    script = ctx.actions.declare_file(ctx.label.name + ".sh")
    lines = ["#!/bin/sh"]
    if found != expected:
        lines += [
            "echo '%s depends on, beside the core: %s'" % (ctx.attr.program.label, " ".join(found)),
            "echo 'expected: %s'" % " ".join(expected),
            "exit 1",
        ]
    ctx.actions.write(script, "\n".join(lines) + "\n", is_executable = True)
    return [DefaultInfo(executable = script)]

thin_test = rule(
    doc = "Passes if `program` depends directly on the core and on `finds` alone.",
    implementation = _thin_test_impl,
    test = True,
    attrs = {
        "program": attr.label(mandatory = True, aspects = [_deps_aspect]),
        "finds": attr.label_list(
            doc = "What a program made to break the rule depends on.",
        ),
    },
)

# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of host_programs.bzl."""

load(":host_programs.bzl", "HostPrograms", "host_programs")
load(":verdict.bzl", "VERDICT_ATTRS", "verdict")

def _found_test_impl(ctx):
    programs = ctx.attr.target[HostPrograms]
    found = programs.found + [
        "%s: %s" % (each.label, "; ".join(each.found))
        for each in programs.elsewhere.to_list()
    ]
    if found == ctx.attr.finds:
        return verdict(ctx, "")
    return verdict(ctx, "found %s, expected %s" % (found, ctx.attr.finds))

found_test = rule(
    doc = "Passes if the check finds `finds` in `target`, and nothing else.",
    implementation = _found_test_impl,
    test = True,
    attrs = VERDICT_ATTRS | {
        "finds": attr.string_list(),
        "target": attr.label(mandatory = True, aspects = [host_programs]),
    },
)

def _runs_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.run(outputs = [out], executable = ctx.attr.program)
    return [DefaultInfo(files = depset([out]))]

runs = rule(
    implementation = _runs_impl,
    attrs = {"program": attr.string(mandatory = True)},
)

def _writes_script_impl(ctx):
    script = ctx.actions.declare_file(ctx.label.name + ".sh")
    ctx.actions.write(script, "#!/bin/sh\ntrue\n", is_executable = True)
    return [DefaultInfo(executable = script)]

writes_script = rule(implementation = _writes_script_impl, executable = True)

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

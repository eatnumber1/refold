# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests that count the work of a program instead of taking its time.

    counted_test(
        name = "read_cost_test",
        srcs = ["read_cost_test.cc"],
        deps = ["//refold/testonly:work_meter", ...],
    )

The whole test is compiled once more, with the borrowed libraries, so that it
says so each time it comes to another part of the code (a basic block).
refold/testonly/work_meter.h counts that. The number does not depend on how
fast the machine is.
"""

load("@bedrock//tools/build_settings:host_only.bzl", "NOT_SANITIZER_COMPATIBLE")
load("@rules_cc//cc:defs.bzl", "cc_binary")

def _counted_impl(settings, _attr):
    return {
        # It would count what the coverage itself does.
        "//command_line_option:collect_code_coverage": False,
        "//command_line_option:copt": settings["//command_line_option:copt"] +
                                      ["-fsanitize-coverage=trace-pc"],
    }

_counted = transition(
    implementation = _counted_impl,
    inputs = ["//command_line_option:copt"],
    outputs = [
        "//command_line_option:collect_code_coverage",
        "//command_line_option:copt",
    ],
)

def _counted_test_impl(ctx):
    program = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = program,
        target_file = ctx.executable.binary,
        is_executable = True,
    )
    runfiles = ctx.runfiles(files = [program])
    return [DefaultInfo(
        executable = program,
        runfiles = runfiles.merge(ctx.attr.binary[0][DefaultInfo].default_runfiles),
    )]

_counted_test = rule(
    implementation = _counted_test_impl,
    attrs = {
        "binary": attr.label(cfg = _counted, executable = True),
    },
    test = True,
)

def counted_test(name, srcs, deps, data = [], **kwargs):
    """A cc_test of which each step is counted.

    Args:
      name: of the test.
      srcs: as of a cc_test.
      deps: as of a cc_test, with //refold/testonly:work_meter.
      data: as of a cc_test.
      **kwargs: of the test, such as size.
    """
    cc_binary(
        name = name + "_program",
        testonly = True,
        srcs = srcs,
        data = data,
        # Without the steps it fails.
        tags = ["manual"],
        deps = deps,
    )
    _counted_test(
        name = name,
        binary = name + "_program",
        # The meter wraps the allocator ASan replaces and counts basic blocks
        # before instrumentation adds its own branches.
        target_compatible_with = NOT_SANITIZER_COMPATIBLE,
        **kwargs
    )

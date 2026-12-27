# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A test that other targets build."""

load("@rules_cc//cc:defs.bzl", "cc_test")

def built_test(name, targets, **kwargs):
    """Passes if `targets` build. bazel_skylib's build_test needs a shell."""
    cc_test(
        name = name,
        size = "small",
        data = targets,
        deps = ["//tools:built_main"],
        **kwargs
    )

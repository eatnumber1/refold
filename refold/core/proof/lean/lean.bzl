# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Modules of Lean, which are proofs: one that Lean refuses does not build."""

load("@bazel_skylib//rules:build_test.bzl", "build_test")

def lean_proof(name, deps = [], data = []):
    """The module `Refold.NAME`, and the test `NAME_proof_test` of it.

    `deps` are the modules that it imports, all of them, and `data` the files
    whose text it includes. A warning is an error: a proof that says `sorry`
    has one.
    """
    source = "Refold/%s.lean" % name
    texts = " ".join(["$(execpath %s)" % text for text in [source] + data])

    # Lean follows symlinks, and would find itself outside the sandbox and
    # include files that are not declared: it reads copies.
    copies = "$(RULEDIR)/%s_texts" % name
    native.genrule(
        name = name,
        srcs = [source] + deps + data + ["@lean//:init"],
        outs = ["Refold/%s.olean" % name],
        cmd = " && ".join([
            "mkdir -p %s" % copies,
            "cp -L --parents %s %s" % (texts, copies),
            " ".join([
                "LEAN_PATH=$(RULEDIR)",
                "$(execpath @lean//:lean) -DwarningAsError=true",
                "--root=%s -o $@ %s/$(execpath %s)" % (copies, copies, source),
            ]),
        ]),
        # The pinned release is for Linux on x86-64.
        target_compatible_with = [
            "@platforms//cpu:x86_64",
            "@platforms//os:linux",
        ],
        tools = ["@lean//:lean"],
    )
    build_test(
        name = name + "_proof_test",
        targets = [":" + name],
    )

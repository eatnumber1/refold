# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Modules of Lean, which are proofs: one that Lean refuses does not build."""

load("//tools:built_test.bzl", "built_test")
load("//tools:run_in_directory.bzl", "run_in_directory")

# The C library that Lean loads. Without it, that would be the machine's.
_SYSROOT = "@llvm_release//sysroot"
_LIBRARIES = "$(execpath %s)/usr/lib/x86_64-linux-gnu" % _SYSROOT

def _parents(paths):
    """The directories above `paths`, each after the one that it is in."""
    parents = {}
    for path in paths:
        parts = path.split("/")
        for length in range(1, len(parts)):
            parents["/".join(parts[:length])] = True
    return parents.keys()

def lean_proof(name, deps = [], data = []):
    """The module `Refold.NAME`, and the test `NAME_proof_test` of it.

    `deps` are the modules that it imports, all of them, and `data` the files
    whose text it includes. A warning is an error: a proof that says `sorry`
    has one.
    """
    source = "Refold/%s.lean" % name
    lean = Label("@lean//:lean")

    # Lean follows symlinks, and would find itself outside the sandbox and
    # include files that are not declared: it reads copies, which lie to each
    # other as the files do.
    copies = {}
    for text in [source] + data:
        label = native.package_relative_label(text)
        copies["texts/%s/%s" % (label.package, label.name)] = "$(execpath %s)" % text
    for dep in deps:
        module = "Refold/%s.olean" % native.package_relative_label(dep).name
        copies["modules/" + module] = "$(execpath %s)" % dep
    run_in_directory(
        name = name,
        testonly = True,
        srcs = [source] + deps + data + ["@lean//:init", _SYSROOT],
        out = "Refold/%s.olean" % name,
        steps = [["mkdir", parent] for parent in _parents(copies.keys())] + [
            ["copy", copy, text]
            for copy, text in copies.items()
        ] + [
            # Lean finds its own modules beside its program, but the program
            # that the kernel sees is the loader.
            ["env", "LEAN_PATH", "modules:{root}/%s/lib/lean" % lean.workspace_root],
            [
                "run",
                _LIBRARIES + "/ld-linux-x86-64.so.2",
                "--library-path",
                "{root}/" + _LIBRARIES,
                "{root}/$(execpath %s)" % lean,
                "-DwarningAsError=true",
                "--root=texts",
                "-o",
                "{out}",
                "texts/%s/%s" % (native.package_name(), source),
            ],
        ],
        # The pinned release is for Linux on x86-64.
        target_compatible_with = [
            "@platforms//cpu:x86_64",
            "@platforms//os:linux",
        ],
        tools = [lean],
    )
    built_test(
        name = name + "_proof_test",
        size = "small",
        timeout = "short",
        targets = [":" + name],
    )

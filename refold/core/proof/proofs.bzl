# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Proofs of the core by crux-llvm, each with planted breaks it has to find."""

load("@bazel_skylib//rules:copy_file.bzl", "copy_file")
load("@bedrock//bedrock/proof:bitcode.bzl", "bitcode")
load("@bedrock//bedrock/proof:crux.bzl", "crux_module", "crux_run")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("@rules_cc//cc:defs.bzl", "cc_library")

def _run(
        name,
        source,
        deps,
        stand_ins,
        defines = [],
        plants = [],
        header = None,
        stop_at_first = False):
    """`header` is the planted one that the harness reads for the real one."""
    if header:
        defines = defines + ["PROVED_HEADER=\\\"%s/%s.h\\\"" %
                             (native.package_name(), header)]
    cc_library(
        name = name + "_lib",
        srcs = [source],
        hdrs = [header + ".h"] if header else [],
        local_defines = defines,
        deps = [
            ":any_function",
            ":harness",
        ] + deps,
    )
    bitcode(
        name = name + "_bc",
        dep = ":" + name + "_lib",
        only_needed = True,
        overrides = ["@bedrock//bedrock/proof:stubs"] + stand_ins,
        plants = plants,
    )
    crux_module(name + "_module", ":" + name + "_bc", extract = False)
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        stop_at_first = stop_at_first,
    )

def core_proof(
        name,
        source,
        lib,
        src,
        plants,
        parts = [],
        run_to_the_end = [],
        stand_ins = [],
        deps = []):
    """The proof of `source` over `lib`, for every input that `source` allows.

    Tests: `NAME_proof_test`; `NAME_vacuity_test`, green only if crux gets past
    the last check of the harness for some input, since a proof that no input
    reaches says nothing; the same for each of `parts`, which the harness names
    where it calls ReachedPart; and `NAME_plant_PLANT_canary_test` for each of
    `plants`, a break in `src` that crux has to find: its name, what the
    disproved check is named, the text, and what is put in its place. Crux ends
    at the first check that it disproves, which must then be the one named; a
    plant in `run_to_the_end` breaks another check before the one named.

    If `src` is a header, `source` includes it as PROVED_HEADER where that is
    defined.

    `stand_ins` are libraries whose functions take the place of those that `lib`
    calls, and `deps` are those whose headers `source` or `src` includes too.
    """
    names = [plant for plant, _, _, _ in plants]
    for plant in run_to_the_end:
        if plant not in names:
            fail("%s: no plant is named %s" % (name, plant))
    deps = [lib] + deps
    _run(name, source, deps, stand_ins)
    verdict_test(
        name + "_proof_test",
        name,
        ["valid"],
    )
    vacuity = name + "_vacuity"
    _run(
        vacuity,
        source,
        deps,
        stand_ins,
        ["VACUITY"],
        # Each of `parts` is a find of its own.
        stop_at_first = not parts,
    )
    verdict_test(vacuity + "_test", vacuity, ["found", "vacuity"])
    for part in parts:
        verdict_test("%s_%s_test" % (vacuity, part), vacuity, ["found", part])
    for plant, what, old, new in plants:
        run = "%s_plant_%s" % (name, plant)
        plant_source(
            name = run + "_plant",
            src = src,
            substitutions = {old: new},
        )
        if src.endswith(".h"):
            copy_file(
                name = run + "_header",
                src = ":" + run + "_plant",
                out = run + ".h",
                # Without this it runs cp.
                allow_symlink = True,
            )
            _run(
                run,
                source,
                deps,
                stand_ins,
                header = run,
                stop_at_first = plant not in run_to_the_end,
            )
            verdict_test(run + "_canary_test", run, ["found", what])
            continue
        cc_library(
            name = run + "_plant_lib",
            srcs = [":" + run + "_plant"],
            deps = deps,
        )
        _run(
            run,
            source,
            deps,
            stand_ins,
            plants = [":" + run + "_plant_lib"],
            stop_at_first = plant not in run_to_the_end,
        )
        verdict_test(run + "_canary_test", run, ["found", what])

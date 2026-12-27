# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The check that no build step or test uses a program of the machine it runs on.

.bazelrc applies `no_host_programs` to every target that a build names, so
`bazel test //...` fails for one that uses such a program. It does not see what a
target tagged `manual` does or one of another repository, such as those of the
BUILD files in third_party, nor what a step's own program runs or loads
(README.md, "What the build takes from the machine").
"""

HostPrograms = provider(
    "What of a target uses a program of the host.",
    fields = {"found": "a list of sentences, empty if nothing does"},
)

# The steps of bedrock's macros for proofs (bedrock/proof/crux.bzl and
# bitcode.bzl there), which use the shell and timeout. They are
# bedrock's to change; delete this once they are.
_BEDROCK_MACRO = "core_proof"
_BEDROCK_STEPS = ("_crux", "_module")

# The genrules of fsgauntlet's qemu_cc_test (test/qemu/qemu_cc_test.bzl and
# modules.bzl there), which make the first file system of a guest in the shell.
# They are fsgauntlet's to change; delete this once they are.
_GUEST_MACRO = "guest_test"

# What files are called that a program of the host would have to run. A script
# with another name is not seen: a rule can't read a file.
_SCRIPTS = ("bash", "pl", "py", "sh")

def _is_bedrocks(target, ctx):
    return (target.label.package == "refold/core/proof" and
            getattr(ctx.rule.attr, "generator_function", None) == _BEDROCK_MACRO and
            target.label.name.endswith(_BEDROCK_STEPS))

def _is_guests(target, ctx):
    name = target.label.name
    return (ctx.rule.kind == "genrule" and
            getattr(ctx.rule.attr, "generator_function", None) == _GUEST_MACRO and
            (name.endswith("_initramfs") or
             (name.startswith("modules_") and name.endswith("_cpio"))))

def _found(target, ctx):
    # What another module does in its own repository is not ours to change.
    if (target.label.repo_name or _is_bedrocks(target, ctx) or
        _is_guests(target, ctx)):
        return []
    kind = ctx.rule.kind
    if kind == "genrule":
        return ["a genrule runs its command in the host's shell"]
    if kind.startswith(("sh_", "py_")):
        return ["a %s runs in the host's shell or python" % kind]
    found = []
    for name in dir(ctx.rule.files):
        for file in getattr(ctx.rule.files, name):
            # Not Bazel's own, with which it starts a test.
            if (file.is_source and not file.owner.repo_name and
                file.extension in _SCRIPTS):
                found.append("%s is a script" % file.basename)
    for action in target.actions:
        # A path of the host, or a name that is looked up on its PATH.
        argv = action.argv
        if argv and (argv[0].startswith("/") or "/" not in argv[0]):
            found.append("%s runs %s of the host" % (action.mnemonic, argv[0]))

        # A script that the rule writes, such as a test's.
        content = action.content
        if content and content.startswith("#!"):
            found.append("%s is a script for %s" % (
                action.outputs.to_list()[0].basename,
                content.split("\n")[0][2:].strip(),
            ))
    return found

def _host_programs_impl(target, ctx):
    return [HostPrograms(found = _found(target, ctx))]

host_programs = aspect(
    doc = "Finds what a target uses of the host, and does not fail.",
    implementation = _host_programs_impl,
    provides = [HostPrograms],
)

def _no_host_programs_impl(target, _ctx):
    found = target[HostPrograms].found
    if found:
        fail(("%s: %s; fix: run a pinned program with run_in_directory " +
              "(//tools:run_in_directory.bzl) or run_binary of bazel_skylib") %
             (target.label, "; ".join(found)))
    return []

no_host_programs = aspect(
    doc = "Does not build a target that uses a program of the host.",
    implementation = _no_host_programs_impl,
    requires = [host_programs],
)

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

# What files are called that a program of the host would have to run. A script
# with another name is not seen: a rule can't read a file.
_SCRIPTS = ("bash", "pl", "py", "sh")

# Packs the scripts that a guest of bedrock's guest_run runs. It only reads them,
# and the shell that runs them is the guest's.
_GUEST_SCRIPTS = Label("@bedrock//test/qemu:make_scripts_archive")

def _packed_for_a_guest(ctx):
    """The names of the attributes whose scripts no program of the host runs."""
    program = getattr(ctx.rule.attr, "program", None)
    if (ctx.rule.kind == "run_program" and type(program) == "Target" and
        program.label == _GUEST_SCRIPTS):
        return ["srcs"]
    return []

def _found(target, ctx):
    # What another module does in its own repository is not ours to change.
    if target.label.repo_name:
        return []
    kind = ctx.rule.kind
    if kind == "genrule":
        return ["a genrule runs its command in the host's shell"]
    if kind.startswith(("sh_", "py_")):
        return ["a %s runs in the host's shell or python" % kind]
    found = []
    for name in dir(ctx.rule.files):
        if name in _packed_for_a_guest(ctx):
            continue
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

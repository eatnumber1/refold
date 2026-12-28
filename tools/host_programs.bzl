# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The check that no build step or test uses a program of the machine it runs on.

.bazelrc applies `no_host_programs` to every target that a build names, so
`bazel test //...` fails for one that uses such a program, or that depends on a
target of another repository that does. It does not see what a target tagged
`manual` does or a toolchain, nor what a step's own program runs or loads
(README.md, "What the build takes from the machine").
"""

HostPrograms = provider(
    "What of a target uses a program of the host.",
    fields = {
        "found": "a list of sentences, empty if nothing does",
        "elsewhere": "a depset of structs with a `label`, its `found` and " +
                     "whether it `repacks` a Debian package: what the target " +
                     "depends on in other repositories",
    },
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

def _run_by_actions(target):
    found = []
    for action in target.actions:
        # A path of the host, or a name that is looked up on its PATH.
        argv = action.argv
        if argv and (argv[0].startswith("/") or "/" not in argv[0]):
            found.append("%s runs %s of the host" % (action.mnemonic, argv[0]))
    return found

def _found(target, ctx):
    kind = ctx.rule.kind
    if kind == "genrule":
        return ["a genrule runs its command in the host's shell"]

    # Another module may hold a script that nothing here runs, so there only what
    # its steps run counts.
    if target.label.repo_name:
        return _run_by_actions(target)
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
    found.extend(_run_by_actions(target))
    for action in target.actions:
        # A script that the rule writes, such as a test's.
        content = action.content
        if content and content.startswith("#!"):
            found.append("%s is a script for %s" % (
                action.outputs.to_list()[0].basename,
                content.split("\n")[0][2:].strip(),
            ))
    return found

def _repacks(target, ctx):
    """Whether it is the genrule of rules_distroless that repacks a package."""
    return (ctx.rule.kind == "genrule" and
            [file.basename for file in target.files.to_list()] ==
            ["content.tar.gz"])

def _dependencies(ctx):
    """The `elsewhere` of each target that this one depends on."""
    below = []
    for name in dir(ctx.rule.attr):
        # It is the test that this check finds what `target` uses.
        if ctx.rule.kind == "found_test" and name == "target":
            continue
        value = getattr(ctx.rule.attr, name)
        if type(value) == "dict":
            value = value.keys() + value.values()
        for each in value if type(value) == "list" else [value]:
            if type(each) == "Target" and HostPrograms in each:
                elsewhere = each[HostPrograms].elsewhere

                # bedrock's third_party/debian/debian_packages.bzl: it takes
                # what these genrules read, not what they make, so they never
                # run. It takes any other tar as it is made.
                if ctx.rule.kind == "debian_files" and name == "packages":
                    elsewhere = depset([
                        step
                        for step in elsewhere.to_list()
                        if not step.repacks
                    ])
                below.append(elsewhere)
    return below

def _host_programs_impl(target, ctx):
    found = _found(target, ctx)
    here = []
    if found and target.label.repo_name:
        here = [struct(
            found = tuple(found),
            label = target.label,
            repacks = _repacks(target, ctx),
        )]
    return [HostPrograms(
        found = found,
        elsewhere = depset(
            here,
            transitive = _dependencies(ctx),
        ),
    )]

host_programs = aspect(
    doc = "Finds what a target uses of the host, and does not fail.",
    implementation = _host_programs_impl,
    # Without it, an aspect stops at a file that a genrule makes.
    apply_to_generating_rules = True,
    attr_aspects = ["*"],
    provides = [HostPrograms],
)

def _no_host_programs_impl(target, _ctx):
    found = target[HostPrograms].found
    if found:
        fail(("%s: %s; fix: run a pinned program with run_in_directory " +
              "(//tools:run_in_directory.bzl) or run_binary of bazel_skylib") %
             (target.label, "; ".join(found)))
    for each in target[HostPrograms].elsewhere.to_list():
        fail(("%s depends on %s: %s; fix: change it in its repository or " +
              "do without it") %
             (target.label, each.label, "; ".join(each.found)))
    return []

no_host_programs = aspect(
    doc = "Does not build a target that uses a program of the host.",
    implementation = _no_host_programs_impl,
    apply_to_generating_rules = True,
    requires = [host_programs],
)

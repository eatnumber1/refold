# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The check that no two C++ types that are linked together have one name.

The linker says nothing of it, neither does it with ThinLTO, and the address
sanitizer compares only variables. So everything is compiled once more with debug
information, which names each type with its file, line and size.
"""

load("@rules_cc//cc:defs.bzl", "cc_test")

_Types = provider(
    "The lists of the types that a target and what it links define.",
    fields = {"lists": "a depset of files"},
)

def _types_impl(target, ctx):
    lists = []
    groups = target[OutputGroupInfo] if OutputGroupInfo in target else None
    objects = [
        file
        for file in getattr(groups, "compilation_outputs", depset()).to_list()
        if file.extension == "o"
    ]
    if objects:
        out = ctx.actions.declare_file(ctx.label.name + ".types")
        args = ctx.actions.args()
        args.add(out)
        args.add(ctx.file._dwarfdump)
        args.add_all(objects)
        ctx.actions.run(
            outputs = [out],
            inputs = objects,
            tools = ctx.files._dwarfdump_files,
            executable = ctx.executable._type_names,
            arguments = [args],
            mnemonic = "TypeNames",
        )
        lists.append(out)
    below = []
    for name in ("deps", "implementation_deps"):
        for dep in getattr(ctx.rule.attr, name, None) or []:
            if _Types in dep:
                below.append(dep[_Types].lists)
    return [_Types(lists = depset(lists, transitive = below))]

_types = aspect(
    implementation = _types_impl,
    attr_aspects = ["deps", "implementation_deps"],
    attrs = {
        "_dwarfdump": attr.label(
            default = "@llvm_release//:bin/llvm-dwarfdump",
            allow_single_file = True,
            cfg = "exec",
        ),
        # The program, what starts it and the libraries that it loads.
        "_dwarfdump_files": attr.label(
            default = "@llvm_release//:llvm-dwarfdump",
            cfg = "exec",
        ),
        "_type_names": attr.label(
            default = "//tools:type_names",
            executable = True,
            cfg = "exec",
        ),
    },
)

def _debug_impl(settings, _attr):
    return {"//command_line_option:copt": settings["//command_line_option:copt"] +
                                          ["-g", "-fstandalone-debug"]}

_debug = transition(
    implementation = _debug_impl,
    inputs = ["//command_line_option:copt"],
    outputs = ["//command_line_option:copt"],
)

def _type_lists_impl(ctx):
    lists = depset(transitive = [target[_Types].lists for target in ctx.attr.targets])
    return [DefaultInfo(files = lists, runfiles = ctx.runfiles(transitive_files = lists))]

type_lists = rule(
    doc = "A list of the types of each of `targets` and of what they link.",
    implementation = _type_lists_impl,
    attrs = {
        "targets": attr.label_list(aspects = [_types], cfg = _debug),
    },
)

def shared_names_test(name):
    """Fails if two types have one name in what the package has above this line.

    What those targets link is read too, borrowed libraries among it.
    """
    type_lists(
        name = name + "_types",
        testonly = True,
        targets = [
            ":" + target
            for target, rule in native.existing_rules().items()
            if rule["kind"] in ("cc_binary", "cc_library", "cc_test")
        ],
    )
    cc_test(
        name = name,
        size = "small",
        timeout = "short",
        srcs = ["//tools:shared_names_main.cc"],
        args = ["$(rootpaths :%s_types)" % name],
        data = [":%s_types" % name],
        deps = [
            "//tools:type_names_lib",
            "@absl//absl/status:statusor",
            "@absl//absl/strings:str_format",
            "@bedrock//bedrock:span_of",
            "@bedrock//bedrock/testonly:files",
        ],
    )

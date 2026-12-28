# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What reads stored data has to stay the same (README.md, "Freezing").

`changed_code` compiles two versions of the functions with the same compiler and
options to LLVM's bitcode, and compares what the functions reach. A comment, a
moved line, and what only writes make no difference. The code is that before any
optimization, so that a change does not spread to what calls it. An assert(3) is part of it,
with its line.

Not compared: the compiler and its C++ library, what _OUTSIDE names, and
assembly. source_hashes.bzl hashes the borrowed libraries, since both versions
are made with those of today.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

# As in source_hashes.bzl. What they define is known by its name.
_OUTSIDE = ("abseil-cpp+", "bedrock+")

_FLAGS = [
    "-emit-llvm",
    "-Xclang",
    "-disable-llvm-passes",
    "-g0",
    # Without it each access to memory names the type that it has.
    "-fno-strict-aliasing",
]

def _bitcode_impl(settings, attr):
    flags = list(_FLAGS)
    if attr.before and attr.before.workspace_root:
        # CHECK says in which file it is. An older version has it elsewhere.
        flags.append("-fmacro-prefix-map=%s/=" % attr.before.workspace_root)
    return {
        "//command_line_option:collect_code_coverage": False,
        "//command_line_option:copt": settings["//command_line_option:copt"] + flags,
    }

_bitcode = transition(
    implementation = _bitcode_impl,
    inputs = ["//command_line_option:copt"],
    outputs = [
        "//command_line_option:collect_code_coverage",
        "//command_line_option:copt",
    ],
)

def _link(ctx, library, name):
    objects = [
        object
        for input in library[CcInfo].linking_context.linker_inputs.to_list()
        if input.owner.repo_name not in _OUTSIDE
        for part in input.libraries
        for object in part.pic_objects or part.objects
    ]
    out = ctx.actions.declare_file("%s_%s.bc" % (ctx.label.name, name))
    ctx.actions.run(
        executable = ctx.executable._program,
        arguments = [
            ctx.actions.args().add("link").add(out).add(ctx.file._link).add_all(objects),
        ],
        inputs = objects,
        outputs = [out],
        tools = ctx.files._link_files,
        mnemonic = "BitcodeLink",
    )
    return out

def _changed_code_impl(ctx):
    modules = [_link(ctx, ctx.attr.now[0], "now")]
    if ctx.attr.before:
        modules.append(_link(ctx, ctx.attr.before[0], "before"))
    if bool(ctx.attr.before) != bool(ctx.attr.functions):
        fail("`before` and `functions` need each other.")
    out = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.run(
        executable = ctx.executable._program,
        arguments = [
            ctx.actions.args().add("compare").add(out).add(ctx.file._dis)
                .add_all(modules).add_all(ctx.attr.functions)
                .add_all(["-"] + ctx.attr.not_frozen if ctx.attr.before else []),
        ],
        inputs = modules,
        outputs = [out],
        tools = ctx.files._dis_files,
        mnemonic = "ChangedCode",
    )
    return [DefaultInfo(files = depset([out]))]

def _llvm(label, **kwargs):
    return attr.label(default = "@llvm_release//:" + label, cfg = "exec", **kwargs)

changed_code = rule(
    doc = "Makes NAME.txt, with a line for each part of the code of " +
          "`functions` that is another in `now` than in `before`. Both are " +
          "libraries with an AllFunctions. Without `before`, all functions of " +
          "`now` are compared with themselves, which shows that they can be.",
    implementation = _changed_code_impl,
    attrs = {
        "before": attr.label(cfg = _bitcode, providers = [CcInfo]),
        "functions": attr.string_list(),
        "not_frozen": attr.string_list(
            doc = "The functions of `before` that may still change.",
        ),
        "now": attr.label(cfg = _bitcode, mandatory = True, providers = [CcInfo]),
        "_dis": _llvm("bin/llvm-dis", allow_single_file = True),
        # The program, what starts it and the libraries that it loads.
        "_dis_files": _llvm("llvm-dis"),
        "_link": _llvm("bin/llvm-link", allow_single_file = True),
        "_link_files": _llvm("llvm-link"),
        "_program": attr.label(
            default = "//tools:changed_code",
            executable = True,
            cfg = "exec",
        ),
    },
)

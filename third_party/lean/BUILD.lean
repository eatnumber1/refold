# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Of Lean's release, only what checks a proof that imports nothing but Init.
filegroup(
    name = "lean",
    srcs = ["bin/lean"],
    visibility = ["//visibility:public"],
)

filegroup(
    name = "init",
    srcs = glob([
        "lib/lean/*.so",
        "lib/lean/Init.*",
        "lib/lean/Init/**",
    ]),
    visibility = ["//visibility:public"],
)

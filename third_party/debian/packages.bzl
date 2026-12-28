# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unpacks binary packages of Debian, whose programs make test archives."""

def _debian_packages_impl(repository_ctx):
    for path, sha256 in repository_ctx.attr.packages.items():
        name = path.split("/")[-1]
        repository_ctx.download_and_extract(
            url = "https://snapshot.debian.org/archive/debian/{}/pool/{}".format(
                repository_ctx.attr.snapshot,
                path,
            ),
            output = "packages/" + name,
            sha256 = sha256,
            type = "deb",
        )
        repository_ctx.extract(
            "packages/{}/data.tar.xz".format(name),
            output = "root",
        )
        repository_ctx.delete("packages/" + name)
    repository_ctx.symlink(repository_ctx.attr.build_file, "BUILD.bazel")
    return repository_ctx.repo_metadata(reproducible = True)

debian_packages = repository_rule(
    implementation = _debian_packages_impl,
    attrs = {
        "build_file": attr.label(mandatory = True, allow_single_file = True),
        "packages": attr.string_dict(
            mandatory = True,
            doc = "The sha256 of each package, by its path in pool.",
        ),
        "snapshot": attr.string(
            mandatory = True,
            doc = "The time of a snapshot at snapshot.debian.org.",
        ),
    },
)

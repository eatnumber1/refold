# xz

liblzma and the `xz` program, from the Bazel Central Registry. `MODULE.bazel`
pins the version, and Bazel checks the hash that the registry has for it.

`copy_without_shell.patch` changes the module's BUILD file, not xz: a header is
copied by a symlink instead of by `cp` in the machine's shell
([the rule](/AGENTS.md#what-protects-the-product)).

## Updating the pin

Change the version in `MODULE.bazel`, and run
`bazel mod deps --lockfile_mode=update`. If the patch does not apply, look
whether the module's `copy_config` still needs it.

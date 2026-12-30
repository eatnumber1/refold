# xz

liblzma and the `xz` program, from the Bazel Central Registry. `MODULE.bazel`
pins the version, and Bazel checks the hash that the registry has for it.

`copy_without_shell.patch` changes the module's BUILD file, not xz: a header is
copied by a symlink instead of by `cp` in the machine's shell
([the rule](/AGENTS.md#what-protects-the-product)).

`filter_find.patch` wraps `encoder_find` and `decoder_find` so they are called
through matching function pointers instead of a cast to `lzma_filter_find`, as
in xz 5.8.1.

## Updating the pin

Change the version in `MODULE.bazel`, and run
`bazel mod deps --lockfile_mode=update`. If the patch does not apply, look
whether the module's `copy_config` still needs it.

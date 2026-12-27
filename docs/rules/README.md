# refold's rules

`AGENTS.md` is generated: `_agents.md` is its template, and the rules it names
are files of [groundrules](https://github.com/eatnumber1/groundrules). Change
what is refold's own in the template, and a shared rule in groundrules. A rule
that only refold needs is a file here, `TOPIC/NAME.md`. If it needs a word that
the shared list lacks, put the word in `words.txt` here and give that file to
`agents_page()` in the root `BUILD.bazel` as `words`.

After a change here, or of the pin:

```bash
bazel build //:agents && install -m 644 bazel-bin/agents.md AGENTS.md
```

`//:agents_current_test` fails until that is done. To take newer rules, put the
new commit of groundrules in both `MODULE.bazel` and the root `BUILD.bazel`.

After the build, the shared rules at the pinned commit are on disk, with their
reasons, in `$(bazel info output_base)/external/groundrules+/docs/rules/`.

# refold's rules

`AGENTS.md` is generated from the template `_agents.md`. Its line
`<!-- shared rules -->` stands for every rule that
[bedrock](https://github.com/eatnumber1/bedrock/blob/main/groundrules/README.md)
puts on the page of each project, so a new one comes with the pin. If one does
not hold here, name it with the reason in `without`, in the root `BUILD.bazel`.
Change what is refold's own in the template, and a shared rule in bedrock. A
rule that only refold needs is a file here, `TOPIC/NAME.md`. If it needs a word
that the shared list lacks, add the word to `words.txt` here.

After a change here, or of the pin:

```bash
bazel build //:agents && install -m 644 bazel-bin/agents.md AGENTS.md
```

`//:agents_current_test` fails until that is done. To take newer rules, put the
new commit of bedrock in `MODULE.bazel` ([The bedrock
pin](/README.md#the-bedrock-pin)).

After the build, the shared rules at the pinned commit are on disk, with their
reasons, in `$(bazel info output_base)/external/bedrock+/docs/rules/`.

# refold's rules

`AGENTS.md` is generated: `_agents.md` is its template, and the rules it names
are files of dircachefs. Change what is refold's own in the template, and a
shared rule in dircachefs. The links go to the commit whose text is here, now
`6504d4e9cdd01929405743aef15e549bf70097d6`.

Until the shared rules have a project of their own, take a newer version by hand
and commit the result. dcfs's own program makes the page. In a checkout of
dircachefs at the commit to take, with REFOLD the path of this repository:

```bash
bazel build //tools:agents_md
bazel-bin/tools/agents_md "$REFOLD/docs/rules/_agents.md" \
    $(git ls-files ':(glob)docs/rules/*/[!_]*.md') |
  sed "s#](docs/#](https://github.com/eatnumber1/dircachefs/blob/$(git rev-parse HEAD)/docs/#" \
    > "$REFOLD/AGENTS.md"
```

Then write that commit in this file. No check compares `AGENTS.md` with its
sources yet.

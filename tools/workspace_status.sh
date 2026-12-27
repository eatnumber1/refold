#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# What Bazel asks for before a build: the commit, for //refold:refold_commit.
# Without git, as in an archive of the source, there is none.
commit=$(git rev-parse HEAD 2>/dev/null) || exit 0
test -z "$(git status --porcelain 2>/dev/null)" || commit="$commit-changed"
echo "STABLE_REFOLD_COMMIT $commit"

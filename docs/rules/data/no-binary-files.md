---
id: rule-no-binary-files
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
purpose: A binary file cannot be read in a review and stays in the history for good.
who: [everyone]
applies_when: You add a file that is not text.
section: data
order: 30
layout: block
title: No binary files
---

A commit must not add a binary file without the approval of russ.

<!-- background -->

russ, 2026-12-26: "Do not check in binary blobs into the repository without my
direct approval." The rule that an agent may [merge without
approval](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/merge-without-approval.md)
does not give it. A commit that adds an approved one quotes russ and the date.

A tool or a source archive comes in as a pinned Bazel external, and [test
data](/docs/rules/data/fake-test-data.md) is generated.

No check enforces this yet. dcfs has the same rule, with a list of approved
files and a check that is written for its own tree.

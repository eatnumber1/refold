---
id: rule-private-data
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
purpose: The collection is private, and this repository is public (russ, 2026-12-26).
who: [everyone]
applies_when: You read or measure the collection that refold is built for.
section: data
order: 10
layout: block
title: Private data stays where it is
---

- An agent must not copy private data from the machine of the private data.
- An agent must not write personal information of private data.
- An agent must not run Bazel with private data.
- An agent may measure private data on the machine of the private data.

<!-- background -->

Private data is the collection that refold is built for first, and anything
else on the machine that holds it. russ, 2026-12-26: "Do not copy data out of
[it] or write PII about it. You may run the 7z measuring tool, or otherwise do
analysis about this data set." The machine has no name here, as this repository
is public.

Copying is any way out of that machine: a file, a part of one, a listing, or
output pasted into a commit, a pull request, a document or a message. Personal
information is whatever says something about a person. A file or directory name
can do that, so do not write one down (a reading, not russ's words).

A remote build sends its sources, inputs, command lines, outputs and logs to
BuildBuddy, so Bazel never gets private data: not as a source, not as an input,
and not as an argument of `bazel run`. Build the tool with Bazel, then run
`bazel-bin/refold/measure_7z` itself.

What may leave is a conclusion: counts, sizes, ratios and times over many files,
which name none of them. It can decide a design, and which [fake
data](/docs/rules/data/fake-test-data.md) to make.

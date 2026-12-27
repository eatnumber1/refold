---
id: rule-fake-test-data
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
purpose: A test shows nothing private and anyone can run it (russ, 2026-12-26).
who: [everyone]
applies_when: You write a test that needs data.
section: data
order: 20
layout: block
title: Tests use fake data
---

A test must use fake data. A test must not use private data. A Bazel target
should generate the fake data.

<!-- background -->

russ, 2026-12-26: "Use only fake data, preferably data you generate using bazel
build rules." A conclusion from [private
data](/docs/rules/data/private-data.md) can decide what to generate, but the
data itself is never copied. His example: "if you decide checkpoints are
worthwhile, write a bazel rule that generates a 7z compressed solid archive
which you can test checkpoints against."

`//refold/testonly` does it for 7z: a program writes the members from a fixed
seed, and the pinned 7-Zip packs them during the build.

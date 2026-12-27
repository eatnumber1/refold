<!-- Generated from docs/rules/_agents.md and dcfs's rule files; do not edit.
     docs/rules/README.md says how. -->

# Working on refold

refold follows the rules of [dcfs](https://github.com/eatnumber1/dircachefs)
(russ, 2026-12-26: "I want us using the same agent rules as dcfs"). The rules
linked below are dcfs's own text. A rule has one home, its file there, which
also has the reasons and russ's words. In them, read "dcfs" as refold.

[When each rule applies](docs/rules/when.md) finds the other rules a task needs,
and [the style guide](docs/style.md) those for code. They hold here too, except
those about dcfs itself: its cache, its backing file system and its protocol.
What refold is and does is in [the design](/DESIGN.md).

"Agent" is everyone who works here: russ's sessions, their workers and the cloud
threads.

## What is different in refold

refold has no Integration session, history gate, lane or QEMU harness yet. Until
it has, these stand in place of the dcfs rules that need them:

- Landing: A thread pushes only branches of its own whose names begin with
  `claude/`, and never by force over another's work. It lands a change with a
  pull request, squashed to a single commit on `master`. The thread may merge it
  without russ's review (russ, 2026-12-26: "You can merge without my review.").
  The one review of a code change, below, still comes first.
- Tests before landing: An agent runs every test of the repository through Bazel
  on the change, rebased on `master`, and lands it only if they pass. A test
  that fails on `master` is fixed first.
- `Weakens` lines: russ judges what the rules below give to Integration.
- Privileges: refold runs as any user, so dcfs's rule that it needs root does
  not hold. A test that mounts a file system or needs root runs in a QEMU guest.
  Any other test runs on the host and needs neither root nor a certain kernel.

## What protects the product

<!-- rule: style/test-first -->
<!-- rule: process/test-weakening -->
<!-- rule: style/never-lower-coverage -->
<!-- rule: style/warnings-are-errors -->
<!-- rule: style/everything-through-bazel -->
<!-- rule: process/bazel-kvm -->
<!-- rule: style/no-timers -->
<!-- rule: style/test-each-behaviour-one-way -->

## What protects the machine

<!-- rule: process/docker-is-production -->
<!-- rule: process/keys-stay-on-this-machine -->
<!-- rule: process/kill-only-your-own -->
<!-- rule: agents/no-pkill-self -->
<!-- rule: agents/no-polling-loops -->
<!-- rule: process/numbered-trusted-lanes -->
<!-- rule: process/warm-lanes-only -->
<!-- rule: process/bazel-output-bases -->

## How a change lands

<!-- rule: agents/cd-into-lane -->
<!-- rule: process/stay-in-lane -->
<!-- rule: process/one-review -->
<!-- rule: process/coauthor-trailer -->
<!-- rule: process/main-checkout-never-dirty -->

## How we stay fast

<!-- rule: process/little-process -->
<!-- rule: style/mechanize-rules -->
<!-- rule: process/repository-tools -->

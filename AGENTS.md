<!-- Generated from docs/rules/_agents.md and dcfs's rule files; do not edit.
     docs/rules/README.md says how. -->

# Working on refold

refold follows the rules of [dcfs](https://github.com/eatnumber1/dircachefs)
(russ, 2026-12-26: "I want us using the same agent rules as dcfs"). The rules
linked below are dcfs's own text. A rule has one home, its file there, which
also has the reasons and russ's words. In them, read "dcfs" as refold.

[When each rule applies](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/when.md) finds the other rules a task needs,
and [the style guide](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/style.md) those for code. They hold here too, except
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

- [Test first](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/test-first.md): When an author changes
  behaviour, the author must first write a failing test. A commit that changes
  behaviour must quote the failure of the test.
- [Test weakening](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/test-weakening.md): An author must not
  weaken a test for speed or a pass. When a commit weakens a test, the commit
  must carry a `Weakens` line. Integration must judge each `Weakens` line. When
  a commit loosens a dcfs test, russ must judge the `Weakens` line. When a
  commit deletes an unsubsumed check of a surviving subject, russ must judge the
  `Weakens` line. When a commit deletes the last check of a kind, russ must
  judge the `Weakens` line. When a commit deletes product behaviour, russ must
  judge the `Weakens` line. When a commit removes a test from the history gate,
  the `Weakens` line must name the replacement, the deleted subject or the
  ruling of russ. When a commit grows a shrink-only list, the commit must carry
  a `Grows` line.
- [Never lower the coverage baseline](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/never-lower-coverage.md):
  A commit must not lower the coverage baseline. When a commit raises the
  coverage baseline, the commit must cite a coverage run. A test must cover each
  new line.
- [Warnings are errors](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/warnings-are-errors.md): A build must
  treat each warning as an error. A suppression must carry a comment.
- [Everything goes through Bazel](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/everything-through-bazel.md):
  Each build step, tool, image and test must be a Bazel target. A check must not
  contain a fallback outside Bazel. The untracked-file check may contain a
  fallback outside Bazel.
- [Bazel with KVM](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/bazel-kvm.md): When a machine has KVM, an
  agent must run Bazel with KVM. When a Bazel server lacks KVM, the agent must
  stop the Bazel server.
- [No timers](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/no-timers.md): Code must wait for an event
  instead of a time. When an event does not send a signal, code may use a
  timeout. A timeout must carry a comment. Only russ may approve a timer of
  dcfs. The correctness of a design must not depend on a time bound. The
  efficiency of a design may depend on a time bound.
- [Test each behaviour one way](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/test-each-behaviour-one-way.md):
  An author must not write a duplicate test. When an upstream test duplicates a
  dcfs test, the author must delete the dcfs test. When a dcfs test subsumes an
  upstream test, an author must not run the upstream test.

## What protects the machine

- [Docker is production](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/docker-is-production.md): An agent
  must not use a foreign container. An agent must not change a foreign Docker
  image, Docker volume or Docker network. An agent must not run a Docker prune.
  An agent must not change the configuration of the Docker daemon.
- [Keys stay on this machine](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/keys-stay-on-this-machine.md):
  An agent must not print, log, copy or commit a credential. An agent must not
  send a credential. A tool may send a credential to the service of the
  credential. Only the tool of an installed credential may read the installed
  credential.
- [Kill only your own processes](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/kill-only-your-own.md): An
  agent must not signal a foreign process. An agent may signal an orphan
  process. An agent must signal a process by the PID of the process.
- [No pkill of yourself](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/agents/no-pkill-self.md): An agent must not
  select a process by a self-matching pattern.
- [No polling loops](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/agents/no-polling-loops.md): Checked-in code
  must not contain a polling loop. An agent may run a polling loop. The polling
  loop of an agent must check whether the awaited process exists.
- [Numbered, trusted lanes](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/numbered-trusted-lanes.md): When
  a machine has a lane, an agent must work in a trusted lane. When a machine has
  a lane, an agent must not create a checkout. Only russ may trust a lane.
- [Warm lanes only](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/warm-lanes-only.md): When an agent starts
  a worker, the agent must name the lane of the worker.
- [Output bases](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/bazel-output-bases.md): Only Integration may
  delete the output base of a lane. Integration must not delete the output base
  of a live lane. When a run uses an output base, Integration must not delete
  the output base.

## How a change lands

- [Run in your lane](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/agents/cd-into-lane.md): An agent must run each
  command in the lane of the agent.
- [Write in your lane](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/stay-in-lane.md): An agent must not
  write a file outside the lane of the agent.
- [One review](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/one-review.md): A reviewer must read each code
  change once. A reviewer must report each defect of behaviour or a test. A
  reviewer must not report a defect of wording. A reviewer must check whether
  each behaviour change has a failing test. When an author fixes a finding, the
  reviewer must read the fix alone. An author may land a document or a follow-up
  row without a review.
- [Coauthor trailer](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/coauthor-trailer.md): A commit must
  carry a `Co-Authored-By` line. The `Co-Authored-By` line must name the model
  of the author.
- [The main checkout](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/main-checkout-never-dirty.md): An agent
  must not edit a file in the main checkout. An agent must land a range by
  fast-forward.

## How we stay fast

- [Little process](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/little-process.md): Before an author adds
  a procedure, the author must delete an old procedure. Work on dcfs, a test or
  a model should come before work on a tool. A worker must not coordinate
  another agent.
- [Mechanize every rule you can](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/style/mechanize-rules.md): An author
  must propose a rule with a check. When a check covers a rule, the rule must
  name the check.
- [Repository tools](https://github.com/eatnumber1/dircachefs/blob/6504d4e9cdd01929405743aef15e549bf70097d6/docs/rules/process/repository-tools.md): A scratch script
  must not change the repository. When no reviewed tool fits, an agent must file
  a follow-up. An agent must not write a parallel tool.

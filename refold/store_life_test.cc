// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every state that a small store can come to, by any calls in any order, and
// from each of them every call, stopped at every step: by a crash, by a power
// cut that loses any of what was not synced, and by a disk that is full. What
// the store could make before, and still has to keep, it can make after
// (DESIGN.md, "Better compression in later versions").

#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/join.h"
#include "refold/core/manifest.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/hash.h"
#include "refold/store.h"
#include "refold/testonly/disk_recorder.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;

// Its input, and then its parameters.
class Append : public Function {
 public:
  std::string_view name() const override { return "append"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    std::vector<std::unique_ptr<const Bytes>> parts;
    ASSIGN_OR_RETURN(parts.emplace_back(), Join(inputs));
    parts.push_back(InMemory(parameters));
    return Join(std::move(parts));
  }
};

ObjectId IdOf(std::string_view text) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(text));
  return {.hash = hash.Digest()};
}

// Its inputs, one after another.
class Joiner : public Function {
 public:
  std::string_view name() const override { return "join"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view, Inputs inputs) const override {
    return Join(inputs);
  }
};

// The same as Append, but only for the deep archive.
class DeepAppend : public Append {
 public:
  std::string_view name() const override { return "deep-append"; }
  bool is_deep() const override { return true; }
};

// What is so once a call has said that it is done, whatever happens then.
enum class Done {
  kNothing,
  kCanMake,
  kCanMakeWithFiles,
  kAskedFor,
  // Has no recipe any more, but its bytes.
  kOnlyBytes,
};

struct Call {
  std::string name;
  std::function<absl::Status(Store &)> run;
  // Of this object.
  Done done = Done::kNothing;
  std::string object{};
  // What this call takes the mark from.
  std::string forgets{};
  bool frees = false;
  // An object that it may leave, with what is made from it, to a file outside.
  std::string relies_on_files{};
  // Whether it is done after any kill.
  bool must_work = false;
  // Whether it may ask for what cannot be made, and what that is.
  bool asks = false;
  std::string asked_for{};
  // Whether something else was going on, so that what the objects that were
  // asked for are made from may be another.
  bool only_asked_for = false;
};

// The objects that a state can make, first with the files outside the store and
// then without them.
struct Makes {
  std::set<std::string> with_files;
  std::set<std::string> without_files;
  // Those that their former recipes make, if the present ones do not.
  std::set<std::string> by_former;
  // Of the roots and what they are made from. nullopt if a recipe on the way
  // cannot be read.
  std::optional<std::set<std::string>> needed;
  // The roots alone, if all of them can be read.
  std::optional<std::set<std::string>> asked_for;
  std::set<std::string> needed_by_manifests;
  // Those that a normal root needs, by whether a read may take any time.
  std::set<std::string> fast;
  std::set<std::string> slow;
};

class StoreLifeTest : public testing::Test {
 protected:
  void SetUp() override {
    // In memory, if there is such a place: it writes many millions of files.
    std::string parent = "/dev/shm";
    if (!std::filesystem::is_directory(parent)) parent = testing::TempDir();
    ASSERT_OK_AND_ASSIGN(std::string root,
                         bedrock::MakeTempDirectory(parent, "life"));
    root_ = std::filesystem::canonical(root).string();
    path_ = root_ + "/store";
    outside_ = root_ + "/outside";
    ASSERT_THAT(bedrock::MakeDirectory(outside_), IsOk());
  }
  void TearDown() override {
    RecordProperty("states", absl::StrCat(known_.size()));
    RecordProperty("changes", absl::StrCat(checked_.size()));
    RecordProperty("stops", absl::StrCat(checks_));
    bedrock::RemoveAll(root_);
  }

  static Conversion AppendTo(const std::string &input,
                             const std::string &object) {
    return {.recipe = {.object = IdOf(object),
                       .size = object.size(),
                       .function = "append",
                       .version = 1,
                       .parameters = object.substr(input.size()),
                       .inputs = {IdOf(input)}},
            .original = nullptr};
  }
  static Conversion JoinOf(const std::vector<std::string> &inputs) {
    Conversion join = {.recipe = {.object = IdOf(absl::StrJoin(inputs, "")),
                                  .size = absl::StrJoin(inputs, "").size(),
                                  .function = "join",
                                  .version = 1,
                                  .parameters = {},
                                  .inputs = {}},
                       .original = nullptr};
    for (const std::string &input : inputs) {
      join.recipe.inputs.push_back(IdOf(input));
    }
    return join;
  }
  // "ab" with "c" after it, and so on.
  static Call Commit(const std::string &input, const std::string &object) {
    return CommitAll(absl::StrCat("make ", object, " from ", input), object,
                     {AppendTo(input, object)});
  }
  static Call CommitAll(std::string name, std::string object,
                        std::vector<Conversion> plan) {
    return {.name = std::move(name),
            .run = [conversions = std::move(plan)](
                       Store &store) { return store.Commit(conversions); },
            .done = Done::kCanMakeWithFiles,
            .object = std::move(object)};
  }
  static Call Put(const std::string &object) {
    return {
        .name = "put " + object,
        .run =
            [=](Store &store) { return store.Put(*InMemory(object)).status(); },
        .done = Done::kCanMake,
        .object = object,
        .must_work = true};
  }
  static Call Restore(const std::string &object) {
    return {.name = "restore " + object,
            .run = [=](Store &store) { return store.Restore(IdOf(object)); },
            .done = Done::kCanMake,
            .object = object};
  }
  static Call RemoveStored(const std::string &object) {
    return {
        .name = "remove the bytes of " + object,
        .run = [=](Store &store) { return store.RemoveStored(IdOf(object)); },
        .relies_on_files = object};
  }
  // It may have no former form, or none that can be put back.
  static Call Undo(const std::string &object, Done done = Done::kNothing) {
    return {.name = "undo " + object,
            .run = [=](Store &store) { return store.Undo(IdOf(object)); },
            .done = done,
            .object = object};
  }
  static Call KeepOnlyBytes(const std::string &object) {
    return {
        .name = "keep only the bytes of " + object,
        .run = [=](Store &store) { return store.KeepOnlyBytes(IdOf(object)); },
        .done = Done::kOnlyBytes,
        .object = object};
  }
  static Call CommitDeep(const std::string &input, const std::string &object) {
    Conversion deep = AppendTo(input, object);
    deep.recipe.function = "deep-append";
    Call call = CommitAll(absl::StrCat("make ", object, " deep from ", input),
                          object, {deep});
    return call;
  }
  static Call AskIn(Mode mode, const std::string &object) {
    Call call = Ask(object);
    absl::StrAppend(&call.name, mode == Mode::kDeep ? " deep" : " normal");
    call.run = [=](Store &store) -> absl::Status {
      RETURN_IF_ERROR(store.AddRoot(IdOf(object), /*is_manifest=*/false, mode));
      return store.SetMode(IdOf(object), mode);
    };
    return call;
  }
  static Call NoteTried(const std::string &object) {
    return {.name = "note what was tried on " + object,
            .run =
                [=](Store &store) {
                  return store.NoteTried(IdOf(object), "one", 1);
                },
            .must_work = true};
  }
  static Call Ask(const std::string &object, bool is_manifest = false) {
    return {.name = "ask for " + object,
            .run =
                [=](Store &store) {
                  return store.AddRoot(IdOf(object), is_manifest);
                },
            .done = Done::kAskedFor,
            .object = object,
            .asks = true,
            .asked_for = object};
  }
  static Call Forget(const std::string &object) {
    return {.name = "forget " + object,
            .run = [=](Store &store) { return store.RemoveRoot(IdOf(object)); },
            .forgets = object};
  }
  static Call Free() {
    return {.name = "free",
            .run =
                [](Store &store) {
                  absl::Status failed = absl::OkStatus();
                  absl::Status status = store.Free(
                      [&](const Store::Spare &, const absl::Status &one) {
                        failed.Update(one);
                        return absl::OkStatus();
                      });
                  status.Update(failed);
                  return status;
                },
            .frees = true};
  }
  Call Locate(const std::string &object) {
    std::string file = absl::StrCat(outside_, "/", IdOf(object).Hex());
    EXPECT_THAT(bedrock::WriteStringToFile(file, object), IsOk());
    return {.name = "locate " + object,
            .run = [=](Store &store) { return store.Locate(file).status(); },
            .done = Done::kCanMakeWithFiles,
            .object = object,
            .must_work = true};
  }

  absl::StatusOr<std::unique_ptr<Store>> Open() {
    return Store::Open(path_, Functions(std::make_unique<Append>(),
                                        std::make_unique<DeepAppend>(),
                                        std::make_unique<Joiner>()));
  }
  // `emptied` are directories that have no file of these, or are among those
  // that have.
  void Write(const Files &files, const std::set<std::string> &emptied = {}) {
    bedrock::RemoveAll(path_);
    ASSERT_THAT(bedrock::MakeDirectory(path_), IsOk());
    std::set<std::string> made = emptied;
    for (const std::string &directory : emptied) {
      ASSERT_THAT(bedrock::MakeDirectory(absl::StrCat(path_, "/", directory)),
                  IsOk());
    }
    for (const auto &[file, bytes] : files) {
      for (size_t slash = file.find('/'); slash != std::string::npos;
           slash = file.find('/', slash + 1)) {
        std::string directory = file.substr(0, slash);
        if (made.insert(directory).second) {
          ASSERT_THAT(
              bedrock::MakeDirectory(absl::StrCat(path_, "/", directory)),
              IsOk());
        }
      }
      ASSERT_THAT(
          bedrock::WriteStringToFile(absl::StrCat(path_, "/", file), bytes),
          IsOk());
    }
  }

  std::set<std::string> CanMake(const Store &store) {
    // The last is for one whose hashes are gone.
    const auto kCannotMake = ::testing::AnyOf(
        absl::StatusCode::kNotFound, absl::StatusCode::kDataLoss,
        absl::StatusCode::kFailedPrecondition);
    std::set<std::string> made;
    for (const std::string &object : objects_) {
      absl::StatusOr<std::unique_ptr<const Bytes>> bytes =
          store.Get(IdOf(object));
      if (!bytes.ok()) {
        EXPECT_THAT(bytes.status().code(), kCannotMake) << bytes.status();
        continue;
      }
      absl::StatusOr<std::string> text = ReadAll(**bytes);
      if (!text.ok()) {
        EXPECT_THAT(text.status().code(), kCannotMake) << text.status();
        continue;
      }
      EXPECT_EQ(*text, object);
      made.insert(object);
    }
    return made;
  }
  const Makes &MakesOf(const Files &files) {
    auto [known, is_new] = makes_.try_emplace(files);
    if (!is_new) return known->second;
    Write(files);
    absl::StatusOr<std::unique_ptr<Store>> store = Open();
    if (!store.ok()) {
      ADD_FAILURE() << store.status();
      return known->second;
    }
    known->second.with_files = CanMake(**store);
    EXPECT_THAT(bedrock::syscalls::renameat2(bedrock::DirFd::kCwd, outside_,
                                             bedrock::DirFd::kCwd,
                                             outside_ + "-away", 0),
                IsOk());
    known->second.without_files = CanMake(**store);
    EXPECT_THAT(
        bedrock::syscalls::renameat2(bedrock::DirFd::kCwd, outside_ + "-away",
                                     bedrock::DirFd::kCwd, outside_, 0),
        IsOk());
    if (auto needed = (*store)->Needed(); needed.ok()) {
      known->second.needed.emplace();
      for (const std::string &object : objects_) {
        if (needed->contains(IdOf(object))) {
          known->second.needed->insert(object);
        }
      }
    }
    if (auto normal = (*store)->NeededByNormal(); normal.ok()) {
      for (const std::string &object : objects_) {
        if (!normal->contains(IdOf(object))) continue;
        absl::StatusOr<bool> is_deep = (*store)->IsDeep(IdOf(object));
        // Better slow than lost.
        if (!is_deep.ok() || !known->second.with_files.contains(object)) {
          continue;
        }
        (*is_deep ? known->second.slow : known->second.fast).insert(object);
      }
    }
    for (const std::string &object : objects_) {
      auto former = (*store)->FindFormer(IdOf(object));
      if (known->second.with_files.contains(object) || !former.ok() ||
          !former->has_value() || !(*former)->recipe.has_value()) {
        continue;
      }
      if (absl::c_all_of((*former)->recipe->inputs, [&](const ObjectId &id) {
            return absl::c_any_of(
                known->second.with_files,
                [&](const std::string &input) { return IdOf(input) == id; });
          })) {
        known->second.by_former.insert(object);
      }
    }
    if (auto roots = (*store)->Roots(); roots.ok()) {
      known->second.asked_for.emplace();
      for (const std::string &object : objects_) {
        if (absl::c_any_of(*roots, [&](const Root &root) {
              return root.object == IdOf(object);
            })) {
          known->second.asked_for->insert(object);
          // What Store::Needed says of it is not relied on.
          if (auto file = file_of_.find(object); file != file_of_.end()) {
            known->second.needed_by_manifests.insert(file->second);
          }
        }
      }
    }
    return known->second;
  }

  // What was lost between the two by `call`, if anything.
  std::string Lost(const Files &before, const Call &call, const Files &after) {
    const Makes &old = MakesOf(before);
    const Makes &now = MakesOf(after);
    std::string lost;
    auto look = [&](const std::set<std::string> &had,
                    const std::set<std::string> &has, std::string_view how) {
      for (const std::string &object : had) {
        if (has.contains(object)) continue;
        const auto &kept = call.only_asked_for ? old.asked_for : old.needed;
        if (call.frees && kept.has_value() && !kept->contains(object) &&
            !old.needed_by_manifests.contains(object)) {
          continue;
        }
        absl::StrAppend(&lost, object, how, "; ");
      }
    };
    look(old.with_files, now.with_files, " with the files outside");
    std::set<std::string> alone = old.without_files;
    if (!call.relies_on_files.empty()) {
      std::erase_if(alone, [&](const std::string &object) {
        return object.starts_with(call.relies_on_files);
      });
    }
    look(alone, now.without_files, " without them");
    if (call.frees) {
      for (const std::string &object : old.by_former) {
        if (!now.with_files.contains(object) &&
            !now.by_former.contains(object) &&
            !(old.needed.has_value() && !old.needed->contains(object))) {
          absl::StrAppend(&lost, "the former form of ", object, "; ");
        }
      }
    }
    for (const std::string &object : old.fast) {
      if (now.slow.contains(object)) {
        absl::StrAppend(&lost, "the fast form of ", object, "; ");
      }
    }
    // A mark may be on an object that could not be made before, or on one whose
    // bytes hid that its recipe is damaged. Nothing is freed then.
    bool may_ask =
        call.asks && (is_damaged_ || !old.with_files.contains(call.asked_for));
    if (old.needed.has_value() && !now.needed.has_value() && !may_ask) {
      absl::StrAppend(&lost, "what is needed; ");
    }
    if (old.asked_for.has_value()) {
      for (const std::string &object : *old.asked_for) {
        if (object != call.forgets &&
            !(now.asked_for.has_value() && now.asked_for->contains(object))) {
          absl::StrAppend(&lost, "that ", object, " was asked for; ");
        }
      }
    }
    return lost;
  }
  static std::string Text(const Files &files) {
    return absl::StrJoin(files, "\n", [](std::string *out, const auto &file) {
      absl::StrAppend(out, "  ", file.first.substr(0, 14), " ",
                      file.second.size());
    });
  }
  void Check(const Files &before, const Call &call, const Files &after,
             std::string_view when) {
    ++checks_;
    if (after == before) return;
    Add(after);
    if (!checked_
             .insert({before, after,
                      absl::StrCat(call.frees, call.relies_on_files, "/",
                                   call.asked_for, "/", call.asks,
                                   call.only_asked_for, call.forgets)})
             .second) {
      return;
    }
    std::string lost = Lost(before, call, after);
    if (lost.empty()) return;
    ADD_FAILURE() << call.name << ", " << when << ", loses " << lost
                  << "\nbefore:\n"
                  << Text(before) << "\nafter:\n"
                  << Text(after);
  }

  // After `call` said that it was done.
  void CheckDone(const Call &call, const Files &after, std::string_view when) {
    const Makes &now = MakesOf(after);
    bool is_done = true;
    switch (call.done) {
      case Done::kNothing:
        break;
      case Done::kCanMake:
        is_done = now.without_files.contains(call.object);
        break;
      case Done::kCanMakeWithFiles:
        is_done = now.with_files.contains(call.object);
        break;
      case Done::kOnlyBytes:
        is_done = now.without_files.contains(call.object);
        for (const auto &[name, bytes] : after) {
          if (name.starts_with("recipes/") &&
              name.ends_with(IdOf(call.object).Hex().substr(2))) {
            is_done = false;
          }
        }
        break;
      case Done::kAskedFor:
        is_done =
            now.asked_for.has_value() && now.asked_for->contains(call.object);
        break;
    }
    if (!is_done) {
      ADD_FAILURE() << call.name << " was done, and is not " << when
                    << "\nafter:\n"
                    << Text(after);
    }
  }

  // Runs the call on a store with `before`. Returns what it leaves.
  Files Run(const Files &before, const Call &call,
            std::vector<DiskChange> &changes,
            std::optional<size_t> fail_at = std::nullopt, int error = 0,
            bool *is_ok = nullptr, const std::set<std::string> &emptied = {}) {
    Write(before, emptied);
    // Of a run that was stopped before.
    for (std::string_view name : {"/new", "/new-note"}) {
      EXPECT_THAT(bedrock::WriteStringToFile(absl::StrCat(path_, name), "left"),
                  IsOk());
    }
    absl::StatusOr<std::unique_ptr<Store>> store = Open();
    if (!store.ok()) {
      ADD_FAILURE() << store.status();
      return before;
    }
    {
      DiskRecorder recorder(path_, fail_at, error);
      absl::Status status = call.run(**store);
      changes = recorder.changes();
      if (is_ok != nullptr) *is_ok = status.ok();
      if (fail_at.has_value()) EXPECT_FALSE(status.ok()) << call.name;
    }
    return FilesAfter(before, changes, changes.size());
  }

  // A program is stopped after `count` of the changes that `first` makes, so
  // that some of them may not be on the disk yet. Then `call` is run, and the
  // power fails at any time.
  void RunAfterAKill(const Files &before, const Call &first,
                     const std::vector<DiskChange> &changes, size_t count,
                     const Call &call) {
    int others = 0;
    ForEachCrash(before, changes, count, [&](const Files &) { ++others; });
    // With nothing left to be synced it is a state like any other.
    if (others == 1) return;
    Files live = FilesAfter(before, changes, count);
    std::vector<DiskChange> after;
    bool is_ok = false;
    std::vector<DiskChange> both(
        changes.begin(), changes.begin() + static_cast<std::ptrdiff_t>(count));
    // Those that the first call made or emptied are there too.
    std::set<std::string> directories;
    auto add = [&](std::string_view path) {
      for (size_t slash = path.find('/'); slash != std::string_view::npos;
           slash = path.find('/', slash + 1)) {
        directories.emplace(path.substr(0, slash));
      }
    };
    for (const auto &[file, bytes] : before) add(file);
    for (const DiskChange &change : both) {
      if (change.kind == DiskChange::Kind::kMakeDirectory) {
        add(absl::StrCat(change.path, "/"));
      }
    }
    Run(live, call, after, std::nullopt, 0, &is_ok, directories);
    both.insert(both.end(), after.begin(), after.end());
    // What was asked for until then, but for what was just forgotten: that may
    // be gone, though the disk still has its mark.
    const Files &kept = first.forgets.empty() ? before : live;
    Call together = call;
    together.asks |= first.asks;
    if (!call.asks) together.asked_for = first.asked_for;
    if (together.relies_on_files.empty()) {
      together.relies_on_files = first.relies_on_files;
    }
    together.frees |= first.frees;
    // What the objects that were asked for are made from may be another now.
    together.only_asked_for =
        call.frees && !first.frees && first.forgets.empty() && !first.asks;
    for (size_t i = count; i <= both.size(); ++i) {
      ForEachCrash(before, both, i, [&](const Files &files) {
        std::string when = absl::StrCat("after ", first.name, " was killed at ",
                                        count, ", at ", i);
        Check(kept, together, files, when);
        if (i != both.size()) return;
        EXPECT_TRUE(is_ok || !call.must_work) << call.name << " " << when;
        if (is_ok) CheckDone(call, files, when);
      });
    }
  }

  // Every way to stop the call on a store with `before`.
  // `later` are the calls that are made after a kill.
  Files RunAndStop(const Files &before, const Call &call,
                   const std::vector<Call> &later) {
    std::vector<DiskChange> changes;
    bool is_ok = false;
    Files after = Run(before, call, changes, std::nullopt, 0, &is_ok);
    for (size_t count = 1; count < changes.size(); ++count) {
      for (const Call &next : later) {
        RunAfterAKill(before, call, changes, count, next);
      }
    }
    Check(before, call, after, "done");
    for (size_t count = 0; count <= changes.size(); ++count) {
      ForEachCrash(before, changes, count, [&](const Files &files) {
        Check(before, call, files, absl::StrCat("stopped after ", count));
      });
    }
    // What it said was done is on the disk.
    ForEachCrash(before, changes, changes.size(), [&](const Files &files) {
      Check(after, {.name = "a power cut after " + call.name, .run = nullptr},
            files, "at the end");
      if (is_ok) CheckDone(call, files, "at the end");
    });
    for (size_t i = 0; i < changes.size(); ++i) {
      std::vector<DiskChange> done;
      Files left = Run(before, call, done, i, ENOSPC);
      Check(before, call, left, absl::StrCat("with an error at ", i));
    }
    return after;
  }

  void Add(const Files &files) {
    if (known_.insert(files).second) next_.push_back(files);
  }
  // Without `later` each call is only made to its end.
  void LiveAll(const std::vector<Call> &calls,
               const std::optional<std::vector<Call>> &later);

  std::set<Files> known_;
  std::deque<Files> next_;
  std::vector<std::string> objects_;
  std::string root_;
  std::string path_;
  std::string outside_;
  std::map<Files, Makes> makes_;
  std::set<std::tuple<Files, Files, std::string>> checked_;
  bool is_damaged_ = false;
  // What the manifest that is an object names.
  std::map<std::string, std::string> file_of_;
  uint64_t checks_ = 0;
};

// Breaks that this was seen to find, on 2026-12-27: a file or a name that is
// not synced, a proof that trusts a name which another program did not sync, no
// proof before the removal, the needs of a former form that are not kept, and a
// recipe that makes an object need a file outside.
//
// What a crash leaves is a state like any other, from which all goes on.
void StoreLifeTest::LiveAll(const std::vector<Call> &calls,
                            const std::optional<std::vector<Call>> &later) {
  Files empty;
  {
    ASSERT_THAT(Open(), IsOk());
    ASSERT_OK_AND_ASSIGN(empty["refold-store"],
                         bedrock::ReadFileToString(path_ + "/refold-store"));
  }
  Add(empty);
  while (!next_.empty() && !HasFailure()) {
    Files before = std::move(next_.front());
    next_.pop_front();
    for (const Call &call : calls) {
      std::vector<DiskChange> changes;
      Add(later.has_value() ? RunAndStop(before, call, *later)
                            : Run(before, call, changes));
    }
  }
}

// Three texts, each the beginning of the next. Free goes by the order of the
// ids, so each order of them has a turn.
class StoreLifeOrderTest : public StoreLifeTest,
                           public testing::WithParamInterface<int> {
 protected:
  void SetUp() override {
    StoreLifeTest::SetUp();
    std::vector<int> wanted = {0, 1, 2};
    for (int i = 0; i < GetParam(); ++i) absl::c_next_permutation(wanted);
    for (int i = 0; objects_.empty(); ++i) {
      std::string a = absl::StrCat(i, "a");
      std::vector<std::string> texts = {a, a + "b", a + "bc"};
      std::vector<int> order = {0, 1, 2};
      absl::c_sort(order, [&](int left, int right) {
        return IdOf(texts[static_cast<size_t>(left)]) <
               IdOf(texts[static_cast<size_t>(right)]);
      });
      if (order == wanted) objects_ = texts;
    }
  }
};

TEST_P(StoreLifeOrderTest, LosesNothingThatIsNeeded) {
  const std::string &a = objects_[0];
  const std::string &ab = objects_[1];
  const std::string &abc = objects_[2];
  LiveAll({Put(a), Locate(a), Put(ab), Put(abc), Commit(a, ab), Commit(ab, abc),
           Commit(a, abc), Restore(ab), Restore(abc), Undo(abc), Ask(abc),
           Forget(abc), Free()},
          {{Free()}});
  EXPECT_GT(known_.size(), 900);
}
INSTANTIATE_TEST_SUITE_P(All, StoreLifeOrderTest, testing::Range(0, 6));

// Any call may follow one that was killed, and what it says is done stays done.
TEST_F(StoreLifeTest, WhatIsDoneAfterAKillStays) {
  objects_ = {"a", "ab"};
  const std::vector<Call> kCalls = {Put("a"),
                                    Locate("a"),
                                    Put("ab"),
                                    Commit("a", "ab"),
                                    Restore("ab"),
                                    Ask("ab"),
                                    Ask("a"),
                                    Forget("ab"),
                                    Forget("a"),
                                    RemoveStored("ab"),
                                    Undo("ab", Done::kOnlyBytes),
                                    Free()};
  LiveAll(kCalls, kCalls);
  EXPECT_GT(known_.size(), 100);
}

// What an upgrade does, and undoing it.
TEST_F(StoreLifeTest, LosesNothingOfAnUpgrade) {
  objects_ = {"a", "ab"};
  const std::vector<Call> kCalls = {Put("a"),
                                    Put("ab"),
                                    Commit("a", "ab"),
                                    NoteTried("ab"),
                                    Ask("ab"),
                                    Undo("ab", Done::kOnlyBytes),
                                    KeepOnlyBytes("ab"),
                                    Forget("ab"),
                                    Free()};
  LiveAll(kCalls, kCalls);
  EXPECT_GT(known_.size(), 50);
}

// A root in and out of the deep archive. What a normal one needs stays fast to
// read, whatever is done and wherever it is stopped.
TEST_F(StoreLifeTest, LosesNothingOfTheDeepArchive) {
  objects_ = {"a", "ab", "abc"};
  const std::vector<Call> kCalls = {Put("a"),
                                    Put("ab"),
                                    Commit("a", "ab"),
                                    CommitDeep("a", "ab"),
                                    Commit("ab", "abc"),
                                    AskIn(Mode::kNormal, "ab"),
                                    AskIn(Mode::kDeep, "ab"),
                                    AskIn(Mode::kNormal, "abc"),
                                    RemoveStored("ab"),
                                    Undo("ab"),
                                    Forget("ab"),
                                    Free()};
  LiveAll(kCalls, {{Free()}});
  EXPECT_GT(known_.size(), 100);
}

// The same with a file outside, and where it leaves as its bytes.
TEST_F(StoreLifeTest, LosesNothingThatLeavesTheDeepArchive) {
  objects_ = {"a", "ab", "abc"};
  const std::vector<Call> kCalls = {Locate("a"),
                                    Put("ab"),
                                    Put("abc"),
                                    Commit("a", "abc"),
                                    CommitDeep("ab", "abc"),
                                    KeepOnlyBytes("abc"),
                                    AskIn(Mode::kNormal, "abc"),
                                    AskIn(Mode::kDeep, "abc"),
                                    Forget("abc"),
                                    Free()};
  LiveAll(kCalls, {{Free()}});
  EXPECT_GT(known_.size(), 100);
}

// Objects that are made from two, two files outside, and two recipes at once.
TEST_F(StoreLifeTest, LosesNothingOfTwoInputs) {
  objects_ = {"a", "b", "ab", "abc"};
  LiveAll({Locate("a"), Locate("b"), Put("a"), Put("ab"),
           CommitAll("make ab and abc", "abc",
                     {JoinOf({"a", "b"}), AppendTo("ab", "abc")}),
           RemoveStored("ab"), Ask("abc"), Forget("abc"), Free()},
          {{Free()}});
  EXPECT_GT(known_.size(), 50);
}

// A manifest needs the files that it names.
TEST_F(StoreLifeTest, LosesNoFileOfAManifest) {
  Tree tree;
  tree.info.file_systems.emplace_back();
  Inode directory;
  directory.mode = S_IFDIR;
  Inode file;
  file.mode = S_IFREG;
  file.size = 2;
  file.content = IdOf("ab");
  tree.nodes = {{.inode = directory, .entries = {{.name = "file", .inode = 2}}},
                {.inode = file, .entries = {}}};
  ASSERT_OK_AND_ASSIGN(std::string manifest, EncodeManifest(tree));
  objects_ = {"a", "ab", manifest};
  file_of_ = {{manifest, "ab"}};
  LiveAll({Put("a"), Put("ab"), Commit("a", "ab"), Put(manifest),
           Ask(manifest, /*is_manifest=*/true), Forget(manifest), Free()},
          {{Free()}});
  EXPECT_GT(known_.size(), 20);
}

// An object with more than one part has hashes beside it.
TEST_F(StoreLifeTest, LosesNoLargeObject) {
  std::string large(kPartBytes + 1, 'a');
  std::string larger = large + "b";
  objects_ = {large, larger};
  LiveAll({Put(large), Put(larger), Commit(large, larger), Restore(larger),
           Ask(larger), Free()},
          {{Free()}});
  EXPECT_GT(known_.size(), 20);
}

// Any one file of the store is damaged, and then each call is made.
TEST_F(StoreLifeTest, LosesNothingMoreOfADamagedStore) {
  objects_ = {"a", "ab", "abc"};
  const std::vector<Call> kCalls = {
      Put("a"),          Locate("a"),         Put("ab"),          Put("abc"),
      Commit("a", "ab"), Commit("ab", "abc"), Commit("a", "abc"), Restore("ab"),
      Restore("abc"),    Ask("abc"),          Forget("abc"),      Free()};
  LiveAll(kCalls, std::nullopt);
  std::set<Files> whole = known_;
  is_damaged_ = true;
  EXPECT_GT(whole.size(), 100);
  for (const Files &files : whole) {
    for (const auto &[path, bytes] : files) {
      if (path == "refold-store") continue;
      std::string flipped = bytes;
      flipped.back() ^= 1;
      for (const auto &other : std::vector<std::optional<std::string>>{
               flipped, bytes.substr(0, bytes.size() / 2), std::nullopt}) {
        Files damaged = files;
        damaged.erase(path);
        if (other.has_value()) damaged[path] = *other;
        // Without a file it may be a state like any other.
        if (whole.contains(damaged)) continue;
        for (const Call &call : kCalls) {
          if (call.frees) {
            RunAndStop(damaged, call, {});
            continue;
          }
          std::vector<DiskChange> changes;
          Check(damaged, call, Run(damaged, call, changes), "done");
        }
      }
      if (HasFailure()) return;
    }
  }
}

}  // namespace
}  // namespace refold

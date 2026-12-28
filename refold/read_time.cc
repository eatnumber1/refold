// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/read_time.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

using Reads = FormWork::Reads;

// The steps are some tenths more than what is counted. The nanoseconds follow
// from what testonly:time_forms took on the reference machine (2026-12-28).
// Other programs used both threads of each core then. Those do at most 1.3
// times the work of one alone, by Intel's own account, so a core that has
// nothing else to do takes 0.65 of the time. These are 0.7 of it.
constexpr std::array kFormWorks = {
    FormWork{.function = "join 1", .reads = Reads::kThrough},
    FormWork{.function = "slice 1", .reads = Reads::kThrough},
    FormWork{.function = "gather 1", .reads = Reads::kThrough},
    FormWork{.function = "gather 2", .reads = Reads::kThrough},
    FormWork{.function = "chd-image 1", .reads = Reads::kThrough, .map = 0},
    FormWork{.function = "subchannel 1", .reads = Reads::kThrough, .map = 0},
    FormWork{.function = "gamecube-disc 1", .reads = Reads::kThrough, .map = 0},
    FormWork{.function = "cd-image 1", .reads = Reads::kThrough, .map = 0},
    FormWork{.function = "gcz 1",
             .reads = Reads::kTriedParts,
             .map = 1,
             .steps_per_contents = 35,
             .steps_more = 1e6,
             .nanoseconds = 1.9},
    FormWork{.function = "unxz 1",
             .reads = Reads::kParts,
             .steps_per_packed = 7,
             .steps_more = 1e5,
             .nanoseconds = 3.1},
    FormWork{.function = "unpack 1",
             .reads = Reads::kAll,
             .steps_per_packed = 100,
             .nanoseconds = 2.4},
    FormWork{.function = "unpack 2",
             .reads = Reads::kAll,
             .steps_more = 1e9,
             .nanoseconds = 2.4},
    FormWork{.function = "unrar 1",
             .reads = Reads::kAll,
             .steps_per_packed = 100,
             .nanoseconds = 1.6},
    FormWork{.function = "unrar 2",
             .reads = Reads::kAll,
             .steps_per_packed = 100,
             .nanoseconds = 1.6},
    FormWork{.function = "unrar 3",
             .reads = Reads::kAll,
             .steps_more = 1.3e9,
             .nanoseconds = 1.6},
    FormWork{.function = "unrar4 1",
             .reads = Reads::kAll,
             .steps_per_packed = 200,
             .nanoseconds = 2.0},
    FormWork{.function = "unrar4 2",
             .reads = Reads::kAll,
             .steps_more = 2.6e9,
             .nanoseconds = 2.0},
    FormWork{.function = "deflate-pack 2",
             .window = uint64_t{1} << 15,
             .steps_per_packed = 1400,
             .steps_per_contents = 5,
             .steps_more = 1e5,
             .nanoseconds = 1.5},
    FormWork{.function = "rar4-pack 3",
             .window = uint64_t{1} << 22,
             // Where the contents repeat, the search for matches compares long
             // ones, in many quick steps. Usually there are a third as many,
             // but slower ones.
             .steps_per_contents = 400,
             .steps_per_contents_alone = 630,
             .steps_more = 1e7,
             .nanoseconds = 2.3},
    FormWork{.function = "h264-pack 3",
             .steps_per_packed = 230,
             .steps_per_record = 500,
             .steps_more = 5e4,
             .nanoseconds = 4.9,
             .plays = true},
    FormWork{.function = "h264-fast-pack 1",
             .steps_per_packed = 60,
             .steps_per_record = 100,
             .steps_more = 5e4,
             .nanoseconds = 5,
             .plays = true},
    FormWork{.function = "h265-pack 2",
             .steps_per_packed = 580,
             .steps_per_record = 230,
             .steps_more = 5e4,
             .nanoseconds = 6.2,
             .plays = true},
    FormWork{.function = "h265-fast-pack 1",
             .steps_per_packed = 100,
             .steps_per_record = 60,
             .steps_more = 5e4,
             .nanoseconds = 6,
             .plays = true},
    FormWork{.function = "jpeg-pack 2",
             .steps_per_packed = 420,
             .steps_per_record = 640,
             .steps_more = 5e4,
             .nanoseconds = 6.9},
    FormWork{.function = "jpeg-pack 3",
             .steps_per_packed = 100,
             .steps_per_record = 150,
             .steps_more = 5e4,
             .nanoseconds = 4.8},
    FormWork{.function = "jpeg-scans 1",
             .steps_per_packed = 80,
             .steps_per_contents = 80,
             .steps_more = 1e5,
             .nanoseconds = 3.2},
    FormWork{.function = "sensor-picture 2",
             .steps_per_packed = 7,
             .steps_per_record = 29,
             .steps_more = 2e5,
             .nanoseconds = 5.2},
    FormWork{.function = "lens-picture 2",
             .steps_per_packed = 7,
             .steps_per_record = 36,
             .steps_more = 2e5,
             .nanoseconds = 9.3},
    FormWork{.function = "lossless-tiles 2",
             .steps_per_contents = 7,
             .steps_more = 1e4,
             .nanoseconds = 2.0},
    FormWork{.function = "transport-stream 2",
             .reads = Reads::kTriedParts,
             .map = 2,
             .steps_per_packed = 4,
             .steps_more = 2e4,
             .nanoseconds = 1.9},
    FormWork{.function = "program-stream 2",
             .reads = Reads::kTriedParts,
             .map = 2,
             .steps_per_packed = 11,
             .steps_more = 2e4,
             .nanoseconds = 1.8},
    FormWork{.function = "sound 2",
             .steps_per_packed = 640,
             .steps_more = 1e5,
             .nanoseconds = 3.0,
             .plays = true},
    FormWork{.function = "adpcm 2",
             .steps_per_packed = 980,
             .steps_more = 1e5,
             .nanoseconds = 3.9,
             .plays = true},
    FormWork{.function = "adx 2",
             .steps_per_packed = 1370,
             .steps_more = 1e5,
             .nanoseconds = 3.5,
             .plays = true},
};

// Notes what is read of an input.
class NotedBytes : public Bytes {
 public:
  struct Noted {
    uint64_t begin = 0;
    uint64_t end = 0;
  };

  // Null `bytes` are zeros, `size` of them.
  NotedBytes(const Bytes *absl_nullable bytes, uint64_t size)
      : bytes_(bytes), size_(size) {}

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    if (!out.empty()) {
      noted_.push_back({.begin = offset, .end = offset + out.size()});
    }
    if (bytes_ != nullptr) return bytes_->ReadAt(offset, out);
    std::ranges::fill(out, 0);
    return absl::OkStatus();
  }

  std::vector<Noted> Take() const { return std::exchange(noted_, {}); }

 private:
  const Bytes *absl_nullable bytes_;
  uint64_t size_;
  mutable std::vector<Noted> noted_;
};

}  // namespace

std::span<const FormWork> FormWorks() { return kFormWorks; }

// An object, and what is needed to say how its parts are made. Stored as it is,
// it has no work.
struct ReadTimes::Opened {
  HowMade how;
  const FormWork *absl_nullable work = nullptr;
  // Its inputs. Null for kAll.
  std::vector<std::unique_ptr<NotedBytes>> noted;
  // Of kThrough, kParts and kTriedParts.
  std::unique_ptr<const Bytes> object;
  // Of kChunks.
  std::unique_ptr<const ChunkTable> table;
  // Of what has no table: where each begins, and where the last ends.
  std::vector<uint64_t> places;
  // What is read once, before any part.
  Needs opening;
  // Of each part, once it is known.
  absl::flat_hash_map<uint64_t, Needs> needs;

  uint64_t parts() const {
    if (table != nullptr) return table->count();
    return how.bytes->size() == 0 ? 0 : places.size() - 1;
  }
};

// One read, by a reader that has nothing of it yet. Each part is made once, and
// is begun as soon as the call before it is over.
class ReadTimes::Reader {
 public:
  // What an object that was not taken out takes of it.
  struct Share {
    ObjectId id;
    double work = 0;
    // Of the part that takes the most.
    double longest = 0;
    bool plays = false;
    // 0 if it is made of what takes no work, or one more than what it is made
    // of.
    size_t height = 0;
  };

  // Those in `without` take no time.
  Reader(ReadTimes &times, const absl::flat_hash_set<ObjectId> &without)
      : times_(times), without_(without) {}

  absl::Status Read(std::span<const Call> calls) {
    ASSIGN_OR_RETURN(Done done, Finish(calls, {}));
    end_ = done.at;
    return absl::OkStatus();
  }

  double seconds() const {
    // With enough cores it takes until `end_`. With fewer, no order in which
    // they take what is ready is slower than this (Graham, 1969).
    return end_ + (work_ - end_) / static_cast<double>(times_.limits_.cores);
  }
  bool IsTooSlow() const { return IsTooSlow(seconds(), plays_); }
  bool IsTooSlow(double seconds, bool plays) const {
    return seconds >
           (plays ? times_.limits_.playing_seconds : times_.limits_.seconds);
  }
  std::vector<Share> Shares() const {
    std::vector<Share> shares;
    for (const auto &[id, share] : shares_) shares.push_back(share);
    return shares;
  }

 private:
  struct Done {
    double at = 0;
    // As Share::height, of what was made.
    size_t height = 0;
  };

  absl::StatusOr<Done> Finish(std::span<const Call> calls, Done start) {
    Done all = start;
    for (const Call &call : calls) {
      if (without_.contains(call.id)) continue;
      Done last = all;
      // What is large is waited for before the next are begun.
      double begin = all.at;
      for (uint64_t index = call.begin; index < call.end; ++index) {
        ASSIGN_OR_RETURN(const Needs *needs, times_.NeedsOf(call.id, index));
        if (needs->is_alone) begin = last.at;
        ASSIGN_OR_RETURN(Done one, FinishPart(call.id, index, *needs, begin));
        if (needs->is_alone) begin = one.at;
        last = {.at = std::max(last.at, one.at),
                .height = std::max(last.height, one.height)};
      }
      all = last;
    }
    return all;
  }

  absl::StatusOr<Done> FinishPart(const ObjectId &id, uint64_t index,
                                  const Needs &needs, double start) {
    auto known = done_.find({id, index});
    if (known != done_.end()) {
      return Done{.at = std::max(start, known->second.at),
                  .height = known->second.height};
    }
    ASSIGN_OR_RETURN(Done done, Finish(needs.calls, {.at = start}));
    if (index != kOpening) {
      done.at += needs.seconds;
      work_ += needs.seconds;
      plays_ = plays_ || needs.plays;
      Share &share = shares_[id];
      share.id = id;
      share.work += needs.seconds;
      share.longest = std::max(share.longest, needs.seconds);
      share.plays = needs.plays;
      share.height = std::max(share.height, done.height);
      ++done.height;
    }
    done_.emplace(std::pair(id, index), done);
    return done;
  }

  ReadTimes &times_;
  const absl::flat_hash_set<ObjectId> &without_;
  double end_ = 0;
  double work_ = 0;
  bool plays_ = false;
  absl::flat_hash_map<std::pair<ObjectId, uint64_t>, Done> done_;
  absl::flat_hash_map<ObjectId, Share> shares_;
};

ReadTimes::ReadTimes(Finder find, const ReadLimits &limits,
                     std::span<const FormWork> works)
    : find_(find), limits_(limits), works_(works) {}
ReadTimes::~ReadTimes() = default;

absl::StatusOr<const FormWork *absl_nonnull> ReadTimes::WorkOf(
    const Function &function) const {
  std::string name = absl::StrCat(function.name(), " ", function.version());
  for (const FormWork &work : works_) {
    if (work.function == name) return &work;
  }
  return absl::UnimplementedError(
      absl::StrCat("It is not known how long this takes: ", name));
}

absl::StatusOr<ReadTimes::Opened *absl_nonnull> ReadTimes::Open(
    const ObjectId &id) {
  auto known = opened_.find(id);
  if (known != opened_.end()) return known->second.get();
  ASSIGN_OR_RETURN(HowMade how, find_(id));
  // What is of the deep archive may take any time.
  if (how.function != nullptr && how.function->is_deep()) {
    how.function = nullptr;
  }
  auto opened = std::make_unique<Opened>();
  opened->how = how;
  if (how.function != nullptr) RETURN_IF_ERROR(OpenFunction(*opened));
  return opened_.emplace(id, std::move(opened)).first->second.get();
}

absl::Status ReadTimes::OpenFunction(Opened &opened) {
  const HowMade &how = opened.how;
  ASSIGN_OR_RETURN(opened.work, WorkOf(*how.function));
  const Reads kReads = opened.work->reads;
  if (kReads == Reads::kAll) {
    opened.places = {0, how.bytes->size()};
    return absl::OkStatus();
  }
  std::vector<const Bytes *absl_nonnull> inputs;
  for (size_t i = 0; i < how.inputs.size(); ++i) {
    ASSIGN_OR_RETURN(HowMade input, find_(how.inputs[i]));
    // What only moves the bytes of the others does the same with zeros.
    bool is_real = kReads == Reads::kChunks || kReads == Reads::kParts ||
                   std::cmp_equal(i, opened.work->map);
    opened.noted.push_back(std::make_unique<NotedBytes>(
        is_real ? input.bytes : nullptr, input.bytes->size()));
    inputs.push_back(opened.noted.back().get());
  }
  if (kReads == Reads::kChunks) {
    if (inputs.empty()) {
      return absl::InvalidArgumentError("Chunks without a record");
    }
    ASSIGN_OR_RETURN(
        opened.table,
        ChunkTable::Open(inputs.size() > 1 ? inputs.front() : nullptr,
                         *inputs.back()));
  } else {
    ASSIGN_OR_RETURN(opened.object, how.function->Open(how.parameters, inputs));
  }
  RETURN_IF_ERROR(CollectNoted(opened, opened.opening.calls).status());
  if (kReads == Reads::kParts || kReads == Reads::kTriedParts) {
    opened.places = {0};
    while (opened.places.back() < how.bytes->size()) {
      constexpr size_t kAtOnce = 4096;
      ASSIGN_OR_RETURN(std::vector<uint64_t> next,
                       opened.object->PartsFrom(opened.places.back(), kAtOnce));
      if (next.size() < 2) {
        return absl::InternalError("An object has no parts");
      }
      opened.places.insert(opened.places.end(), next.begin() + 1, next.end());
    }
    for (const auto &one : opened.noted) one->Take();
  }
  return absl::OkStatus();
}

absl::StatusOr<ReadTimes::Part> ReadTimes::PartOf(const Opened &opened,
                                                  uint64_t index) const {
  if (opened.table == nullptr) {
    Part part;
    part.out = {.begin = opened.places.at(index),
                .end = opened.places.at(index + 1)};
    return part;
  }
  ASSIGN_OR_RETURN(Chunk chunk, opened.table->ChunkAt(index));
  return Part{.out = {.begin = chunk.packed_offset,
                      .end = chunk.packed_offset + chunk.packed_size},
              .contents = {.begin = chunk.contents_offset,
                           .end = chunk.contents_offset + chunk.contents_size},
              .record = {.begin = chunk.record_offset,
                         .end = chunk.record_offset + chunk.record_size}};
}

absl::Status ReadTimes::CollectChecked(const ObjectId &id, Range range,
                                       std::vector<Call> &calls) {
  // As refold/checked_bytes.h: the whole parts are read at once, and those that
  // are needed only in part before and after them.
  ASSIGN_OR_RETURN(Opened * opened, Open(id));
  uint64_t size = opened->how.bytes->size();
  auto down = [](uint64_t at) { return at - at % kPartBytes; };
  auto up = [&](uint64_t at) { return down(at + kPartBytes - 1); };
  Range whole = {.begin = up(range.begin),
                 .end = range.end >= size ? size : down(range.end)};
  if (range.begin < whole.begin) {
    RETURN_IF_ERROR(
        Collect(id, {.begin = down(range.begin), .end = whole.begin}, calls));
  }
  if (whole.begin < whole.end) RETURN_IF_ERROR(Collect(id, whole, calls));
  if (whole.end < range.end && whole.end >= whole.begin) {
    RETURN_IF_ERROR(
        Collect(id, {.begin = whole.end, .end = up(range.end)}, calls));
  }
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> ReadTimes::CollectNoted(const Opened &opened,
                                                 std::vector<Call> &calls) {
  uint64_t bytes = 0;
  for (size_t i = 0; i < opened.noted.size(); ++i) {
    for (const NotedBytes::Noted &noted : opened.noted[i]->Take()) {
      bytes += noted.end - noted.begin;
      RETURN_IF_ERROR(CollectChecked(opened.how.inputs[i],
                                     {.begin = noted.begin, .end = noted.end},
                                     calls));
    }
  }
  return bytes;
}

absl::Status ReadTimes::Collect(const ObjectId &id, Range range,
                                std::vector<Call> &calls) {
  ASSIGN_OR_RETURN(Opened * opened, Open(id));
  range.end = std::min(range.end, opened->how.bytes->size());
  if (opened->work == nullptr || range.begin >= range.end) {
    return absl::OkStatus();
  }
  auto add = [&](const Call &call) {
    // Many small reads after another are of the same parts.
    if (calls.empty() || calls.back() != call) calls.push_back(call);
  };
  if (!opened->opening.calls.empty()) add({id, kOpening, kOpening + 1});
  if (opened->work->reads != Reads::kThrough) {
    Call call = {.id = id};
    if (opened->table != nullptr) {
      ASSIGN_OR_RETURN(call.begin, opened->table->Find(range.begin));
    } else {
      call.begin = static_cast<uint64_t>(
          std::ranges::upper_bound(opened->places, range.begin) -
          opened->places.begin() - 1);
    }
    for (call.end = call.begin; call.end < opened->parts(); ++call.end) {
      ASSIGN_OR_RETURN(Part part, PartOf(*opened, call.end));
      if (part.out.begin >= range.end) break;
    }
    // What says where the chunks are is behind the records, where the table was
    // opened.
    for (const auto &one : opened->noted) one->Take();
    add(call);
    return absl::OkStatus();
  }
  // As much as a function in a process of its own is asked for at once.
  constexpr uint64_t kAtOnce = uint64_t{16} << 20;
  std::vector<uint8_t> room;
  for (uint64_t at = range.begin; at < range.end;) {
    room.resize(static_cast<size_t>(std::min(kAtOnce, range.end - at)));
    // It may be an error where zeros are not what belongs there. What was read
    // is known all the same.
    opened->object->ReadAt(at, room).IgnoreError();
    at += room.size();
    RETURN_IF_ERROR(CollectNoted(*opened, calls).status());
  }
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> ReadTimes::CollectNeeds(const Opened &opened,
                                                 const Part &part,
                                                 std::vector<Call> &calls) {
  switch (opened.work->reads) {
    case Reads::kThrough:
      return 0;
    case Reads::kParts:
      // They are read of what is stored as it is.
      return 0;
    case Reads::kTriedParts: {
      std::array<uint8_t, 1> room{};
      // As in Collect.
      opened.object->ReadAt(part.out.begin, room).IgnoreError();
      return CollectNoted(opened, calls);
    }
    case Reads::kAll:
      for (const ObjectId &input : opened.how.inputs) {
        std::vector<Call> whole;
        RETURN_IF_ERROR(Collect(
            input, {.end = std::numeric_limits<uint64_t>::max()}, whole));
        // It is read from front to back, a little at a time.
        for (const Call &call : whole) {
          for (uint64_t i = call.begin; i < call.end; ++i) {
            calls.push_back({call.id, i, i + 1});
          }
        }
      }
      return 0;
    case Reads::kChunks:
      break;
  }
  RETURN_IF_ERROR(CollectChecked(opened.how.inputs.back(), part.record, calls));
  uint64_t bytes = part.contents.end - part.contents.begin;
  if (bytes == 0) return 0;
  uint64_t window = std::min(part.contents.begin, opened.work->window);
  RETURN_IF_ERROR(CollectChecked(
      opened.how.inputs.front(),
      {.begin = part.contents.begin - window, .end = part.contents.end},
      calls));
  return bytes;
}

absl::StatusOr<const ReadTimes::Needs *absl_nonnull> ReadTimes::NeedsOf(
    const ObjectId &id, uint64_t index) {
  ASSIGN_OR_RETURN(Opened * opened, Open(id));
  if (index == kOpening) return &opened->opening;
  auto known = opened->needs.find(index);
  if (known != opened->needs.end()) return &known->second;
  ASSIGN_OR_RETURN(Part part, PartOf(*opened, index));
  for (const auto &one : opened->noted) one->Take();
  const FormWork &form = *opened->work;
  // More than this is made by whoever reads it (refold/read_ahead.h).
  constexpr uint64_t kMostTogether = uint64_t{16} << 20;
  uint64_t size = part.out.end - part.out.begin;
  Needs needs = {.plays = form.plays, .is_alone = size > kMostTogether};
  ASSIGN_OR_RETURN(uint64_t contents, CollectNeeds(*opened, part, needs.calls));
  uint64_t record = part.record.end - part.record.begin;
  bool is_alone = form.steps_per_contents_alone > 0 && record < size / 100;
  double steps =
      form.steps_more + form.steps_per_packed * static_cast<double>(size) +
      (is_alone ? form.steps_per_contents_alone : form.steps_per_contents) *
          static_cast<double>(contents) +
      form.steps_per_record * static_cast<double>(record);
  needs.seconds =
      steps * form.nanoseconds * 1e-9 * TimesOf(limits_, form.function);
  return &opened->needs.emplace(index, std::move(needs)).first->second;
}

absl::Status ReadTimes::ForEachRead(
    const ObjectId &id,
    absl::FunctionRef<absl::Status(std::span<const Call>)> use) {
  ASSIGN_OR_RETURN(Opened * opened, Open(id));
  if (opened->work == nullptr) return absl::OkStatus();
  std::vector<Call> last;
  for (uint64_t at = 0; at < opened->how.bytes->size(); at += kPartBytes) {
    std::vector<Call> calls;
    RETURN_IF_ERROR(Collect(id, {.begin = at, .end = at + kPartBytes}, calls));
    if (calls == last) continue;
    RETURN_IF_ERROR(use(calls));
    last = std::move(calls);
  }
  return absl::OkStatus();
}

absl::StatusOr<double> ReadTimes::Slowest(const ObjectId &id) {
  double slowest = 0;
  RETURN_IF_ERROR(
      ForEachRead(id, [&](std::span<const Call> read) -> absl::Status {
        absl::flat_hash_set<ObjectId> none;
        Reader reader(*this, none);
        RETURN_IF_ERROR(reader.Read(read));
        slowest = std::max(slowest, reader.seconds());
        return absl::OkStatus();
      }));
  return slowest;
}

absl::Status ReadTimes::Blame(std::span<const Call> read,
                              absl::flat_hash_set<ObjectId> &named) {
  std::vector<Reader::Share> shares;
  while (true) {
    Reader reader(*this, named);
    RETURN_IF_ERROR(reader.Read(read));
    if (!reader.IsTooSlow()) return absl::OkStatus();
    shares = reader.Shares();
    size_t before = named.size();
    for (const Reader::Share &one : shares) {
      if (reader.IsTooSlow(one.longest, one.plays)) named.insert(one.id);
    }
    if (named.size() == before) break;
  }
  std::ranges::sort(shares, [](const Reader::Share &a, const Reader::Share &b) {
    return std::tuple(a.height, -a.work, a.id) <
           std::tuple(b.height, -b.work, b.id);
  });
  // So many of the first are enough, as nothing takes time without all. More
  // of them never make it slower.
  size_t too_few = 0;
  size_t enough = shares.size();
  while (enough - too_few > 1) {
    size_t count = std::midpoint(too_few, enough);
    absl::flat_hash_set<ObjectId> without = named;
    for (size_t i = 0; i < count; ++i) without.insert(shares[i].id);
    Reader reader(*this, without);
    RETURN_IF_ERROR(reader.Read(read));
    (reader.IsTooSlow() ? too_few : enough) = count;
  }
  for (size_t i = 0; i < enough; ++i) named.insert(shares[i].id);
  return absl::OkStatus();
}

absl::StatusOr<absl::flat_hash_set<ObjectId>> ReadTimes::TooSlow(
    const ObjectId &id) {
  absl::flat_hash_set<ObjectId> named;
  RETURN_IF_ERROR(ForEachRead(
      id, [&](std::span<const Call> read) { return Blame(read, named); }));
  return named;
}

}  // namespace refold

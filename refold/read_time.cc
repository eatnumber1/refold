// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/read_time.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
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
#include "refold/core/encoding.h"
#include "refold/core/hash_tree.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/form_works.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scans.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

using Reads = FormWork::Reads;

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
  struct MadePart {
    // When it was asked for.
    double start = 0;
    Done done;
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
    auto [known, is_new] = made_.try_emplace(std::pair(id, index));
    if (!is_new && known->second.start <= start) {
      return Done{.at = std::max(start, known->second.done.at),
                  .height = known->second.done.height};
    }
    // Another that is made at the same time asks for it sooner, so it is begun
    // sooner. Its work is still done once.
    ASSIGN_OR_RETURN(Done done, Finish(needs.calls, {.at = start}));
    if (index != kOpening) {
      done.at += needs.seconds;
      if (is_new) work_ += needs.seconds;
      plays_ = plays_ || needs.plays;
      Share &share = shares_[id];
      share.id = id;
      if (is_new) share.work += needs.seconds;
      share.longest = std::max(share.longest, needs.seconds);
      share.plays = needs.plays;
      share.height = std::max(share.height, done.height);
      ++done.height;
    }
    made_[{id, index}] = {.start = start, .done = done};
    return done;
  }

  ReadTimes &times_;
  const absl::flat_hash_set<ObjectId> &without_;
  double end_ = 0;
  double work_ = 0;
  bool plays_ = false;
  absl::flat_hash_map<std::pair<ObjectId, uint64_t>, MadePart> made_;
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

absl::StatusOr<uint64_t> ReadTimes::NumberInRecord(const Opened &opened,
                                                   const Part &part,
                                                   uint64_t offset,
                                                   size_t before) {
  // What AppendShortNumber writes at most.
  constexpr size_t kMostBytes = 10;
  uint64_t begin = std::min(part.record.end, part.record.begin + offset);
  std::vector<uint8_t> there(static_cast<size_t>(
      std::min<uint64_t>(kMostBytes * (before + 1), part.record.end - begin)));
  const NotedBytes &record = *opened.noted.back();
  RETURN_IF_ERROR(record.ReadAt(begin, there));
  // It is read with the rest of the chunk.
  record.Take();
  std::string text(there.begin(), there.end());
  Decoder decoder = {.left = text};
  for (size_t i = 0; i < before; ++i) decoder.ShortNumber();
  return decoder.ShortNumber();
}

absl::StatusOr<double> ReadTimes::JpegStepsOf(const Opened &opened,
                                              const Part &part) {
  const FormWork &form = *opened.work;
  if (part.record.begin == part.record.end) return 0;
  // What is read here is read with the rest of the chunk.
  auto read = [](const NotedBytes &input,
                 Range range) -> absl::StatusOr<std::vector<uint8_t>> {
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadPart(input, range.begin,
                              static_cast<size_t>(range.end - range.begin)));
    input.Take();
    return bytes;
  };
  if (form.steps_per_scan_block > 0) {
    ASSIGN_OR_RETURN(std::vector<uint8_t> record,
                     read(*opened.noted.back(), part.record));
    ASSIGN_OR_RETURN(JpegScansWork work, WorkOfJpegScans(std::string(
                                             record.begin(), record.end())));
    return (form.steps_per_scan_block * static_cast<double>(work.blocks)) +
           (form.steps_per_scan_number * static_cast<double>(work.numbers));
  }
  // The numbers of the first row, of rows and of numbers in these.
  ASSIGN_OR_RETURN(uint64_t rows, NumberInRecord(opened, part, 0, 1));
  ASSIGN_OR_RETURN(uint64_t numbers, NumberInRecord(opened, part, 0, 2));
  ASSIGN_OR_RETURN(std::vector<uint8_t> headers,
                   read(*opened.noted.front(), part.contents));
  std::optional<JpegScan> scan = ReadJpegHeaders(headers);
  if (!scan.has_value()) {
    return bedrock::DataLossErrorBuilder() << "A damaged JPEG picture";
  }
  uint64_t blocks =
      rows * scan->layout.mcus_across * scan->layout.BlocksInMcu();
  return (form.steps_per_block * static_cast<double>(blocks)) +
         (form.steps_per_number * static_cast<double>(numbers));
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
  uint64_t window = opened.work->window;
  if (opened.work->has_window_in_record) {
    ASSIGN_OR_RETURN(uint64_t said, NumberInRecord(opened, part, 0, 0));
    window = std::min(window, said);
  }
  window = std::min(window, part.contents.begin);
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
  uint64_t searched = 0;
  if (form.searched_at.has_value()) {
    ASSIGN_OR_RETURN(searched,
                     NumberInRecord(*opened, part, *form.searched_at, 0));
  }
  double of_jpeg = 0;
  if (form.steps_per_block > 0 || form.steps_per_scan_block > 0) {
    ASSIGN_OR_RETURN(of_jpeg, JpegStepsOf(*opened, part));
  }
  double steps =
      form.steps_more + form.steps_per_packed * static_cast<double>(size) +
      (is_alone ? form.steps_per_contents_alone : form.steps_per_contents) *
          static_cast<double>(contents) +
      form.steps_per_record * static_cast<double>(record) +
      (form.steps_per_searched * static_cast<double>(searched)) + of_jpeg;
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

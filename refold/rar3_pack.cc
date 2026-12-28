// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_pack.h"

#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/rar3_chunk_coder.h"
#include "refold/rar3_chunk_head.h"
#include "refold/rar3_chunks.h"
#include "refold/rar3_decoder.h"
#include "refold/rar3_format.h"
#include "refold/rar3_raw.h"
#include "refold/rar3_steps.h"
#include "refold/rar3_writer.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

using Built = Rar3ChunkBuilder::Built;

// The record of a chunk is its head (rar3_chunk_head.h) and what
// EncodeRar3Chunk makes. There is none of all chunks together, as it would grow
// with them.

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of what RAR 3 or 4 packed");
}

// How many bytes before a chunk it is stored with if it does not stand alone:
// as many as a match may reach. `solid_begin` is where the last file began that
// is not solid.
size_t WindowOf(uint64_t offset, uint64_t solid_begin) {
  return static_cast<size_t>(
      std::min<uint64_t>(kRar3Window, offset - solid_begin));
}

// The end of a stream of bytes, as much of it as somebody still needs.
class Tail {
 public:
  explicit Tail(uint64_t begin) : begin_(begin) {}

  uint64_t end() const { return begin_ + bytes_.size(); }
  void Add(uint8_t byte) { bytes_.push_back(byte); }
  void Add(std::span<const uint8_t> bytes) {
    bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  }
  std::span<const uint8_t> From(uint64_t offset) const {
    return std::span(bytes_).subspan(offset - begin_);
  }
  // Nobody needs what is before `offset`.
  void DropBefore(uint64_t offset) {
    // Less is not worth moving the rest.
    constexpr uint64_t kLeast = uint64_t{8} << 20;
    if (offset < begin_ + kLeast) return;
    bytes_.erase(bytes_.begin(),
                 bytes_.begin() + static_cast<ptrdiff_t>(offset - begin_));
    begin_ = offset;
  }

 private:
  uint64_t begin_;
  std::vector<uint8_t> bytes_;
};

// Tells a builder of chunks what it hears, and keeps what was packed.
class Recorder final : public Rar3Listener {
 public:
  struct Call {
    uint64_t place = 0;
    std::vector<uint8_t> bytes;
  };

  // The files are those from `begin` on.
  Recorder(const Rar3ChunkLimits &limits, uint64_t begin)
      : solid_begin_(begin), builder_(limits), raw_(begin) {}

  Rar3ChunkBuilder &builder() { return builder_; }
  Tail &raw() { return raw_; }
  std::vector<Call> &calls() { return calls_; }

  void OnLzBlock(const Rar3LzHeader &header) override {
    builder_.OnLzBlock(header);
  }
  void OnPpmdBlock(const Rar3PpmdHeader &header) override {
    builder_.OnPpmdBlock(header);
  }
  void OnFilter(std::span<const uint8_t> call) override {
    builder_.OnFilter(call);
    calls_.push_back(
        {.place = raw_.end(), .bytes = {call.begin(), call.end()}});
  }
  void OnStep(const Rar3Step &step) override {
    builder_.OnStep(step);
    if (step.kind == Rar3Step::Kind::kLiteral ||
        step.kind == Rar3Step::Kind::kPpmdLiteral) {
      raw_.Add(step.value);
      return;
    }
    // The builder refuses a step that reaches farther.
    bool is_there = step.distance != 0 &&
                    step.distance <= WindowOf(raw_.end(), solid_begin_);
    for (uint32_t i = 0; i < step.length; ++i) {
      raw_.Add(is_there ? raw_.From(raw_.end() - step.distance)[0]
                        : uint8_t{0});
    }
  }

 private:
  const uint64_t solid_begin_;
  Rar3ChunkBuilder builder_;
  Tail raw_;
  std::vector<Call> calls_;
};

}  // namespace

// Files on their way into the record, of which nothing was added yet.
class Rar3PackWriter::Run {
 public:
  Run(const Rar3ChunkLimits &limits, const bedrock::FileDescriptor &contents,
      uint64_t begin)
      : begin_(begin),
        contents_file_(contents),
        contents_(begin),
        checked_(begin),
        chunk_begin_(begin),
        recorder_(limits, begin) {}

  // Unpacks the next file. After an error the run is of no more use.
  absl::Status Add(const Rar3PackedFile &file,
                   absl::FunctionRef<bool(uint64_t)> take_unpacked);
  // After the last file.
  absl::Status Finish();
  // After an error, how many files there are before the first that it is of.
  size_t good() const { return good_; }

  // What Finish has left to be added.
  struct Stored {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint64_t packed_offset = 0;
    size_t packed_size = 0;
    Rar3ChunkHead head = {};
    bool goes_on = false;
    bool has_symbols = false;
    std::string coded;
  };
  std::vector<Stored> &stored() { return stored_; }
  // The last chunk, which is not in stored(). Once Finish succeeded there is
  // one, as no file is packed to nothing.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  Waiting &last() { return *last_; }
  uint64_t end() const { return contents_.end(); }
  // Puts what filters and patches there are for a chunk into its head.
  void Complete(uint64_t offset, uint64_t size, Rar3ChunkHead &head) const;

 private:
  // Takes what the builder has done.
  absl::Status TakeChunks();
  // Compares the contents with what they were packed as.
  absl::Status Check();
  // The error for packed bytes that would not be made again from `place` on.
  absl::Status OtherFrom(uint64_t place);

  const uint64_t begin_;
  const bedrock::FileDescriptor &contents_file_;
  Tail contents_;
  // Up to where patches_ has all that there is.
  uint64_t checked_;
  Rar3FilterGroups groups_;
  size_t next_group_ = 0;
  size_t next_call_ = 0;
  std::vector<Rar3Patch> patches_;

  // Of the packed files, those that chunks were compared with.
  std::vector<const Bytes *absl_nonnull> packed_;
  uint64_t packed_place_ = 0;
  size_t good_ = 0;
  uint64_t chunk_begin_;
  std::optional<Waiting> last_;
  uint64_t last_packed_ = 0;
  std::vector<Stored> stored_;

  Recorder recorder_;
  Rar3Decoder decoder_;
};

namespace {

absl::Status WriteAt(const bedrock::FileDescriptor &file, uint64_t offset,
                     std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, bytes.data(), bytes.size(),
                                               static_cast<off_t>(offset)));
    offset += count;
    bytes = bytes.subspan(count);
  }
  return absl::OkStatus();
}

absl::Status NoWay() {
  return absl::UnimplementedError(
      "A file has choices that refold has no way to store");
}

// Adds a chunk that begins with a file that is not solid to the one before it.
// False if they would be too large together.
bool JoinChunks(Built &to, Built &from, const Rar3ChunkLimits &limits) {
  Rar3Chunk &chunk = to.chunk;
  // The contents may be slow to make, if they are sound or video.
  size_t most_size =
      to.is_alone && from.is_alone ? limits.alone_size : limits.usual_size;
  if (to.size + from.size > most_size ||
      to.packed.size() + from.packed.size() > limits.most_packed ||
      chunk.events.size() + from.chunk.events.size() > kRar3MostEvents ||
      chunk.lz_headers.size() + from.chunk.lz_headers.size() >
          kRar3MostLzBlocks) {
    return false;
  }
  auto append = [](auto &list, auto &more) {
    list.insert(list.end(), std::make_move_iterator(more.begin()),
                std::make_move_iterator(more.end()));
  };
  // The stop.
  chunk.events.pop_back();
  append(chunk.events, from.chunk.events);
  append(chunk.steps, from.chunk.steps);
  append(chunk.lz_headers, from.chunk.lz_headers);
  append(chunk.ppmd_headers, from.chunk.ppmd_headers);
  for (Rar3PpmdRun &run : from.chunk.ppmd_runs) {
    run.place += static_cast<uint32_t>(to.size);
  }
  append(chunk.ppmd_runs, from.chunk.ppmd_runs);
  append(chunk.tails, from.chunk.tails);
  append(to.packed, from.packed);
  append(to.filters, from.filters);
  to.size += from.size;
  to.symbols += from.symbols;
  to.is_alone = to.is_alone && from.is_alone;
  return true;
}

std::string Encode(const Rar3Chunk &chunk, std::span<const uint8_t> raw,
                   size_t begin) {
  std::vector<uint8_t> bytes =
      EncodeRar3Chunk(chunk, {.bytes = raw, .begin = begin});
  return {bytes.begin(), bytes.end()};
}

}  // namespace

absl::Status Rar3PackWriter::Run::OtherFrom(uint64_t place) {
  uint64_t end = 0;
  size_t before = 0;
  for (; before < good_; ++before) {
    end += packed_[before]->size();
    if (end > place) break;
  }
  good_ = before;
  return NoWay();
}

absl::Status Rar3PackWriter::Run::Check() {
  const std::vector<Recorder::Call> &calls = recorder_.calls();
  for (; next_call_ < calls.size(); ++next_call_) {
    // Behind the last byte of a file the decoder passes over an error.
    if (!groups_.Add(calls[next_call_].bytes, calls[next_call_].place).ok()) {
      return NoWay();
    }
  }
  const std::vector<Rar3FilterGroup> &groups = groups_.groups();
  while (checked_ < contents_.end()) {
    uint64_t end = contents_.end();
    bool has_group = next_group_ < groups.size();
    bool is_group = has_group && groups[next_group_].begin == checked_;
    if (is_group) {
      if (end - checked_ < groups[next_group_].length) break;
      end = checked_ + groups[next_group_].length;
    } else if (has_group) {
      end = std::min(end, groups[next_group_].begin);
    }
    size_t size = end - checked_;
    std::span<const uint8_t> contents = contents_.From(checked_).first(size);
    std::span<const uint8_t> raw = recorder_.raw().From(checked_).first(size);
    std::vector<uint8_t> made;
    if (is_group) {
      made.assign(contents.begin(), contents.end());
      ApplyRar3Filters(groups[next_group_++], made);
      contents = made;
    }
    AppendRar3Patches(checked_, contents, raw, patches_);
    checked_ = end;
  }
  return absl::OkStatus();
}

absl::Status Rar3PackWriter::Run::TakeChunks() {
  RETURN_IF_ERROR(recorder_.builder().status());
  Tail &raw = recorder_.raw();
  for (Built &built : std::exchange(recorder_.builder().built(), {})) {
    // The table has no chunk without packed bytes.
    if (built.packed.empty()) return OtherFrom(packed_place_);
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed, Join(packed_));
    std::vector<uint8_t> original(static_cast<size_t>(std::min<uint64_t>(
        built.packed.size(), packed->size() - packed_place_)));
    RETURN_IF_ERROR(packed->ReadAt(packed_place_, original));
    if (original != built.packed) {
      auto same = std::ranges::mismatch(original, built.packed).in1;
      return OtherFrom(packed_place_ +
                       static_cast<uint64_t>(same - original.begin()));
    }

    if (last_.has_value()) {
      Built &last = last_->built;
      stored_.push_back(
          {.offset = last_->offset,
           .size = last.size,
           .packed_offset = last_packed_,
           .packed_size = last.packed.size(),
           .head = {.window = last_->raw_begin,
                    .calls = std::move(last.filters)},
           .goes_on = last.chunk.start.order != 0,
           .has_symbols = last.symbols != 0,
           .coded = Encode(last.chunk, last_->raw, last_->raw_begin)});
    }
    last_packed_ = packed_place_;
    packed_place_ += built.packed.size();
    size_t window = built.is_alone ? 0 : WindowOf(chunk_begin_, begin_);
    std::span<const uint8_t> bytes =
        raw.From(chunk_begin_ - window).first(window + built.size);
    uint64_t offset = chunk_begin_;
    chunk_begin_ += built.size;
    last_ = {.offset = offset,
             .built = std::move(built),
             .raw = {bytes.begin(), bytes.end()},
             .raw_begin = window};
  }
  raw.DropBefore(
      std::min(checked_, chunk_begin_ - WindowOf(chunk_begin_, begin_)));
  contents_.DropBefore(checked_);
  return absl::OkStatus();
}

absl::Status Rar3PackWriter::Run::Add(
    const Rar3PackedFile &file,
    absl::FunctionRef<bool(uint64_t)> take_unpacked) {
  good_ = packed_.size();
  uint64_t begin = contents_.end();
  groups_.Begin(begin, file.size, file.solid);
  packed_.push_back(file.packed);
  BytesSource source(*file.packed);
  decoder_.set_listener(&recorder_);
  decoder_.Begin(source, file.size, file.solid);
  recorder_.builder().Begin(file.solid);
  std::vector<uint8_t> room(size_t{1} << 18);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, decoder_.Read(room));
    std::span<const uint8_t> contents = std::span(room).first(count);
    if (!take_unpacked(count)) {
      return absl::ResourceExhaustedError("It unpacks to too much");
    }
    RETURN_IF_ERROR(WriteAt(contents_file_, contents_.end(), contents));
    contents_.Add(contents);
    RETURN_IF_ERROR(Check());
    if (count == 0) break;
    RETURN_IF_ERROR(TakeChunks());
  }
  // Behind the bytes that the file has there could be more of its packer's.
  if (recorder_.raw().end() != begin + file.size) return NoWay();

  uint64_t written = recorder_.builder().file_size();
  if (written > file.packed->size()) return NoWay();
  // The builder refuses more.
  std::vector<uint8_t> rest(static_cast<size_t>(
      std::min<uint64_t>(file.packed->size() - written, kRar3MostTail + 2)));
  RETURN_IF_ERROR(file.packed->ReadAt(written, rest));
  recorder_.builder().End(rest);
  return TakeChunks();
}

absl::Status Rar3PackWriter::Run::Finish() {
  good_ = packed_.size() - 1;
  recorder_.builder().Finish();
  RETURN_IF_ERROR(TakeChunks());
  uint64_t packed_size = 0;
  for (const auto &packed : packed_) packed_size += packed->size();
  return packed_place_ == packed_size ? absl::OkStatus()
                                      : OtherFrom(packed_place_);
}

void Rar3PackWriter::Run::Complete(uint64_t offset, uint64_t size,
                                   Rar3ChunkHead &head) const {
  // Both lists ascend, and no two of one overlap.
  auto copy = [&](const auto &from, auto &to, auto end_of) {
    auto one = std::ranges::partition_point(from, [&](const auto &it) {
      return end_of(it) <= offset - head.window;
    });
    for (; one != from.end() && one->begin < offset + size; ++one) {
      to.push_back(*one);
    }
  };
  copy(groups_.groups(), head.groups,
       [](const Rar3FilterGroup &group) { return group.begin + group.length; });
  copy(patches_, head.patches,
       [](const Rar3Patch &patch) { return patch.begin + patch.bytes.size(); });
}

absl::Status Rar3PackWriter::AddChunk(uint64_t offset, uint64_t size,
                                      std::span<const uint8_t> packed,
                                      Rar3ChunkHead &head, bool goes_on,
                                      bool has_symbols,
                                      std::string_view coded) {
  if (goes_on && last_symbols_.has_value()) {
    head.back = chunks_ - *last_symbols_;
  }
  if (has_symbols) last_symbols_ = chunks_;
  ++chunks_;
  std::string record;
  AppendRar3ChunkHead(record, head, offset);
  record += coded;
  return table_.Add(offset, size, packed, record);
}

absl::Status Rar3PackWriter::Flush() {
  if (!last_.has_value()) return absl::OkStatus();
  Built &built = last_->built;
  last_->head.calls = std::move(built.filters);
  RETURN_IF_ERROR(AddChunk(last_->offset, built.size, built.packed, last_->head,
                           built.chunk.start.order != 0, built.symbols != 0,
                           Encode(built.chunk, last_->raw, last_->raw_begin)));
  last_.reset();
  return absl::OkStatus();
}

absl::StatusOr<Rar3PackWriter::Added> Rar3PackWriter::Add(
    std::span<const Rar3PackedFile> files,
    absl::FunctionRef<bool(uint64_t)> take_unpacked) {
  Added added;
  uint64_t counted = 0;
  // What was read before the one that is refused is read again without it.
  while (!files.empty()) {
    uint64_t unpacked = 0;
    // Counts what is read again only once.
    auto take = [&](uint64_t bytes) {
      unpacked += bytes;
      if (unpacked <= counted) return true;
      if (!take_unpacked(unpacked - counted)) return false;
      counted = unpacked;
      return true;
    };
    Run run(limits_, contents_, contents_size_);
    absl::Status status = [&]() -> absl::Status {
      for (const Rar3PackedFile &file : files) {
        RETURN_IF_ERROR(run.Add(file, take));
      }
      return run.Finish();
    }();
    if (!status.ok()) {
      if (!absl::IsDataLoss(status) && !absl::IsUnimplemented(status) &&
          !absl::IsResourceExhausted(status)) {
        return status;
      }
      if (added.why.ok()) added.why = status;
      files = files.first(run.good());
      continue;
    }

    std::vector<const Bytes *absl_nonnull> packed;
    for (const Rar3PackedFile &file : files) packed.push_back(file.packed);
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> joined, Join(packed));
    Waiting &last = run.last();
    last.head.window = last.raw_begin;
    run.Complete(last.offset, last.built.size, last.head);
    if (last_.has_value() && run.stored().empty() &&
        JoinChunks(last_->built, last.built, limits_)) {
      last_->raw.insert(last_->raw.end(), last.raw.begin(), last.raw.end());
      std::ranges::move(last.head.groups,
                        std::back_inserter(last_->head.groups));
      std::ranges::move(last.head.patches,
                        std::back_inserter(last_->head.patches));
    } else {
      RETURN_IF_ERROR(Flush());
      for (Run::Stored &chunk : run.stored()) {
        std::vector<uint8_t> bytes(chunk.packed_size);
        RETURN_IF_ERROR(joined->ReadAt(chunk.packed_offset, bytes));
        run.Complete(chunk.offset, chunk.size, chunk.head);
        RETURN_IF_ERROR(AddChunk(chunk.offset, chunk.size, bytes, chunk.head,
                                 chunk.goes_on, chunk.has_symbols,
                                 chunk.coded));
      }
      last_ = std::move(last);
    }
    contents_size_ = run.end();
    added.files = files.size();
    break;
  }
  return added;
}

absl::StatusOr<uint64_t> Rar3PackWriter::Finish() {
  RETURN_IF_ERROR(Flush());
  // What a refused file left there.
  RETURN_IF_ERROR(bedrock::syscalls::ftruncate(
      contents_, static_cast<off_t>(contents_size_)));
  return table_.Finish("");
}

namespace {

struct ReadChunk {
  Rar3ChunkHead head;
  // What EncodeRar3Chunk made.
  std::string coded;
  // It keeps the bytes that raw is of.
  std::vector<uint8_t> bytes;
  Rar3Raw raw;
};

absl::StatusOr<ReadChunk> ChunkOf(const ChunkTable &table, uint64_t index) {
  ASSIGN_OR_RETURN(Chunk chunk, table.ChunkAt(index));
  if (chunk.contents_size > kRar3MostChunk) return Damaged();
  ASSIGN_OR_RETURN(std::string record, table.RecordOf(chunk));
  Decoder decoder = {.left = record};
  ReadChunk read;
  ASSIGN_OR_RETURN(
      read.head,
      TakeRar3ChunkHead(decoder, {.index = index,
                                  .offset = chunk.contents_offset,
                                  .size = chunk.contents_size,
                                  .contents_size = table.contents().size()}));
  read.coded = std::string(decoder.left);
  size_t window = read.head.window;
  read.bytes.resize(window + chunk.contents_size);
  RETURN_IF_ERROR(ReadRar3Raw(table.contents(), read.head.groups,
                              read.head.patches, chunk.contents_offset - window,
                              read.bytes));
  read.raw = {.bytes = read.bytes, .begin = window};
  return read;
}

class Rar3Rebuilder : public ChunkRebuilder {
 public:
  explicit Rar3Rebuilder(const ChunkTable &table) : table_(table) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    // After an error, nobody knows where it is.
    std::unique_ptr<Rar3Writer> writer = std::move(writer_);
    ASSIGN_OR_RETURN(ReadChunk read, ChunkOf(table_, index));
    ASSIGN_OR_RETURN(Rar3Chunk chunk,
                     DecodeRar3Chunk(bedrock::BlobOf(read.coded), read.raw));
    // The next chunk may go on with the model of this one.
    bool goes_on = writer != nullptr && index == next_ &&
                   chunk.start.order != 0 &&
                   writer->ppmd().learned() == chunk.start.learned;
    if (goes_on) {
      RETURN_IF_ERROR(writer->Resume(chunk.start.writer));
    } else {
      ASSIGN_OR_RETURN(std::vector<uint8_t> symbols,
                       SymbolsBefore(index, read.head.back, chunk.start));
      writer = std::make_unique<Rar3Writer>();
      RETURN_IF_ERROR(StartRar3Writer(chunk.start, symbols, *writer));
    }
    RETURN_IF_ERROR(WriteRar3Chunk(chunk, read.raw, read.head.calls, *writer));
    writer_ = std::move(writer);
    next_ = index + 1;
    return std::exchange(writer_->out(), {});
  }

 private:
  // What the model of a chunk's start has learned from.
  absl::StatusOr<std::vector<uint8_t>> SymbolsBefore(
      uint64_t index, uint64_t back, const Rar3Chunk::Start &start) const {
    if (start.order == 0) return std::vector<uint8_t>();
    constexpr Rar3ChunkLimits kLimits;
    if (start.learned > kLimits.most_learned) return Damaged();
    // The last ones first.
    std::vector<std::vector<uint8_t>> parts;
    uint64_t count = 0;
    uint64_t replayed = 0;
    while (count < start.learned && back != 0) {
      index -= back;
      ASSIGN_OR_RETURN(ReadChunk read, ChunkOf(table_, index));
      back = read.head.back;
      // The first of them may have small files before the model.
      replayed += read.raw.bytes.size() - read.raw.begin;
      if (replayed > kLimits.most_replayed + 2 * kRar3MostChunk) {
        return Damaged();
      }
      ASSIGN_OR_RETURN(
          Rar3Chunk outline,
          DecodeRar3Outline(bedrock::BlobOf(read.coded), read.raw));
      std::vector<uint8_t> &part = parts.emplace_back();
      RETURN_IF_ERROR(
          AppendPpmdSymbols(outline, read.raw, read.head.calls, part));
      count += part.size();
    }
    std::vector<uint8_t> symbols;
    symbols.reserve(count);
    for (; !parts.empty(); parts.pop_back()) {
      symbols.insert(symbols.end(), parts.back().begin(), parts.back().end());
    }
    return symbols;
  }

  const ChunkTable &table_;
  // Where the last chunk ended, and the one after it.
  std::unique_ptr<Rar3Writer> writer_;
  size_t next_ = 0;
};

class Rar4Packer : public Function {
 public:
  std::string_view name() const override { return "rar4-pack"; }
  uint32_t version() const override { return 3; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return Damaged();
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(inputs[0], *inputs[1]));
    if (!table->file_record().empty()) return Damaged();
    auto rebuilder = std::make_unique<Rar3Rebuilder>(*table);
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  mutable SharedBlocks kept_{uint64_t{32} << 20};
};

}  // namespace

std::unique_ptr<const Function> Rar4PackFunction() {
  return std::make_unique<Rar4Packer>();
}

absl::Status CheckRar3Pack(const Bytes &contents, const Bytes &record,
                           const Bytes &packed) {
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(&contents, record));
  uint64_t place = 0;
  for (uint64_t i = 0; i < table->count(); ++i) {
    ASSIGN_OR_RETURN(Chunk chunk, table->ChunkAt(i));
    std::vector<uint8_t> original(chunk.packed_size);
    uint64_t begin = place;
    place += original.size();
    ASSIGN_OR_RETURN(ReadChunk read, ChunkOf(*table, i));
    ASSIGN_OR_RETURN(Rar3Chunk outline,
                     DecodeRar3Outline(bedrock::BlobOf(read.coded), read.raw));
    if (outline.start.order == 0) continue;
    RETURN_IF_ERROR(packed.ReadAt(begin, original));
    ASSIGN_OR_RETURN(std::vector<uint8_t> made,
                     Rar3Rebuilder(*table).Rebuild(i));
    if (made != original) {
      return absl::DataLossError("A chunk does not come back by itself");
    }
  }
  return absl::OkStatus();
}

}  // namespace refold

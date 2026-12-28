// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_chunks.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "refold/rar3_chunk_coder.h"
#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"
#include "refold/rar3_writer.h"

namespace refold {
namespace {

using EventKind = Rar3Event::Kind;
using StepKind = Rar3Step::Kind;
using Block = Rar3Writer::State::Block;

// More than a step adds.
constexpr size_t kRoom = size_t{1} << 17;

absl::Status Damaged() {
  return absl::DataLossError("Not the choices of a packer for RAR 3 or 4");
}

// Gives `out` all of the chunk in its order.
template <typename Out>
absl::Status Visit(const Rar3Chunk &chunk, const Rar3Raw &raw,
                   std::span<const Rar3FilterCallBytes> filters, Out &out) {
  size_t place = raw.begin;
  size_t next_step = 0;
  size_t next_lz = 0;
  size_t next_ppmd = 0;
  size_t next_run = 0;
  size_t next_tail = 0;
  for (const Rar3Event &event : chunk.events) {
    switch (event.kind) {
      case EventKind::kStop:
        return filters.empty() ? absl::OkStatus() : Damaged();
      case EventKind::kBegin:
        out.Begin(event.value != 0);
        break;
      case EventKind::kEnd:
        out.End(event.value, chunk.tails[next_tail++]);
        break;
      case EventKind::kLzHeader:
        if constexpr (Out::kHasLz) {
          RETURN_IF_ERROR(out.LzBlock(chunk.lz_headers[next_lz++]));
        }
        break;
      case EventKind::kLz:
        if constexpr (Out::kHasLz) {
          for (size_t end = place + event.size; place < end;) {
            const Rar3ShortStep &step = chunk.steps[next_step++];
            RETURN_IF_ERROR(out.Step({.kind = step.kind,
                                      .value = step.kind == StepKind::kLiteral
                                                   ? raw.bytes[place]
                                                   : step.value,
                                      .same_low = step.same_low,
                                      .length = step.length,
                                      .distance = step.distance}));
            place += step.length;
          }
        } else {
          place += event.size;
        }
        break;
      case EventKind::kLzEnd:
        if constexpr (Out::kHasLz) {
          RETURN_IF_ERROR(
              out.Step({.kind = StepKind::kLzEnd, .value = event.value}));
        }
        break;
      case EventKind::kPpmdHeader:
        RETURN_IF_ERROR(out.PpmdBlock(chunk.ppmd_headers[next_ppmd++]));
        break;
      case EventKind::kPpmd:
        for (size_t end = place + event.size; place < end;) {
          Rar3Step step = {.kind = StepKind::kPpmdLiteral,
                           .value = raw.bytes[place],
                           .length = 1};
          if (next_run < chunk.ppmd_runs.size() &&
              chunk.ppmd_runs[next_run].place == place - raw.begin) {
            step = {.kind = StepKind::kPpmdRun,
                    .length = chunk.ppmd_runs[next_run++].length,
                    .distance = 1};
          }
          RETURN_IF_ERROR(out.Step(step));
          place += step.length;
        }
        break;
      case EventKind::kPpmdCopy:
        RETURN_IF_ERROR(out.Step({.kind = StepKind::kPpmdCopy,
                                  .length = event.size,
                                  .distance = event.distance}));
        place += event.size;
        break;
      case EventKind::kPpmdEnd:
        RETURN_IF_ERROR(
            out.Step({.kind = StepKind::kPpmdEnd, .value = event.value}));
        break;
      case EventKind::kFilter:
        if (filters.empty()) return Damaged();
        RETURN_IF_ERROR(out.Filter(filters.front()));
        filters = filters.subspan(1);
        break;
    }
  }
  return Damaged();
}

struct ToWriter {
  static constexpr bool kHasLz = true;
  Rar3Writer &writer;

  void Begin(bool solid) { writer.Begin(solid); }
  void End(uint32_t padding, std::span<const uint8_t> tail) {
    writer.End(padding);
    writer.out().insert(writer.out().end(), tail.begin(), tail.end());
  }
  absl::Status LzBlock(const Rar3LzHeader &header) {
    return writer.PutLzBlock(header);
  }
  absl::Status PpmdBlock(const Rar3PpmdHeader &header) {
    return writer.PutPpmdBlock(header);
  }
  absl::Status Step(const Rar3Step &step) { return writer.PutStep(step); }
  absl::Status Filter(std::span<const uint8_t> call) {
    return writer.PutFilter(call);
  }
};

struct ToSymbols {
  static constexpr bool kHasLz = false;
  std::vector<uint8_t> &symbols;
  uint8_t escape;
  bool is_ppmd;

  void Begin(bool solid) {
    if (!solid) {
      escape = Rar3Writer::State().escape;
      is_ppmd = false;
    }
  }
  void End(uint32_t /*padding*/, std::span<const uint8_t> /*tail*/) {}
  absl::Status PpmdBlock(const Rar3PpmdHeader &header) {
    if ((header.flags & kRar3PpmdNewEscape) != 0) escape = header.escape;
    is_ppmd = true;
    return absl::OkStatus();
  }
  absl::Status Step(const Rar3Step &step) {
    if (step.kind == StepKind::kPpmdEnd) is_ppmd = false;
    Rar3Writer::PpmdSymbols(step, escape, symbols);
    return absl::OkStatus();
  }
  absl::Status Filter(std::span<const uint8_t> call) {
    if (is_ppmd) Rar3Writer::PpmdSymbols(call, escape, symbols);
    return absl::OkStatus();
  }
};

}  // namespace

void Rar3ChunkBuilder::Refuse() {
  Check(absl::UnimplementedError(
      "A file has choices that refold has no way to store"));
}

void Rar3ChunkBuilder::Close() {
  if (!uses_model_) {
    Rar3Chunk::Start &start = now_.chunk.start;
    start.order = start.mebibytes = start.learned = 0;
  }
  Add({.kind = EventKind::kStop});
  now_.is_alone = piece_.begin == 0 && HardlyMatches();
  piece_ = {};
  file_size_ += writer_.out().size();
  now_.packed = std::exchange(writer_.out(), {});
  if (now_.symbols != 0) replayed_ += now_.size;
  built_.push_back(std::exchange(now_, {}));
  uses_model_ = false;
  has_new_model_ = false;
}

void Rar3ChunkBuilder::Cut() {
  Close();
  Rar3Chunk::Start &start = now_.chunk.start;
  start = history_;
  start.writer = writer_.state();
  start.reach = static_cast<uint32_t>(std::min<uint64_t>(place_, kRar3Window));
  if (start.writer.block == Block::kPpmd) UseModel();
}

bool Rar3ChunkBuilder::HardlyMatches() {
  // Without the bytes that it matches, a match takes some 3 or 4 bytes more.
  // One reaches so far for each 250 packed bytes of sound, or for each 1,000 to
  // 100,000 if rar used its filter for it or if the bytes were packed before.
  // In text and programs there is one for each 10 to 30.
  constexpr uint64_t kPackedForEach = 128;
  return now_.symbols == 0 && !uses_model_ &&
         piece_.far_matches * kPackedForEach <=
             writer_.out().size() - piece_.packed_begin;
}

void Rar3ChunkBuilder::EndPieceAfter(size_t least) {
  if (now_.size - piece_.begin < least) return;
  if (HardlyMatches()) return Cut();
  piece_ = {.begin = now_.size, .packed_begin = writer_.out().size()};
}

void Rar3ChunkBuilder::CutAfter(size_t most) {
  // Room for one event, the end of a file and the end of the chunk.
  if (now_.size >= most || writer_.out().size() >= limits_.most_packed ||
      now_.chunk.events.size() >= kRar3MostEvents - 3 ||
      now_.chunk.lz_headers.size() >= kRar3MostLzBlocks) {
    Cut();
  }
}

void Rar3ChunkBuilder::UseModel() {
  if (uses_model_ || has_new_model_) return;
  uses_model_ = true;
  // Nothing of the model has changed since the chunk began.
  uint64_t learned = writer_.ppmd().learned();
  if (learned > limits_.most_learned || replayed_ > limits_.most_replayed) {
    return Refuse();
  }
  now_.chunk.start.learned = static_cast<uint32_t>(learned);
}

void Rar3ChunkBuilder::CountSymbols(uint64_t written, uint64_t learned) {
  uint64_t count = writer_.ppmd().written() - written;
  now_.symbols += count;
  // It began anew.
  if (writer_.ppmd().learned() != learned + count) replayed_ = 0;
}

void Rar3ChunkBuilder::Add(const Rar3Event &event) {
  now_.chunk.events.push_back(event);
}

void Rar3ChunkBuilder::Extend(EventKind kind, uint32_t size) {
  std::vector<Rar3Event> &events = now_.chunk.events;
  if (events.empty() || events.back().kind != kind) Add({.kind = kind});
  events.back().size += size;
}

void Rar3ChunkBuilder::Begin(bool solid) {
  CutAfter(limits_.usual_size);
  writer_.Begin(solid);
  file_size_ = 0 - uint64_t{writer_.out().size()};
  if (!solid) {
    history_ = {};
    place_ = 0;
  }
  Add({.kind = EventKind::kBegin, .value = solid ? uint8_t{1} : uint8_t{0}});
}

void Rar3ChunkBuilder::End(std::span<const uint8_t> rest) {
  uint32_t bits = writer_.state().bit_count;
  uint32_t padding = 0;
  if (bits != 0 && !rest.empty()) {
    padding = rest[0] & (0xFFU >> bits);
    rest = rest.subspan(1);
  }
  if (rest.size() > kRar3MostTail) return Refuse();
  writer_.End(padding);
  writer_.out().insert(writer_.out().end(), rest.begin(), rest.end());
  Add({.kind = EventKind::kEnd, .value = static_cast<uint8_t>(padding)});
  now_.chunk.tails.emplace_back(rest.begin(), rest.end());
}

void Rar3ChunkBuilder::Finish() { Close(); }

uint64_t Rar3ChunkBuilder::file_size() {
  return file_size_ + writer_.out().size();
}

void Rar3ChunkBuilder::OnLzBlock(const Rar3LzHeader &header) {
  EndPieceAfter(limits_.alone_size);
  CutAfter(limits_.usual_size);
  Check(writer_.PutLzBlock(header));
  Add({.kind = EventKind::kLzHeader});
  now_.chunk.lz_headers.push_back(header);
}

void Rar3ChunkBuilder::OnPpmdBlock(const Rar3PpmdHeader &header) {
  CutAfter(limits_.usual_size);
  bool is_new = (header.flags & kRar3PpmdNewModel) != 0;
  if (!is_new) UseModel();
  Check(writer_.PutPpmdBlock(header));
  if (is_new) {
    has_new_model_ = true;
    replayed_ = 0;
    history_.order = Rar3PpmdOrderOf(header.flags);
    history_.mebibytes = header.mebibytes + 1;
  }
  Add({.kind = EventKind::kPpmdHeader});
  now_.chunk.ppmd_headers.push_back(header);
}

void Rar3ChunkBuilder::OnStep(const Rar3Step &step) {
  bool is_ppmd = writer_.state().block == Block::kPpmd;
  if (!is_ppmd) EndPieceAfter(limits_.alone_size + limits_.alone_size / 2);
  CutAfter(is_ppmd ? limits_.usual_size : kRar3MostChunk - kRoom);
  uint64_t written = writer_.ppmd().written();
  uint64_t learned = writer_.ppmd().learned();
  Check(writer_.PutStep(step));
  CountSymbols(written, learned);
  if (step.kind == StepKind::kLzEnd || step.kind == StepKind::kPpmdEnd) {
    Add({.kind = is_ppmd ? EventKind::kPpmdEnd : EventKind::kLzEnd,
         .value = step.value});
    return;
  }
  // It would be from before the first file, or of nothing.
  if (step.distance > place_ || step.length == 0) return Refuse();
  switch (step.kind) {
    case StepKind::kPpmdLiteral:
      Extend(EventKind::kPpmd, 1);
      break;
    case StepKind::kPpmdRun:
      now_.chunk.ppmd_runs.push_back(
          {.place = static_cast<uint32_t>(now_.size), .length = step.length});
      Extend(EventKind::kPpmd, step.length);
      break;
    case StepKind::kPpmdCopy:
      if (step.distance > kRar3Window) return Refuse();
      Add({.kind = EventKind::kPpmdCopy,
           .size = step.length,
           .distance = step.distance});
      break;
    case StepKind::kLzEnd:
    case StepKind::kPpmdEnd:
      break;
    case StepKind::kLiteral:
    case StepKind::kRepeat:
    case StepKind::kOldDistance:
    case StepKind::kShort:
    case StepKind::kMatch:
      now_.chunk.steps.push_back(
          {.kind = step.kind,
           .value = step.kind == StepKind::kLiteral ? uint8_t{0} : step.value,
           .same_low = step.same_low,
           .length = static_cast<uint16_t>(step.length),
           .distance = step.distance});
      Extend(EventKind::kLz, step.length);
      if (step.kind == StepKind::kLiteral) break;
      if (step.distance > now_.size - piece_.begin) ++piece_.far_matches;
      if (step.kind != StepKind::kRepeat) {
        size_t last = step.kind == StepKind::kOldDistance ? step.value : 3;
        for (; last > 0; --last) {
          history_.distances[last] = history_.distances[last - 1];
        }
        history_.distances[0] = step.distance;
      }
      history_.length = step.length;
      break;
  }
  now_.size += step.length;
  place_ += step.length;
}

void Rar3ChunkBuilder::OnFilter(std::span<const uint8_t> call) {
  CutAfter(writer_.state().block == Block::kPpmd ? limits_.usual_size
                                                 : kRar3MostChunk - kRoom);
  uint64_t written = writer_.ppmd().written();
  uint64_t learned = writer_.ppmd().learned();
  Check(writer_.PutFilter(call));
  CountSymbols(written, learned);
  now_.filters.emplace_back(call.begin(), call.end());
  Add({.kind = EventKind::kFilter});
}

absl::Status StartRar3Writer(const Rar3Chunk::Start &start,
                             std::span<const uint8_t> symbols,
                             Rar3Writer &writer) {
  if (start.order == 0) {
    writer.ppmd().Forget();
  } else {
    if (start.learned > symbols.size()) return Damaged();
    RETURN_IF_ERROR(writer.ppmd().NewModel(start.order, start.mebibytes));
    writer.ppmd().BeginBlock();
    for (uint8_t symbol : symbols.last(start.learned)) {
      writer.ppmd().Put(symbol);
      // What the coder writes is that of the chunks before.
      writer.out().clear();
    }
    if (writer.ppmd().learned() != start.learned) return Damaged();
  }
  writer.out().clear();
  return writer.Resume(start.writer);
}

absl::Status WriteRar3Chunk(const Rar3Chunk &chunk, const Rar3Raw &raw,
                            std::span<const Rar3FilterCallBytes> filters,
                            Rar3Writer &writer) {
  ToWriter out = {.writer = writer};
  return Visit(chunk, raw, filters, out);
}

absl::Status AppendPpmdSymbols(const Rar3Chunk &chunk, const Rar3Raw &raw,
                               std::span<const Rar3FilterCallBytes> filters,
                               std::vector<uint8_t> &symbols) {
  ToSymbols out = {.symbols = symbols,
                   .escape = chunk.start.writer.escape,
                   .is_ppmd = chunk.start.writer.block == Block::kPpmd};
  return Visit(chunk, raw, filters, out);
}

}  // namespace refold

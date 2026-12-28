// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_chunk_coder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/choice_coder.h"
#include "refold/rar3_code_lengths.h"
#include "refold/rar3_format.h"
#include "refold/rar3_match_finder.h"
#include "refold/rar3_steps.h"
#include "refold/rar3_writer.h"

namespace refold {
namespace {

using EventKind = Rar3Event::Kind;
using StepKind = Rar3Step::Kind;
using Block = Rar3Writer::State::Block;

constexpr uint32_t kOutlineTable = 16;
constexpr uint32_t kStepsTable = 20;
constexpr size_t kSizeBytes = 8;

absl::Status Damaged() {
  return absl::DataLossError("Not the choices of a packer for RAR 3 or 4");
}

uint32_t Log(uint32_t value) {
  return static_cast<uint32_t>(std::bit_width(value));
}
// A length as a context.
uint32_t Few(uint32_t length) { return std::min(length, uint32_t{12}); }

// What is chosen, for the ChoiceCoder. A number takes two.
enum Kind : uint32_t {
  // Of the outline.
  kEvent,
  kNoPadding,
  kSolid,
  kTail,
  kTailMore,
  kEndValue,
  kSize,
  kSizeMore,
  kRun,
  kWholeRun,
  kRunLess,
  kRunLessMore,
  kCopySize,
  kCopySizeMore,
  kSameHeader,
  // Of the steps.
  kIsMatch,
  kIsOddMatch,
  kIsOld,
  kIsRepeat,
  kIsBestOld,
  kIsWholeOld,
  kOldLess,
  kOldLessMore,
  kIsShort,
  kIsNearShort,
  kIsCandidate,
  kIsWhole,
  kLess,
  kLessMore,
  kSameLow,
  kOrder,
  kAllLengths,
  kOneLength,
  kKeep,
  kUsualSpelling,
  kSpellings,
  kSpellingsMore,
  // How long matches are whose bytes are not all there.
  kUnseen,
  kUnseenMore,
  kUnseenOld,
  kUnseenOldMore,
  kLastKind,
};
static_assert(kLastKind <= ChoiceCoder::kKinds);

template <size_t kCount>
bool Choose(ChoiceCoder &coder, bool bit, Kind kind,
            const uint32_t (&contexts)[kCount]) {
  static_assert(kCount <= ChoiceCoder::kMostContexts);
  return coder.Bit(bit, kind, contexts);
}

uint32_t CodePadding(ChoiceCoder &coder, uint32_t padding) {
  constexpr uint32_t kBits = 7;
  if (Choose(coder, padding == 0, kNoPadding, {0})) return 0;
  return coder.Bits(padding, kBits);
}

// Every list of a chunk is filled when `coder` reads, and else read.
template <typename Item>
Item &ItemAt(std::vector<Item> &items, size_t &next, bool reads) {
  if (reads) items.emplace_back();
  return items[next++];
}

class OutlineCoder {
 public:
  OutlineCoder(ChoiceCoder &coder, const Rar3Raw &raw, Rar3Chunk &chunk)
      : coder_(coder), raw_(raw), chunk_(chunk) {}

  absl::Status Code() {
    CodeStart(chunk_.start);
    size_t place = raw_.begin;
    size_t first = place - std::min<size_t>(chunk_.start.reach, place);
    uint32_t last = 0;
    uint32_t before = 0;
    for (size_t next = 0; next < kRar3MostEvents;) {
      Rar3Event &event = ItemAt(chunk_.events, next, coder_.reads());
      uint32_t kind = CodeKind(static_cast<uint32_t>(event.kind), last, before);
      if (kind > static_cast<uint32_t>(EventKind::kFilter)) return Damaged();
      event.kind = static_cast<EventKind>(kind);
      before = last;
      last = kind;
      switch (event.kind) {
        case EventKind::kStop:
          return place == raw_.bytes.size() ? absl::OkStatus() : Damaged();
        case EventKind::kBegin:
          event.value = Choose(coder_, event.value != 0, kSolid, {0}) ? 1 : 0;
          if (event.value == 0) first = place;
          break;
        case EventKind::kEnd:
          RETURN_IF_ERROR(CodeEnd(event));
          break;
        case EventKind::kLzHeader:
          if (++lz_blocks_ > kRar3MostLzBlocks) return Damaged();
          break;
        case EventKind::kFilter:
          break;
        case EventKind::kLzEnd:
        case EventKind::kPpmdEnd:
          event.value = static_cast<uint8_t>(CodeEndValue(event));
          break;
        case EventKind::kPpmdHeader:
          CodePpmdHeader(
              ItemAt(chunk_.ppmd_headers, ppmd_header_, coder_.reads()));
          break;
        case EventKind::kLz:
        case EventKind::kPpmd:
        case EventKind::kPpmdCopy: {
          event.size = coder_.Number(
              event.size,
              event.kind == EventKind::kPpmdCopy ? kCopySize : kSize, kind);
          if (event.size == 0 || event.size > raw_.bytes.size() - place) {
            return Damaged();
          }
          if (event.kind == EventKind::kPpmdCopy) {
            constexpr uint32_t kDistanceBits = 25;
            event.distance = coder_.Bits(event.distance, kDistanceBits);
          }
          size_t end = place + event.size;
          if (event.kind == EventKind::kPpmd && !CodeRuns(place, first, end)) {
            return Damaged();
          }
          place = end;
          break;
        }
      }
    }
    return Damaged();
  }

 private:
  void CodeStart(Rar3Chunk::Start &start) {
    Rar3Writer::State &writer = start.writer;
    auto code = [&](uint32_t value, uint32_t bits) {
      return coder_.Bits(value, bits);
    };
    writer.block =
        static_cast<Block>(code(static_cast<uint32_t>(writer.block), 2));
    writer.bit_count = code(writer.bit_count, 3);
    writer.bits = code(writer.bits, 8);
    writer.low = code(writer.low, kRar3LowBits);
    writer.low_repeats =
        static_cast<int>(code(static_cast<uint32_t>(writer.low_repeats), 4));
    writer.escape = static_cast<uint8_t>(code(writer.escape, 8));
    start.reach = code(start.reach, 23);
    bool has_lengths =
        absl::c_any_of(writer.lengths, [](uint8_t one) { return one != 0; });
    if (code(has_lengths ? 1 : 0, 1) != 0) {
      for (uint8_t &one : writer.lengths) {
        one = static_cast<uint8_t>(code(one, 4));
      }
      for (uint32_t &distance : start.distances) distance = code(distance, 23);
      start.length = code(start.length, 9);
    }
    start.order = code(start.order, 7);
    if (start.order != 0) {
      start.mebibytes = code(start.mebibytes, 9);
      start.learned = code(start.learned, 32);
      writer.coder.low = code(writer.coder.low, 32);
      writer.coder.range = code(writer.coder.range, 32);
    }
  }

  uint32_t CodeKind(uint32_t kind, uint32_t last, uint32_t before) {
    constexpr uint32_t kBits = 4;
    uint32_t node = 1;
    for (uint32_t i = kBits; i > 0; --i) {
      bool bit = Choose(coder_, (kind >> (i - 1) & 1) != 0, kEvent,
                        {last * 16 + node, (before * 16 + last) * 16 + node});
      node = node * 2 + (bit ? 1 : 0);
    }
    return node - (1U << kBits);
  }

  uint32_t CodeEndValue(const Rar3Event &event) {
    auto kind = static_cast<uint32_t>(event.kind);
    bool high = Choose(coder_, (event.value & 2) != 0, kEndValue, {kind * 4});
    bool low = Choose(coder_, (event.value & 1) != 0, kEndValue,
                      {kind * 4 + (high ? 2U : 1U)});
    return (high ? 2U : 0U) + (low ? 1U : 0U);
  }

  absl::Status CodeEnd(Rar3Event &event) {
    event.value = static_cast<uint8_t>(CodePadding(coder_, event.value));
    std::vector<uint8_t> &tail = ItemAt(chunk_.tails, tail_, coder_.reads());
    uint32_t size = coder_.Number(static_cast<uint32_t>(tail.size()), kTail, 0);
    if (size > kRar3MostTail) return Damaged();
    tail.resize(size);
    for (uint8_t &byte : tail) {
      byte = static_cast<uint8_t>(coder_.Bits(byte, 8));
    }
    return absl::OkStatus();
  }

  void CodePpmdHeader(Rar3PpmdHeader &header) {
    header.padding = CodePadding(coder_, header.padding);
    bool same = header.flags == last_header_.flags &&
                header.mebibytes == last_header_.mebibytes &&
                header.escape == last_header_.escape;
    if (Choose(coder_, same, kSameHeader, {0})) {
      last_header_.padding = header.padding;
      header = last_header_;
      return;
    }
    header.flags = coder_.Bits(header.flags, 7);
    header.mebibytes = coder_.Bits(header.mebibytes, 8);
    header.escape = static_cast<uint8_t>(coder_.Bits(header.escape, 8));
    last_header_ = header;
  }

  // False for a run that there cannot be.
  bool CodeRuns(size_t place, size_t first, size_t end) {
    while (place < end) {
      uint32_t most = Rar3PpmdRunAt(raw_.bytes, place, first, end);
      if (most == 0) {
        ++place;
        continue;
      }
      auto here = static_cast<uint32_t>(place - raw_.begin);
      std::vector<Rar3PpmdRun> &runs = chunk_.ppmd_runs;
      bool is_run = run_ < runs.size() && runs[run_].place == here;
      if (!Choose(coder_, is_run, kRun, {most, Log(most)})) {
        ++place;
        continue;
      }
      Rar3PpmdRun &run = ItemAt(runs, run_, coder_.reads());
      uint32_t less = 0;
      if (!Choose(coder_, run.length == most, kWholeRun, {Log(most)})) {
        less = coder_.Number(most - run.length, kRunLess, 0);
      }
      if (less > most - kRar3PpmdRunLength) return false;
      run = {.place = here, .length = most - less};
      place += run.length;
    }
    return true;
  }

  ChoiceCoder &coder_;
  const Rar3Raw &raw_;
  Rar3Chunk &chunk_;
  size_t ppmd_header_ = 0;
  size_t lz_blocks_ = 0;
  size_t run_ = 0;
  size_t tail_ = 0;
  Rar3PpmdHeader last_header_;
};

class StepsCoder {
 public:
  StepsCoder(ChoiceCoder &coder, const Rar3Raw &raw, Rar3Chunk &chunk)
      : coder_(coder), bytes_(raw.bytes), chunk_(chunk), finder_(raw.bytes) {
    first_ = raw.begin - std::min<size_t>(chunk.start.reach, raw.begin);
    place_ = raw.begin;
    unseen_ = chunk.start.reach - (place_ - first_);
  }

  absl::Status Code() {
    Open(chunk_.start.writer.lengths, chunk_.start.distances,
         chunk_.start.length);
    low_ = chunk_.start.writer.low;
    low_repeats_ = chunk_.start.writer.low_repeats;
    // The events are there already.
    for (size_t i = 0; i < chunk_.events.size(); ++i) {
      const Rar3Event &event = chunk_.events[i];
      switch (event.kind) {
        case EventKind::kBegin:
          if (event.value == 0) {
            RETURN_IF_ERROR(Close());
            Open({}, {}, 0);
            first_ = place_;
            unseen_ = 0;
          }
          break;
        case EventKind::kLzHeader:
          RETURN_IF_ERROR(Close());
          header_ = &ItemAt(chunk_.lz_headers, next_header_, coder_.reads());
          low_ = 0;
          low_repeats_ = 0;
          break;
        case EventKind::kLz:
          RETURN_IF_ERROR(CodeSteps(place_ + event.size, MemberEnd(i)));
          break;
        case EventKind::kLzEnd:
          ++counts_[kRar3EndSymbol];
          break;
        case EventKind::kFilter:
          // One of PPMd is after the block of LZ was closed.
          ++counts_[kRar3FilterSymbol];
          break;
        case EventKind::kPpmdHeader:
          RETURN_IF_ERROR(Close());
          break;
        case EventKind::kPpmd:
        case EventKind::kPpmdCopy:
          place_ += event.size;
          break;
        case EventKind::kStop:
          return Close();
        case EventKind::kEnd:
        case EventKind::kPpmdEnd:
          break;
      }
    }
    return Damaged();
  }

 private:
  void Open(const Rar3Lengths &lengths,
            const std::array<uint32_t, 4> &distances, uint32_t length) {
    lengths_ = lengths;
    distances_ = distances;
    length_ = length;
  }

  // Where the file that event `i` is in ends, or the chunk. A match does not go
  // beyond it.
  size_t MemberEnd(size_t i) {
    if (i < member_end_event_) return member_end_;
    size_t end = place_;
    for (; i < chunk_.events.size(); ++i) {
      if (chunk_.events[i].kind == EventKind::kEnd) break;
      end += chunk_.events[i].size;
    }
    member_end_event_ = i;
    member_end_ = end;
    return end;
  }

  template <size_t kCount>
  bool Bit(bool bit, Kind kind, const uint32_t (&contexts)[kCount]) {
    return Choose(coder_, bit, kind, contexts);
  }

  absl::Status CodeSteps(size_t end, size_t member_end) {
    while (place_ < end) {
      Rar3ShortStep &step = ItemAt(chunk_.steps, next_step_, coder_.reads());
      if (!CodeStep(step, member_end) || step.length == 0 ||
          step.length > end - place_) {
        return Damaged();
      }
      Count(step);
      place_ += step.length;
    }
    return absl::OkStatus();
  }

  // Whether a match from so far begins before the bytes that are there. Then
  // nothing foresees it.
  bool IsUnseen(uint32_t distance) const {
    size_t seen = place_ - first_;
    return distance > seen && distance <= seen + unseen_;
  }

  // The matches at a place, and what was found of them.
  struct Found {
    size_t place = 0;
    bool is_there = false;
    std::vector<Rar3MatchFinder::Match> matches;
    uint32_t length = 0;
    uint32_t distance = 0;
    // The longest of the last distances, and which that is.
    std::array<uint32_t, 4> old_lengths = {};
    uint32_t old_length = 0;
    uint32_t old = 0;
  };

  void FindAt(size_t place, size_t end, Found &found) {
    if (!found.is_there || found.place != place) {
      finder_.Find(place, first_, end, found.matches);
      found.place = place;
      found.is_there = true;
      found.length = 0;
      found.distance = 0;
      if (!found.matches.empty()) {
        found.length = found.matches.back().length;
        found.distance = found.matches.back().distance;
      }
    }
    found.old_length = 0;
    found.old = 0;
    for (uint32_t i = 0; i < distances_.size(); ++i) {
      uint32_t distance = distances_[i];
      found.old_lengths[i] =
          distance == 0 || distance > place - first_
              ? 0
              : Rar3MatchLength(bytes_, place, end, distance);
      if (found.old_lengths[i] > found.old_length) {
        found.old_length = found.old_lengths[i];
        found.old = i;
      }
    }
  }

  // False for a step that there cannot be.
  bool CodeStep(Rar3ShortStep &step, size_t end) {
    // The next place's matches became this one's if the last step was a byte.
    std::swap(here_, next_);
    FindAt(place_, end, here_);
    uint32_t short_distance = finder_.ShortDistance(place_, first_, end);
    bool can_match =
        here_.length > 0 || here_.old_length >= 2 || short_distance != 0;
    bool is_match = step.kind != StepKind::kLiteral;
    if (!can_match) {
      is_match = Bit(is_match, kIsOddMatch, {0});
      next_.is_there = false;
    } else {
      // There are 2 bytes at least, or nothing could match.
      FindAt(place_ + 1, end, next_);
      uint32_t length = Few(here_.length);
      uint32_t old = Few(here_.old_length);
      uint32_t near = Log(here_.distance);
      auto more =
          static_cast<uint32_t>(std::clamp(static_cast<int>(next_.length) -
                                               static_cast<int>(here_.length),
                                           -2, 3) +
                                2);
      is_match = Bit(is_match, kIsMatch,
                     {length * 32 + near, length * 8 + more + 1024 * old,
                      old * 64 + length * 1024 + Few(next_.old_length) * 65'536,
                      (length * 32 + near) * 16 + more +
                          Log(next_.distance) * 16'384 + (old << 20),
                      last_steps_ * 64 + length +
                          (short_distance != 0 ? 32U : 0U) + old * 4096,
                      Log(short_distance) + 16 * length + 256 * old +
                          4096 * Few(next_.length)});
    }
    last_steps_ = (last_steps_ * 2 + (is_match ? 1 : 0)) & 7;
    if (!is_match) {
      step = Rar3ShortStep();
      return true;
    }
    uint32_t length = Few(here_.length);
    uint32_t old = Few(here_.old_length);
    bool is_old =
        step.kind == StepKind::kRepeat || step.kind == StepKind::kOldDistance;
    is_old =
        Bit(is_old, kIsOld,
            {old * 32 + length, old * 32 + length + 1024 * Log(here_.distance),
             here_.old_length >= here_.length ? 1U : 0U,
             old * 2 + (short_distance != 0 ? 1U : 0U)});
    bool is_good = is_old ? CodeOld(step) : CodeNew(step, short_distance, end);
    if (!is_good) return false;
    length_ = step.length;
    return true;
  }

  bool CodeOld(Rar3ShortStep &step) {
    bool can_repeat = length_ != 0 && (here_.old_lengths[0] >= length_ ||
                                       IsUnseen(distances_[0]));
    if (can_repeat) {
      bool is_repeat = Bit(step.kind == StepKind::kRepeat, kIsRepeat,
                           {here_.old_lengths[0] == length_ ? 1U : 0U,
                            here_.old * 2 + (here_.old_lengths[0] == length_)});
      if (is_repeat) {
        step.kind = StepKind::kRepeat;
        step.length = static_cast<uint16_t>(length_);
        step.distance = distances_[0];
        return true;
      }
    }
    step.kind = StepKind::kOldDistance;
    uint32_t old = here_.old;
    uint32_t length = Few(here_.old_length);
    if (!Bit(step.value == old, kIsBestOld, {length, old, length * 8 + old})) {
      old = coder_.Bits(step.value, 2);
    }
    step.value = static_cast<uint8_t>(old);
    constexpr uint32_t kMost = kRar3OldLength + kRar3LengthValues - 1;
    uint32_t most = std::min(here_.old_lengths[old], kMost);
    if (IsUnseen(distances_[old])) {
      most = kRar3OldLength +
             coder_.Number(step.length - kRar3OldLength, kUnseenOld, 0);
    } else if (!Bit(step.length == most, kIsWholeOld,
                    {most, Few(most) * 32 + Few(next_.length)})) {
      most -= coder_.Number(most - step.length, kOldLess, Log(most));
    }
    if (most > kMost) return false;
    step.length = static_cast<uint16_t>(most);
    step.distance = distances_[old];
    for (; old > 0; --old) distances_[old] = distances_[old - 1];
    distances_[0] = step.distance;
    return true;
  }

  bool CodeNew(Rar3ShortStep &step, uint32_t short_distance, size_t end) {
    bool is_short =
        Bit(step.kind == StepKind::kShort, kIsShort,
            {Few(here_.length) * 2 + (short_distance != 0 ? 1U : 0U)});
    if (is_short) {
      step.kind = StepKind::kShort;
      step.length = kRar3ShortLength;
      if (!Bit(step.distance == short_distance, kIsNearShort, {0})) {
        short_distance = coder_.Bits(step.distance - 1, 8) + 1;
      }
      step.distance = short_distance;
    } else {
      step.kind = StepKind::kMatch;
      if (!CodeMatch(step, end)) return false;
    }
    for (size_t i = 3; i > 0; --i) distances_[i] = distances_[i - 1];
    distances_[0] = step.distance;
    return true;
  }

  bool CodeMatch(Rar3ShortStep &step, size_t end) {
    std::span<const Rar3MatchFinder::Match> matches = here_.matches;
    uint32_t most = 0;
    uint32_t distance = 0;
    uint32_t tried = 0;
    for (size_t i = matches.size(); i > 0; --i) {
      Rar3MatchFinder::Match match = matches[i - 1];
      uint32_t shorter = 999;
      if (i > 1) {
        shorter =
            std::min(match.length - matches[i - 2].length, uint32_t{4}) * 64 +
            Log(matches[i - 2].distance);
      }
      bool is_it = Bit(
          step.distance == match.distance, kIsCandidate,
          {tried, tried * 4096 + Few(match.length) * 32 + Log(match.distance),
           tried * 1024 + shorter});
      if (is_it) {
        most = match.length;
        distance = match.distance;
        break;
      }
      tried = std::min(tried + 1, uint32_t{3});
    }
    if (distance == 0) {
      distance = coder_.Bits(step.distance - 1, 22) + 1;
      if (IsUnseen(distance)) {
        uint32_t least = kRar3MatchLength + Rar3FarLength(distance);
        uint32_t length = coder_.Number(step.length - least, kUnseen, 0);
        if (length >= kRar3LengthValues) return false;
        step.length = static_cast<uint16_t>(least + length);
        step.distance = distance;
        return true;
      }
      if (distance > place_ - first_) return false;
      most = Rar3MatchLength(bytes_, place_, end, distance);
    }
    most = std::min(most, kRar3MatchLength + kRar3LengthValues - 1 +
                              Rar3FarLength(distance));
    uint32_t length = most;
    if (!Bit(step.length == most, kIsWhole,
             {most, Few(most) * 32 + Few(next_.length), Log(distance)})) {
      length -= coder_.Number(most - step.length, kLess, Log(most));
    }
    if (length > most) return false;
    step.length = static_cast<uint16_t>(length);
    step.distance = distance;
    return true;
  }

  // For the codes of the block.
  void Count(const Rar3ShortStep &step) {
    constexpr size_t kLengths =
        kRar3MainSymbols + kRar3DistanceSymbols + kRar3LowDistanceSymbols;
    switch (step.kind) {
      case StepKind::kLiteral:
        ++counts_[bytes_[place_]];
        break;
      case StepKind::kRepeat:
        ++counts_[kRar3RepeatSymbol];
        break;
      case StepKind::kOldDistance:
        ++counts_[kRar3OldDistanceSymbol + step.value];
        ++counts_[kLengths +
                  Rar3SymbolOf(kRar3LengthBases, step.length - kRar3OldLength)];
        break;
      case StepKind::kShort:
        ++counts_[kRar3ShortSymbol +
                  Rar3SymbolOf(kRar3ShortBases, step.distance - 1)];
        break;
      case StepKind::kMatch: {
        uint32_t symbol = Rar3SymbolOf(kRar3DistanceBases, step.distance - 1);
        ++counts_[kRar3MatchSymbol +
                  Rar3SymbolOf(kRar3LengthBases,
                               step.length - kRar3MatchLength -
                                   Rar3FarLength(step.distance))];
        ++counts_[kRar3MainSymbols + symbol];
        Rar3Base base = kRar3DistanceBases[symbol];
        if (base.bits >= kRar3LowBits) {
          lows_.push_back({.step = next_step_ - 1,
                           .low = (step.distance - 1 - base.value) & 0xF});
        }
        break;
      }
      case StepKind::kPpmdLiteral:
      case StepKind::kPpmdRun:
      case StepKind::kPpmdCopy:
      case StepKind::kLzEnd:
      case StepKind::kPpmdEnd:
        break;
    }
  }

  // Codes what could not be foreseen before all of a block was known, or all
  // that the chunk has of it.
  absl::Status Close() {
    CodeLows();
    if (header_ != nullptr) RETURN_IF_ERROR(CodeHeader(*header_));
    header_ = nullptr;
    counts_ = {};
    return absl::OkStatus();
  }

  void CodeLows() {
    constexpr size_t kRepeats = kRar3SameLowRepeats + 1;
    for (size_t i = 0; i < lows_.size(); ++i) {
      if (low_repeats_ > 0) {
        --low_repeats_;
        continue;
      }
      uint32_t low = lows_[i].low;
      if (low == low_) {
        size_t same = 1;
        while (same < kRepeats && i + same < lows_.size() &&
               lows_[i + same].low == low) {
          ++same;
        }
        bool is_end = i + same == lows_.size();
        bool &same_low = chunk_.steps[lows_[i].step].same_low;
        same_low = Bit(same_low, kSameLow,
                       {static_cast<uint32_t>(same) * 2 + (is_end ? 1U : 0U)});
        if (same_low) {
          ++counts_[kLowCounts + kRar3SameLowSymbol];
          low_repeats_ = kRar3SameLowRepeats;
          continue;
        }
      }
      low_ = low;
      ++counts_[kLowCounts + low];
    }
    lows_.clear();
  }

  // Lengths of a code whose symbols come so often. `code` is which it is.
  void CodeLengths(std::span<const uint32_t> counts, uint32_t code,
                   std::span<uint8_t> lengths) {
    std::array<uint8_t, kRar3MainSymbols> room;
    std::span<uint8_t> foreseen = std::span(room).first(lengths.size());
    uint32_t order = orders_[code];
    if (!coder_.reads()) {
      std::ptrdiff_t least = -1;
      for (uint32_t i = 0; i < kRar3Orders; ++i) {
        uint32_t other = (orders_[code] + i) % kRar3Orders;
        Rar3HuffmanLengths(counts, other, kRar3LongestCode, foreseen);
        std::ptrdiff_t wrong = 0;
        for (size_t j = 0; j < lengths.size(); ++j) {
          if (lengths[j] != foreseen[j]) ++wrong;
        }
        if (least < 0 || wrong < least) {
          least = wrong;
          order = other;
        }
        if (wrong == 0) break;
      }
    }
    bool high = Bit((order & 2) != 0, kOrder, {code * 32 + orders_[code] * 4});
    bool low = Bit((order & 1) != 0, kOrder,
                   {code * 32 + orders_[code] * 4 + (high ? 2U : 1U)});
    order = (high ? 2U : 0U) + (low ? 1U : 0U);
    orders_[code] = order;
    Rar3HuffmanLengths(counts, order, kRar3LongestCode, foreseen);
    bool all = !coder_.reads() && absl::c_equal(lengths, foreseen);
    if (Bit(all, kAllLengths, {code})) {
      absl::c_copy(foreseen, lengths.begin());
      return;
    }
    bool was_right = true;
    for (size_t i = 0; i < lengths.size(); ++i) {
      bool is_right = Bit(lengths[i] == foreseen[i], kOneLength,
                          {code * 256 + foreseen[i] * 2 + (was_right ? 1U : 0U),
                           code * 256 + Log(counts[i])});
      lengths[i] = is_right ? foreseen[i]
                            : static_cast<uint8_t>(coder_.Bits(lengths[i], 4));
      was_right = is_right;
    }
  }

  absl::Status CodeHeader(Rar3LzHeader &header) {
    header.padding = CodePadding(coder_, header.padding);
    std::span<const uint32_t> counts = counts_;
    std::span<uint8_t> lengths = header.lengths;
    uint32_t code = 0;
    for (size_t size : {kRar3MainSymbols, kRar3DistanceSymbols,
                        kRar3LowDistanceSymbols, kRar3LengthSymbols}) {
      CodeLengths(counts.first(size), code++, lengths.first(size));
      counts = counts.subspan(size);
      lengths = lengths.subspan(size);
    }
    bool keep = !header.spelling.empty() && header.spelling[0].value != 0;
    keep = Bit(keep, kKeep, {0});
    std::vector<Rar3LengthRun> runs =
        Rar3LengthRuns(header.lengths, lengths_, keep);
    lengths_ = header.lengths;

    Rar3RunCode run_code = {};
    std::vector<Rar3Bits> usual;
    bool is_usual = false;
    if (!coder_.reads()) {
      run_code = RunCodeOf(header.spelling);
      is_usual = SpellRar3Lengths(keep, run_code, runs, usual) &&
                 usual == header.spelling;
    }
    if (Bit(is_usual, kUsualSpelling, {0})) {
      std::array<uint32_t, kRar3CodeLengthSymbols> run_counts = {};
      for (Rar3LengthRun run : runs) ++run_counts[run.symbol];
      CodeLengths(run_counts, code, run_code);
      return SpellRar3Lengths(keep, run_code, runs, header.spelling)
                 ? absl::OkStatus()
                 : Damaged();
    }
    constexpr size_t kMostSpellings = 1024;
    uint32_t count = coder_.Number(
        static_cast<uint32_t>(header.spelling.size()), kSpellings, 0);
    if (count > kMostSpellings) return Damaged();
    header.spelling.resize(count);
    for (Rar3Bits &bits : header.spelling) {
      bits.count = coder_.Bits(bits.count, 4);
      bits.value = coder_.Bits(bits.value, bits.count);
    }
    return absl::OkStatus();
  }

  // The lengths at the beginning of a spelling, as SpellRar3Lengths writes
  // them. Another way to say them is found out by comparing.
  static Rar3RunCode RunCodeOf(std::span<const Rar3Bits> spelling) {
    Rar3RunCode code = {};
    size_t next = 1;
    for (size_t i = 0; i < code.size() && next < spelling.size(); ++i) {
      uint32_t length = spelling[next++].value;
      if (length == 15 && next < spelling.size()) {
        uint32_t zeros = spelling[next++].value;
        if (zeros > 0) {
          i += zeros + 1;
          continue;
        }
      }
      code[i] = static_cast<uint8_t>(length);
    }
    return code;
  }

  static constexpr size_t kLowCounts = kRar3MainSymbols + kRar3DistanceSymbols;
  struct Low {
    size_t step = 0;
    uint32_t low = 0;
  };

  ChoiceCoder &coder_;
  std::span<const uint8_t> bytes_;
  Rar3Chunk &chunk_;
  Rar3MatchFinder finder_;
  size_t place_ = 0;
  // Where the first file that a match may reach begins.
  size_t first_ = 0;
  // How many bytes before that a match may reach too, which are not there.
  size_t unseen_ = 0;
  size_t member_end_ = 0;
  size_t member_end_event_ = 0;
  size_t next_step_ = 0;
  size_t next_header_ = 0;

  std::array<uint32_t, 4> distances_ = {};
  uint32_t length_ = 0;
  uint32_t last_steps_ = 0;
  Found here_;
  Found next_;

  // Of the block.
  Rar3LzHeader *header_ = nullptr;
  std::array<uint32_t, kRar3AllSymbols> counts_ = {};
  std::vector<Low> lows_;
  uint32_t low_ = 0;
  int low_repeats_ = 0;
  // Of the last one.
  Rar3Lengths lengths_ = {};
  std::array<uint32_t, 5> orders_ = {};
};

struct Parts {
  std::span<const uint8_t> outline;
  std::span<const uint8_t> steps;
};
absl::StatusOr<Parts> PartsOf(std::span<const uint8_t> stored) {
  if (stored.size() < kSizeBytes) return Damaged();
  uint64_t size = 0;
  for (size_t i = kSizeBytes; i > 0; --i) size = size << 8 | stored[i - 1];
  stored = stored.subspan(kSizeBytes);
  if (size > stored.size()) return Damaged();
  return Parts{.outline = stored.first(size), .steps = stored.subspan(size)};
}

absl::Status DecodeOutline(std::span<const uint8_t> outline, const Rar3Raw &raw,
                           Rar3Chunk &chunk) {
  ChoiceCoder coder(kOutlineTable, outline);
  return OutlineCoder(coder, raw, chunk).Code();
}

}  // namespace

uint32_t Rar3PpmdRunAt(std::span<const uint8_t> bytes, size_t place,
                       size_t first, size_t end) {
  constexpr uint32_t kMost = kRar3PpmdRunLength + 255;
  if (place == first) return 0;
  end = std::min<size_t>(end, place + kMost);
  size_t next = place;
  while (next < end && bytes[next] == bytes[place - 1]) ++next;
  auto length = static_cast<uint32_t>(next - place);
  return length < kRar3PpmdRunLength ? 0 : length;
}

std::vector<uint8_t> EncodeRar3Chunk(const Rar3Chunk &chunk,
                                     const Rar3Raw &raw) {
  // The coders take it by reference to fill it when they read.
  Rar3Chunk copy = chunk;
  std::vector<uint8_t> stored(kSizeBytes);
  ChoiceCoder outline_coder(kOutlineTable);
  absl::Status status = OutlineCoder(outline_coder, raw, copy).Code();
  std::vector<uint8_t> outline = outline_coder.Finish();
  for (size_t i = 0; i < kSizeBytes; ++i) {
    stored[i] = static_cast<uint8_t>(uint64_t{outline.size()} >> (8 * i));
  }
  stored.insert(stored.end(), outline.begin(), outline.end());
  // The caller finds that the packed bytes do not come out as they were.
  if (!status.ok()) {
    bedrock::LogIfFailed(status, "A chunk of RAR 3 cannot be written");
    return stored;
  }
  ChoiceCoder steps_coder(kStepsTable);
  bedrock::LogIfFailed(StepsCoder(steps_coder, raw, copy).Code(),
                       "The steps of a chunk of RAR 3 cannot be written");
  std::vector<uint8_t> steps = steps_coder.Finish();
  stored.insert(stored.end(), steps.begin(), steps.end());
  return stored;
}

absl::StatusOr<Rar3Chunk> DecodeRar3Chunk(std::span<const uint8_t> stored,
                                          const Rar3Raw &raw) {
  ASSIGN_OR_RETURN(Parts parts, PartsOf(stored));
  Rar3Chunk chunk;
  RETURN_IF_ERROR(DecodeOutline(parts.outline, raw, chunk));
  ChoiceCoder coder(kStepsTable, parts.steps);
  RETURN_IF_ERROR(StepsCoder(coder, raw, chunk).Code());
  return chunk;
}

absl::StatusOr<Rar3Chunk> DecodeRar3Outline(std::span<const uint8_t> stored,
                                            const Rar3Raw &raw) {
  ASSIGN_OR_RETURN(Parts parts, PartsOf(stored));
  Rar3Chunk chunk;
  RETURN_IF_ERROR(DecodeOutline(parts.outline, raw, chunk));
  return chunk;
}

}  // namespace refold

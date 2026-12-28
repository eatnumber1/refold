// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace refold {
namespace {

// How fast weights learn in the long run, of 65,536.
constexpr int32_t kSlowRate = 131;
static_assert(kSlowRate <= kMostSlowRate);

// From how many bytes each match is looked for.
constexpr std::array<size_t, 3> kLeastMatches = {5, 12, 24};
constexpr uint32_t kMostMatch = 65'535;

// The rows of the mixers: what each bit's weights hang on.
constexpr size_t kHashedRows = 4096;
constexpr std::array<size_t, 17> kRows = {size_t{256} * 3,
                                          size_t{256} * 8,
                                          size_t{256} * 8,
                                          size_t{8} * 3 * 8,
                                          size_t{256} * 8,
                                          size_t{64} * 8,
                                          size_t{256} * 8,
                                          size_t{256} * 8,
                                          size_t{256} * 8,
                                          size_t{256} * 3,
                                          kHashedRows,
                                          kHashedRows,
                                          kHashedRows,
                                          kHashedRows,
                                          size_t{12} * 4 * 4 * 8,
                                          1,
                                          8};
constexpr std::array<size_t, 4> kLastRows = {
    256, size_t{8} * 8, size_t{256} * 8, size_t{12} * 4 * 4 * 8};

uint32_t RowOf(uint64_t hashed) {
  return static_cast<uint32_t>((hashed * 0x9E37'79B9'7F4A'7C15) >> 52);
}

// Of a number of opinions: so many that they fill vectors.
size_t Filled(size_t opinions) { return (opinions + 7) / 8 * 8; }

uint16_t RateOf(uint32_t count) { return kGeneralTables.rates[count]; }

// Steps of a match's length, of 64.
uint32_t StepOfLength(uint32_t length) {
  if (length < 16) return length;
  if (length < 32) return 16 + (length - 16) / 4;
  if (length < 64) return 20 + (length - 32) / 8;
  if (length < 512) return 24 + (length - 64) / 64;
  return std::min(63U, 31 + (length - 512) / 2048);
}

}  // namespace

GeneralModel::Mixer::Mixer(size_t rows, size_t opinions, int32_t first)
    : opinions_(opinions), weights_(rows * opinions, first), used_(rows) {}

int32_t GeneralModel::Mixer::Mix(size_t row,
                                 std::span<const int32_t> opinions) {
  row_ = row;
  std::span<const int32_t> weights =
      std::span(weights_).subspan(row * opinions_, opinions_);
  int32_t sum = 0;
  for (size_t i = 0; i < opinions_; ++i) {
    sum += WeighedLogit(opinions[i], weights[i]);
  }
  int32_t logit = ClampedLogit(sum >> 6);
  chance_ = ChanceOfLogit(logit);
  return logit;
}

void GeneralModel::Mixer::Learn(bool bit, std::span<const int32_t> opinions,
                                bool faster_first) {
  uint32_t &used = used_[row_];
  int32_t rate = faster_first ? WeightRate(kSlowRate, used) : kSlowRate;
  used = std::min(used + 1, kMostUsed);
  int32_t force = WeightForce(bit, chance_, rate);
  if (force == 0) return;
  std::span<int32_t> weights =
      std::span(weights_).subspan(row_ * opinions_, opinions_);
  for (size_t i = 0; i < opinions_; ++i) {
    weights[i] = LearnedWeight(weights[i], opinions[i], force);
  }
}

GeneralModel::Correction::Correction(size_t contexts) {
  steps_.reserve(contexts * kSteps);
  for (size_t i = 0; i < contexts * kSteps; ++i) {
    auto step = static_cast<int32_t>(i % kSteps);
    steps_.emplace_back(ChanceOfLogit((step - 16) * 128));
  }
}

uint16_t GeneralModel::Correction::Correct(size_t context, int32_t logit) {
  auto place = static_cast<uint32_t>(std::clamp(logit, -2047, 2047) + 2048);
  uint32_t rest = place % 128;
  size_t step = context * kSteps + place / 128;
  nearest_ = rest >= 64 ? step + 1 : step;
  return static_cast<uint16_t>((steps_[step].chance() * (128 - rest) +
                                steps_[step + 1].chance() * rest) >>
                               7);
}

void GeneralModel::Correction::Learn(bool bit) {
  constexpr uint16_t kRate = 64;
  steps_[nearest_].Learn(bit, kRate, 0);
}

GeneralModel::GeneralModel(const Options &options)
    : history_(options.size),
      table_bits_(
          std::clamp(options.table_bits, kFewestTableBits, kMostTableBits)) {
  size_t count = std::min(options.contexts.size(), kMostContexts);
  memories_.resize(count);
  for (size_t i = 0; i < count; ++i) {
    Memory &memory = memories_[i];
    memory.context = options.contexts[i];
    for (size_t kind = 0; kind < kRunKinds; ++kind) {
      memory.runs[kind] = LearnedChance(kind % 2 == 0 ? 15'000 : 50'000);
    }
    for (size_t kind = 0; kind < kSeenKinds; ++kind) {
      memory.kinds[kind] = LearnedChance(FirstChanceOfKind(kind));
    }
  }
  lines_.resize(size_t{1} << table_bits_);

  auto match_bits = std::clamp<uint32_t>(
      static_cast<uint32_t>(std::bit_width(options.size)), 10, 24);
  for (size_t i = 0; i < matches_.size(); ++i) {
    matches_[i].least = kLeastMatches[i];
    matches_[i].places.resize(size_t{1} << match_bits);
    for (size_t j = 0; j < matches_[i].chances.size(); ++j) {
      matches_[i].chances[j] = LearnedChance(j % 2 == 0 ? 5'000 : 60'000);
    }
  }

  size_t opinions = Filled(2 * count + 2 * matches_.size() + 1);
  static_assert(2 * kMostContexts + 16 <= kMostOpinionsOfBit);
  opinions_.resize(opinions);
  auto first = static_cast<int32_t>(
      kWeightOne * 3 / 5 / static_cast<int32_t>(std::max<size_t>(count, 1)));
  for (size_t rows : kRows) mixers_.emplace_back(rows, opinions, first);
  mixed_.resize(Filled(kRows.size()));
  for (size_t rows : kLastRows) {
    last_mixers_.emplace_back(rows, mixed_.size(),
                              kWeightOne / static_cast<int32_t>(kRows.size()));
  }
  for (int i = 0; i < 2; ++i) corrections_.emplace_back(size_t{1} << 16);
}

GeneralModel::Line &GeneralModel::FindLine(uint32_t hash) {
  auto check = static_cast<uint16_t>(hash * 0x2545'F491U >> 16 | 1);
  size_t place = hash >> (32 - table_bits_);
  // The one of four neighbours that was used least goes.
  Line *least = &lines_[place];
  for (size_t i = 0; i < 4; ++i) {
    Line &line = lines_[place ^ i];
    if (line.check == check) return line;
    if (line.bits[0].count < least->bits[0].count) least = &line;
  }
  *least = Line();
  least->check = check;
  return *least;
}

void GeneralModel::FindMatches() {
  std::span<const uint8_t> bytes = history_.bytes();
  size_t size = bytes.size();
  for (Match &match : matches_) {
    if (size < match.least) continue;
    uint32_t hash = 0;
    for (size_t i = 1; i <= match.least; ++i) {
      hash = (hash + bytes[size - i] + 1) * 0x2F0B'4C47U;
    }
    auto bits = static_cast<uint32_t>(std::countr_zero(match.places.size()));
    uint32_t &place = match.places[hash >> (32 - bits)];
    if (match.length == 0 && place != 0) {
      match.at = place;
      uint32_t length = 0;
      while (length < kMostMatch && length < match.at &&
             bytes[match.at - 1 - length] == bytes[size - 1 - length]) {
        ++length;
      }
      // Fewer are chance.
      match.length = length < match.least / 2 ? 0 : length;
    }
    place = static_cast<uint32_t>(size);
  }
}

void GeneralModel::BeginByte() {
  for (size_t i = 0; i < memories_.size(); ++i) {
    // Each has numbers of its own.
    uint64_t hash =
        (history_.HashOf(memories_[i].context) + i + 1) * 0x9E37'79B9'7F4A'7C15;
    memories_[i].hash = static_cast<uint32_t>(hash >> 32);
  }
  FindMatches();
}

void GeneralModel::BeginHalf() {
  std::array<uint32_t, kMostContexts> hashes;
  for (size_t i = 0; i < memories_.size(); ++i) {
    uint32_t hash = memories_[i].hash + begun_ * 0x9E37'79B1U;
    hash ^= hash >> 15;
    hash *= 0x85EB'CA6BU;
    hash ^= hash >> 13;
    hashes[i] = hash;
    // Memory is slow, and all of these can be on their way at once.
    __builtin_prefetch(&lines_[hash >> (32 - table_bits_)]);
  }
  for (size_t i = 0; i < memories_.size(); ++i) {
    memories_[i].line = &FindLine(hashes[i]);
    if (left_ == 8) memories_[i].first = memories_[i].line;
  }
}

void GeneralModel::ForeseeFromContexts() {
  // The bits of this half, behind a 1.
  uint32_t bits = (7 - (left_ - 1)) % 4;
  size_t place = (size_t{1} << bits) - 1 + (begun_ & ((1U << bits) - 1));
  sure_ = 0;
  for (size_t i = 0; i < memories_.size(); ++i) {
    Memory &memory = memories_[i];
    memory.run = nullptr;
    memory.kind = nullptr;
    int32_t of_run = 0;
    const Line &first = *memory.first;
    // The lines of two contexts may be one, so there may be no run by now.
    if (first.run != 0 && (first.byte | 256U) >> left_ == begun_) {
      uint32_t bit = first.byte >> (left_ - 1) & 1;
      memory.run =
          &memory.runs[(std::min<size_t>(first.run, 15) * 8 + (left_ - 1)) * 2 +
                       bit];
      of_run = LogitOfChance(memory.run->chance());
    }
    int32_t of_kind = 0;
    const SeenBits &seen = memory.line->bits[place];
    if (seen.count != 0) {
      ++sure_;
      memory.kind = &memory.kinds[KindOfSeen(seen, LogitOfChance(seen.chance))];
      of_kind = LogitOfChance(memory.kind->chance());
    }
    opinions_[2 * i] = of_run;
    opinions_[2 * i + 1] = of_kind;
  }
}

void GeneralModel::ForeseeFromMatches() {
  matched_ = 0;
  match_step_ = 0;
  size_t at = 2 * memories_.size();
  for (Match &match : matches_) {
    match.chance = nullptr;
    int32_t logit = 0;
    int32_t part = 0;
    if (match.length != 0) {
      uint32_t byte = history_.bytes()[match.at] | 256U;
      if (byte >> left_ == begun_) {
        match.bit = (byte >> (left_ - 1) & 1) != 0;
        uint32_t step = StepOfLength(match.length);
        match.chance = &match.chances[step * 2 + (match.bit ? 1 : 0)];
        logit = LogitOfChance(match.chance->chance());
        part = (match.chance->chance() - (1 << 15)) >> 5;
        matched_ = match.bit ? 2 : 1;
        match_step_ = std::max(match_step_, std::min(7U, 1 + step / 5));
      } else {
        match.length = 0;
      }
    }
    opinions_[at++] = logit;
    opinions_[at++] = part;
  }
  // One that never changes.
  opinions_[at] = 256;
}

uint16_t GeneralModel::Mix() {
  uint64_t last = history_.last();
  uint32_t left = left_ - 1;
  size_t record = history_.short_record();
  auto by_byte = [&](uint64_t byte) {
    return static_cast<size_t>(byte & 0xFF) * 8 + left;
  };
  auto count_of = [&](size_t i) -> uint32_t {
    if (i >= memories_.size()) return 0;
    // As ForeseeFromContexts saw it.
    uint32_t bits = (7 - left) % 4;
    size_t place = (size_t{1} << bits) - 1 + (begun_ & ((1U << bits) - 1));
    return memories_[i].line->bits[place].count;
  };
  // The first contexts are of more and more of the last bytes: how many of them
  // were seen before, and how often two of them.
  size_t longest = 0;
  for (size_t i = 0; i < 11; ++i) {
    if (count_of(i) != 0) longest = i + 1;
  }
  uint32_t one = std::min(3U, count_of(1) / 4);
  uint32_t three = count_of(3);
  three = three == 0 ? 0 : std::min(3U, 1 + three / 4);
  size_t by_order = ((longest * 4 + one) * 4 + three) * 8 + left;
  uint64_t shape = (history_.shape() & 0xFF'FFFF) * 0x9E37'79B1;

  std::array<size_t, kRows.size()> rows = {
      begun_ + size_t{256} * matched_,
      by_byte(last),
      by_byte(last >> 8),
      (size_t{match_step_} * 3 + matched_) * 8 + left,
      by_byte(history_.Back(record)),
      std::min<size_t>(sure_, 63) * 8 + left,
      by_byte(history_.bytes().size() % record),
      by_byte(last >> 16),
      by_byte(shape >> 24),
      std::min<size_t>(history_.line_column(), 255) * 3 + matched_,
      RowOf((last & 0xFFFF) * 256 + begun_),
      RowOf((last & 0xFF00) * 256 + begun_ + 1),
      RowOf(history_.word() * uint64_t{256} + begun_),
      RowOf(history_.above_in_line() * uint64_t{256} + begun_ + 77),
      by_order,
      0,
      left};
  for (size_t i = 0; i < rows.size(); ++i) {
    mixed_[i] = mixers_[i].Mix(rows[i], opinions_);
  }
  std::array<size_t, kLastRows.size()> last_rows = {
      begun_, size_t{match_step_} * 8 + left, by_byte(last), by_order};
  int32_t sum = 0;
  for (size_t i = 0; i < last_rows.size(); ++i) {
    sum += last_mixers_[i].Mix(last_rows[i], mixed_);
  }
  int32_t logit = sum / static_cast<int32_t>(last_rows.size());

  uint32_t chance = 2U * ChanceOfLogit(logit);
  chance += corrections_[0].Correct(begun_ | (last & 0xFF) << 8, logit);
  uint64_t hashed = ((last & 0xFF'FFFF) * 256 + begun_) * 0x9E37'79B9'7F4A'7C15;
  chance += corrections_[1].Correct(hashed >> 48, logit);
  return static_cast<uint16_t>(std::max(chance / 4, 1U));
}

uint16_t GeneralModel::Foresee() {
  if (left_ == 8) BeginByte();
  if (left_ % 4 == 0) BeginHalf();
  ForeseeFromContexts();
  ForeseeFromMatches();
  return Mix();
}

void GeneralModel::EndByte() {
  auto byte = static_cast<uint8_t>(begun_);
  for (Match &match : matches_) {
    if (match.length == 0) continue;
    match.length = std::min(match.length + 1, kMostMatch);
    ++match.at;
  }
  for (Memory &memory : memories_) {
    Line &first = *memory.first;
    if (first.run != 0 && first.byte == byte) {
      if (first.run < 255) ++first.run;
    } else {
      first.byte = byte;
      first.run = 1;
    }
  }
  history_.Add(byte);
  begun_ = 1;
  left_ = 8;
}

void GeneralModel::Learn(bool bit) {
  for (Mixer &mixer : mixers_) mixer.Learn(bit, opinions_, true);
  for (Mixer &mixer : last_mixers_) mixer.Learn(bit, mixed_, false);
  for (Correction &correction : corrections_) correction.Learn(bit);
  uint32_t bits = (7 - (left_ - 1)) % 4;
  size_t place = (size_t{1} << bits) - 1 + (begun_ & ((1U << bits) - 1));
  for (Memory &memory : memories_) {
    if (memory.run != nullptr) {
      memory.run->Learn(bit, RateOf(memory.run->count()), 1'000);
    }
    if (memory.kind != nullptr) {
      memory.kind->Learn(bit, RateOf(memory.kind->count()), 255);
    }
    SeenBits &seen = memory.line->bits[place];
    seen.Learn(bit, RateOf(std::min<uint32_t>(seen.count, 250)));
  }
  for (Match &match : matches_) {
    if (match.chance == nullptr) continue;
    match.chance->Learn(bit, RateOf(match.chance->count()), 1'000);
    if (match.bit != bit) match.length = 0;
  }
  begun_ = begun_ << 1 | (bit ? 1U : 0U);
  if (--left_ == 0) EndByte();
}

}  // namespace refold

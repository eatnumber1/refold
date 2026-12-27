// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_cabac.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace refold {
namespace {

// rangeTabLPS (table 9-44): how much of the range the less likely value gets,
// by pStateIdx and by bits 6 and 7 of the range.
constexpr std::array<std::array<uint8_t, 4>, 63> kLessLikelyRange = {{
    {128, 176, 208, 240}, {128, 167, 197, 227}, {128, 158, 187, 216},
    {123, 150, 178, 205}, {116, 142, 169, 195}, {111, 135, 160, 185},
    {105, 128, 152, 175}, {100, 122, 144, 166}, {95, 116, 137, 158},
    {90, 110, 130, 150},  {85, 104, 123, 142},  {81, 99, 117, 135},
    {77, 94, 111, 128},   {73, 89, 105, 122},   {69, 85, 100, 116},
    {66, 80, 95, 110},    {62, 76, 90, 104},    {59, 72, 86, 99},
    {56, 69, 81, 94},     {53, 65, 77, 89},     {51, 62, 73, 85},
    {48, 59, 69, 80},     {46, 56, 66, 76},     {43, 53, 63, 72},
    {41, 50, 59, 69},     {39, 48, 56, 65},     {37, 45, 54, 62},
    {35, 43, 51, 59},     {33, 41, 48, 56},     {32, 39, 46, 53},
    {30, 37, 43, 50},     {29, 35, 41, 48},     {27, 33, 39, 45},
    {26, 31, 37, 43},     {24, 30, 35, 41},     {23, 28, 33, 39},
    {22, 27, 32, 37},     {21, 26, 30, 35},     {20, 24, 29, 33},
    {19, 23, 27, 31},     {18, 22, 26, 30},     {17, 21, 25, 28},
    {16, 20, 23, 27},     {15, 19, 22, 25},     {14, 18, 21, 24},
    {14, 17, 20, 23},     {13, 16, 19, 22},     {12, 15, 18, 21},
    {12, 14, 17, 20},     {11, 14, 16, 19},     {11, 13, 15, 18},
    {10, 12, 15, 17},     {10, 12, 14, 16},     {9, 11, 13, 15},
    {9, 11, 12, 14},      {8, 10, 12, 14},      {8, 9, 11, 13},
    {7, 9, 11, 12},       {7, 9, 10, 12},       {7, 8, 10, 11},
    {6, 8, 9, 11},        {6, 7, 9, 10},        {6, 7, 8, 9},
}};

// transIdxLPS (table 9-45): pStateIdx after the less likely value.
constexpr std::array<uint8_t, 63> kAfterLessLikely = {
    0,  0,  1,  2,  2,  4,  4,  5,  6,  7,  8,  9,  9,  11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38};

// What the proof takes for granted of the table: both values have at least 2 of
// each range that a place in it is for.
consteval bool LeavesBothValuesARange() {
  for (const std::array<uint8_t, 4> &row : kLessLikelyRange) {
    for (uint32_t i = 0; i < 4; ++i) {
      if (row[i] < 2 || row[i] + 2 > 256 + 64 * i) return false;
    }
  }
  return true;
}
static_assert(LeavesBothValuesARange());

uint32_t LessLikelyRange(CabacContext context, uint32_t range) {
  return kLessLikelyRange[context >> 1][range >> 6 & 3];
}

CabacContext After(CabacContext context, bool likely) {
  if (likely) {
    return context < 124 ? static_cast<CabacContext>(context + 2) : context;
  }
  // In the least certain state the two values change places.
  if (context < 2) return context ^ 1;
  return static_cast<CabacContext>(kAfterLessLikely[context >> 1] << 1 |
                                   (context & 1));
}

// The range has 9 bits, the first of them set, between two steps.
uint32_t MissingBits(uint32_t range) {
  return static_cast<uint32_t>(std::countl_zero(range)) - 23;
}

void Renormalize(CabacReaderState &state) {
  uint32_t missing = MissingBits(state.range);
  state.range <<= missing;
  state.ahead -= missing;
}

void Renormalize(CabacWriterState &state) {
  uint32_t missing = MissingBits(state.range);
  state.range <<= missing;
  state.low <<= missing;
  state.bits += missing;
}

// Whether the offset is in the upper part of the range, over `state.range`.
// Leaves the offset within the part that it is in.
bool TakeUpper(CabacReaderState &state) {
  uint64_t lower = uint64_t{state.range} << state.ahead;
  if (state.value < lower) return false;
  state.value -= lower;
  return true;
}

}  // namespace

bool ReadCabacDecision(CabacReaderState &state, CabacContext &context) {
  bool likely = ReadCabacPart(state, LessLikelyRange(context, state.range));
  bool bit = ((context & 1) != 0) == likely;
  context = After(context, likely);
  return bit;
}

bool ReadCabacPart(CabacReaderState &state, uint32_t less_likely) {
  state.range -= less_likely;
  bool likely = !TakeUpper(state);
  if (!likely) state.range = less_likely;
  Renormalize(state);
  return likely;
}

bool ReadCabacBypass(CabacReaderState &state) {
  --state.ahead;
  return TakeUpper(state);
}

bool ReadCabacTerminate(CabacReaderState &state) {
  state.range -= 2;
  if (TakeUpper(state)) return true;
  Renormalize(state);
  return false;
}

void WriteCabacDecision(CabacWriterState &state, CabacContext &context,
                        bool bit) {
  bool likely = bit == ((context & 1) != 0);
  WriteCabacPart(state, LessLikelyRange(context, state.range), likely);
  context = After(context, likely);
}

void WriteCabacPart(CabacWriterState &state, uint32_t less_likely,
                    bool likely) {
  state.range -= less_likely;
  if (!likely) {
    state.low += state.range;
    state.range = less_likely;
  }
  Renormalize(state);
}

void WriteCabacBypass(CabacWriterState &state, bool bit) {
  state.low <<= 1;
  ++state.bits;
  if (bit) state.low += state.range;
}

void WriteCabacTerminate(CabacWriterState &state, bool bit) {
  state.range -= 2;
  if (!bit) return Renormalize(state);
  // The last bit is the stop bit.
  state.low = (state.low + state.range) | 1;
}

CabacBytes TakeCabacByte(CabacWriterState &state) {
  state.bits -= 8;
  uint64_t top = state.low >> state.bits;
  state.low &= (uint64_t{1} << state.bits) - 1;
  if (state.has_pending && top == 0xFF) {
    ++state.run;
    return {};
  }
  uint8_t carry = top > 0xFF ? 1 : 0;
  CabacBytes bytes = {.any = state.has_pending,
                      .first = static_cast<uint8_t>(state.pending + carry),
                      .run = state.run,
                      .rest = static_cast<uint8_t>(0xFF + carry)};
  state.has_pending = true;
  state.pending = static_cast<uint8_t>(top);
  state.run = 0;
  return bytes;
}

void CabacReader::Fill() {
  if (state_.ahead >= kCabacStepBits) return;
  while (state_.ahead <= 40) {
    uint8_t next = at_ < data_.size() ? data_[at_] : uint8_t{0};
    ++at_;
    state_.value = state_.value << 8 | next;
    state_.ahead += 8;
  }
  // The offset begins with the first 9 bits.
  if (!started_) state_.ahead -= 9;
  started_ = true;
}

void CabacWriter::Terminate(bool bit) {
  WriteCabacTerminate(state_, bit);
  if (!bit) return Drain();
  uint32_t padding = (8 - state_.bits % 8) % 8;
  state_.low <<= padding;
  state_.bits += padding;
  while (state_.bits > 0) Put(TakeCabacByte(state_));
  Put({.any = true, .first = state_.pending, .run = state_.run, .rest = 0xFF});
}

void CabacWriter::Put(const CabacBytes &bytes) {
  if (!bytes.any) return;
  out_.push_back(bytes.first);
  out_.insert(out_.end(), bytes.run, bytes.rest);
}

}  // namespace refold

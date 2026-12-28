// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar3_encoder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/absl_check.h"
#include "bedrock/span_of.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/sdk.h"

extern "C" {
// Of the patched encoder (third_party/lzma_sdk/ppmd7a_encoder.patch).
void Ppmd7a_Init_RangeEnc(CPpmd7 *p);
void Ppmd7a_Flush_RangeEnc(CPpmd7 *p);
void Ppmd7a_EncodeSymbol(CPpmd7 *p, int symbol);
}

namespace refold {
namespace {

constexpr std::array<size_t, 4> kSymbols = {299, 60, 17, 28};
constexpr size_t kAllSymbols = 299 + 60 + 17 + 28;
constexpr size_t kWindow = size_t{4} << 20;
constexpr size_t kLongestCode = 15;

constexpr std::array<uint32_t, 28> kLengthBits = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
                                                  1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                                                  4, 4, 4, 4, 5, 5, 5, 5};

uint32_t DistanceBits(size_t symbol) {
  if (symbol < 4) return 0;
  if (symbol < 34) return static_cast<uint32_t>(symbol / 2 - 1);
  return symbol < 48 ? 16 : 18;
}

struct Coded {
  uint32_t symbol = 0;
  uint32_t rest = 0;
  uint32_t bits = 0;
};

// The symbol whose values, which follow those of the one before it, have
// `value`, and which of them it is.
template <typename BitsOf>
Coded Encode(size_t value, BitsOf bits_of) {
  size_t begin = 0;
  for (uint32_t symbol = 0;; ++symbol) {
    uint32_t bits = bits_of(symbol);
    if (value < begin + (size_t{1} << bits)) {
      return {.symbol = symbol,
              .rest = static_cast<uint32_t>(value - begin),
              .bits = bits};
    }
    begin += size_t{1} << bits;
  }
}

Coded EncodeLength(size_t value) {
  return Encode(value, [](uint32_t symbol) { return kLengthBits.at(symbol); });
}

uint8_t ByteAt(std::string_view bytes, size_t place) {
  return static_cast<uint8_t>(bytes[place]);
}

uint32_t Load32(std::string_view bytes, size_t place) {
  uint32_t value = 0;
  for (size_t i = 0; i < 4; ++i) {
    value |= uint32_t{ByteAt(bytes, place + i)} << (8 * i);
  }
  return value;
}

void Store32(std::string &bytes, size_t place, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) {
    bytes[place + i] = static_cast<char>(value >> (8 * i));
  }
}

uint32_t Crc32Of(std::string_view bytes) {
  Crc32 crc32;
  crc32.Update(bedrock::BlobOf(bytes));
  return crc32.value();
}

// Bytes that a decoder takes for the program of RAR's with this checksum and
// size, as all of them do: they know no program by its contents. The first byte
// is the exclusive or of the others.
std::string Program(uint32_t crc32, size_t size) {
  // What the bits of the last bytes change is the same whatever the others are.
  constexpr size_t kFree = 6;
  constexpr size_t kUnknowns = 8 * kFree;
  auto check = [](const std::string &bytes) {
    uint8_t all = 0;
    for (char byte : bytes) all ^= static_cast<uint8_t>(byte);
    return uint64_t{Crc32Of(bytes)} << 8 | all;
  };
  std::string program(size, 'p');
  uint64_t missing = check(program) ^ uint64_t { crc32 } << 8;
  // Each row is what some set of the bits changes, and the set.
  std::vector<std::pair<uint64_t, uint64_t>> rows;
  for (size_t bit = 0; bit < kUnknowns; ++bit) {
    std::string changed = program;
    changed[size - 1 - bit / 8] ^= static_cast<char>(1 << bit % 8);
    std::pair<uint64_t, uint64_t> row = {check(changed) ^ check(program),
                                         uint64_t{1} << bit};
    for (const auto &[changes, bits] : rows) {
      if ((row.first ^ changes) < row.first) {
        row.first ^= changes;
        row.second ^= bits;
      }
    }
    if (row.first != 0) rows.push_back(row);
    std::ranges::sort(rows, std::greater());
  }
  uint64_t chosen = 0;
  for (const auto &[changes, bits] : rows) {
    if ((missing ^ changes) < missing) {
      missing ^= changes;
      chosen ^= bits;
    }
  }
  ABSL_CHECK_EQ(missing, uint64_t{0});
  for (size_t bit = 0; bit < kUnknowns; ++bit) {
    if ((chosen >> bit & 1) != 0) {
      program[size - 1 - bit / 8] ^= static_cast<char>(1 << bit % 8);
    }
  }
  return program;
}

// Bits as text, which is made bytes at the end.
class BitText {
 public:
  void Add(uint32_t value, uint32_t count) {
    for (; count > 0; --count) {
      bits_.push_back((value >> (count - 1) & 1) != 0);
    }
  }
  void Number(uint32_t value) {
    if (value < 0x10) {
      Add(0, 2);
      Add(value, 4);
    } else if (value < 0x100) {
      Add(1, 2);
      Add(value, 8);
    } else if (value >= 0xFFFF'FF00) {
      Add(1, 2);
      Add(0, 4);
      Add(value & 0xFF, 8);
    } else if (value < 0x1'0000) {
      Add(2, 2);
      Add(value, 16);
    } else {
      Add(3, 2);
      Add(value, 32);
    }
  }
  std::string Bytes() const {
    std::string bytes((bits_.size() + 7) / 8, '\0');
    for (size_t i = 0; i < bits_.size(); ++i) {
      if (bits_[i]) bytes[i / 8] |= static_cast<char>(0x80 >> i % 8);
    }
    return bytes;
  }

 private:
  std::vector<bool> bits_;
};

std::string ApplyE8(std::string_view bytes, bool jumps, uint32_t offset) {
  constexpr uint32_t kFileSize = 1U << 24;
  std::string out(bytes);
  for (size_t i = 0; i + 5 <= out.size();) {
    uint8_t opcode = ByteAt(out, i++);
    if (opcode != 0xE8 && !(jumps && opcode == 0xE9)) continue;
    uint32_t place = offset + static_cast<uint32_t>(i);
    uint32_t relative = Load32(out, i);
    uint32_t absolute = relative + place;
    if (absolute < kFileSize) {
      Store32(out, i, absolute);
    } else if (relative < kFileSize && relative >= kFileSize - place) {
      // It takes the number that the others left over.
      Store32(out, i, relative - kFileSize);
    }
    i += 4;
  }
  return out;
}

std::string ApplyItanium(std::string_view bytes, uint32_t offset) {
  std::string out(bytes);
  constexpr std::array<uint8_t, 32> kSlots = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                              0, 0, 0, 0, 0, 4, 4, 6, 6, 0, 0,
                                              7, 7, 4, 4, 0, 0, 4, 4, 0, 0};
  for (size_t bundle = 0; 16 * bundle + 21 < out.size(); ++bundle) {
    size_t begin = 16 * bundle;
    // Bits of the bundle, as a number.
    auto take = [&](size_t bit, uint32_t count) {
      return Load32(out, begin + bit / 8) >> bit % 8 & ((1U << count) - 1);
    };
    for (size_t slot = 0; slot < 3; ++slot) {
      if ((kSlots.at(take(0, 5)) >> slot & 1) == 0) continue;
      size_t bit = 41 * slot + 5;
      if (take(bit + 37, 4) != 5) continue;
      size_t field = bit + 13;
      uint32_t old = take(field, 20);
      uint32_t changed =
          (old + offset / 16 + static_cast<uint32_t>(bundle)) & 0xF'FFFF;
      size_t at = begin + field / 8;
      Store32(out, at, Load32(out, at) ^ (old ^ changed) << field % 8);
    }
  }
  return out;
}

std::string ApplyDelta(std::string_view bytes, uint32_t channels) {
  std::string out;
  for (size_t channel = 0; channel < channels; ++channel) {
    uint8_t last = 0;
    for (size_t i = channel; i < bytes.size(); i += channels) {
      out.push_back(static_cast<char>(last - ByteAt(bytes, i)));
      last = ByteAt(bytes, i);
    }
  }
  return out;
}

std::string ApplyRgb(std::string_view bytes, uint32_t stride) {
  std::string pixels(bytes);
  for (size_t i = 0; i + 2 < pixels.size(); i += 3) {
    pixels[i] = static_cast<char>(pixels[i] - pixels[i + 1]);
    pixels[i + 2] = static_cast<char>(pixels[i + 2] - pixels[i + 1]);
  }
  std::string out;
  for (size_t colour = 0; colour < 3; ++colour) {
    for (size_t i = colour; i < pixels.size(); i += 3) {
      int left = i < 3 ? 0 : ByteAt(pixels, i - 3);
      int predicted = left;
      if (i >= stride) {
        int above = ByteAt(pixels, i + 3 - stride);
        int corner = ByteAt(pixels, i - stride);
        // The nearest of the three, the first of those as near.
        int sum = left + above - corner;
        predicted =
            std::ranges::min(std::array{left, above, corner}, {},
                             [&](int one) { return std::abs(sum - one); });
      }
      out.push_back(static_cast<char>(predicted - ByteAt(pixels, i)));
    }
  }
  return out;
}

std::string ApplyAudio(std::string_view bytes, uint32_t channels) {
  auto as_signed = [](int value) {
    return static_cast<int>(static_cast<int8_t>(static_cast<uint8_t>(value)));
  };
  std::string out;
  for (size_t channel = 0; channel < channels; ++channel) {
    // As many of each as the decoder has: differences, weights and errors.
    int d1 = 0;
    int d2 = 0;
    int d3 = 0;
    int k1 = 0;
    int k2 = 0;
    int k3 = 0;
    std::array<int, 7> errors = {};
    int last = 0;
    int step = 0;
    int count = 0;
    for (size_t i = channel; i < bytes.size(); i += channels) {
      d3 = d2;
      d2 = step - d1;
      d1 = step;
      int predicted = (8 * last + k1 * d1 + k2 * d2 + k3 * d3) >> 3 & 0xFF;
      int value = ByteAt(bytes, i);
      int stored = as_signed(predicted - value);
      out.push_back(static_cast<char>(stored));
      step = as_signed(value - last);
      last = value;
      int error = stored * 8;
      std::array<int, 7> changes = {0, -d1, d1, -d2, d2, -d3, d3};
      for (size_t j = 0; j < 7; ++j) errors[j] += std::abs(error + changes[j]);
      if (count++ % 32 != 0) continue;
      auto best = std::ranges::min_element(errors) - errors.begin();
      errors = {};
      std::array<int *, 3> weights = {&k1, &k2, &k3};
      if (best == 0) continue;
      int &weight = *weights.at(static_cast<size_t>((best - 1) / 2));
      if (best % 2 == 1 && weight >= -16) --weight;
      if (best % 2 == 0 && weight < 16) ++weight;
    }
  }
  return out;
}

}  // namespace

// The flags, how many bytes follow, and those.
std::string Rar3FilterCall::Bytes() const {
  constexpr uint32_t kFar = 258;
  uint32_t flags = 0;
  BitText call;
  if (number.has_value()) {
    flags |= 0x80;
    call.Number(*number);
  }
  if (lead >= kFar) flags |= 0x40;
  call.Number(lead >= kFar ? lead - kFar : lead);
  if (length.has_value()) {
    flags |= 0x20;
    call.Number(*length);
  }
  if (!registers.empty()) {
    flags |= 0x10;
    call.Add((1U << registers.size()) - 1, 7);
    for (uint32_t value : registers) call.Number(value);
  }
  if (!program.empty()) {
    call.Number(static_cast<uint32_t>(program.size()));
    for (char byte : program) call.Add(static_cast<uint8_t>(byte), 8);
  }
  std::string bytes = call.Bytes();
  std::string start;
  if (bytes.size() < 7) {
    flags |= static_cast<uint32_t>(bytes.size()) - 1;
  } else if (bytes.size() < 7 + 256) {
    flags |= 6;
    start.push_back(static_cast<char>(bytes.size() - 7));
  } else {
    flags |= 7;
    start.push_back(static_cast<char>(bytes.size() >> 8));
    start.push_back(static_cast<char>(bytes.size()));
  }
  return static_cast<char>(flags) + start + bytes;
}

std::string Rar3Program(Rar3Filter filter) {
  switch (filter) {
    case Rar3Filter::kE8:
      return Program(0xAD576887, 53);
    case Rar3Filter::kE8E9:
      return Program(0x3CD7E57E, 57);
    case Rar3Filter::kItanium:
      return Program(0x3769893F, 120);
    case Rar3Filter::kDelta:
      return Program(0x0E06077D, 29);
    case Rar3Filter::kRgb:
      return Program(0x1C2C5DC8, 149);
    case Rar3Filter::kAudio:
      return Program(0xBC85E701, 216);
  }
}

std::string ApplyRar3Filter(Rar3Filter filter, std::string_view bytes,
                            uint32_t offset, uint32_t number) {
  switch (filter) {
    case Rar3Filter::kE8:
      return ApplyE8(bytes, false, offset);
    case Rar3Filter::kE8E9:
      return ApplyE8(bytes, true, offset);
    case Rar3Filter::kItanium:
      return ApplyItanium(bytes, offset);
    case Rar3Filter::kDelta:
      return ApplyDelta(bytes, number);
    case Rar3Filter::kRgb:
      return ApplyRgb(bytes, number);
    case Rar3Filter::kAudio:
      return ApplyAudio(bytes, number);
  }
}

Rar3Encoder::Rar3Encoder(uint32_t seed)
    : state_(seed),
      lengths_(kAllSymbols),
      output_({.interface = {.Write = &WriteByte}, .bytes = &packed_}) {
  Ppmd7_Construct(&model_);
}

Rar3Encoder::~Rar3Encoder() { Ppmd7_Free(&model_, SdkAllocator()); }

void Rar3Encoder::WriteByte(IByteOutPtr interface, Byte byte) {
  reinterpret_cast<Output *>(const_cast<IByteOut *>(interface))
      ->bytes->push_back(static_cast<char>(byte));
}

uint32_t Rar3Encoder::Random(uint32_t below) {
  // Knuth's linear congruential generator.
  state_ = state_ * 1'664'525 + 1'013'904'223;
  return (state_ >> 8) % below;
}

void Rar3Encoder::Bits(uint32_t value, uint32_t count) {
  for (; count > 0; --count) {
    if (bit_count_ % 8 == 0) packed_.push_back('\0');
    if ((value >> (count - 1) & 1) != 0) {
      packed_.back() |= static_cast<char>(0x80 >> bit_count_ % 8);
    }
    ++bit_count_;
  }
}

void Rar3Encoder::SkipToByte() { bit_count_ = 0; }

void Rar3Encoder::Begin(bool solid) {
  packed_.clear();
  bit_count_ = 0;
  if (!solid) {
    history_.clear();
    places_.clear();
    std::ranges::fill(lengths_, uint8_t{0});
    distances_ = {};
    length_ = 0;
    programs_.clear();
    has_model_ = false;
    escape_ = 2;
    codes_stay_ = false;
  }
  file_begin_ = history_.size();
  last_ = Last::kNone;
}

void Rar3Encoder::EndBlock() {
  // A file may begin within the last one's LZ.
  if (last_ == Last::kLz || (last_ == Last::kNone && codes_stay_)) {
    codes_stay_ = false;
    WriteItems({{.code = 0, .value = 256}, {.value = 1, .bits = 1}});
  } else if (last_ == Last::kPpmd) {
    PpmdSymbol(escape_);
    PpmdSymbol(0);
    Ppmd7a_Flush_RangeEnc(&model_);
  }
  SkipToByte();
}

std::string Rar3Encoder::End() {
  codes_stay_ = false;
  if (last_ == Last::kPpmd) {
    PpmdSymbol(escape_);
    PpmdSymbol(2);
    Ppmd7a_Flush_RangeEnc(&model_);
  } else if (last_ == Last::kLz) {
    codes_stay_ = codes_have_all_;
    WriteItems({{.code = 0, .value = 256},
                {.value = 0, .bits = 1},
                {.value = codes_stay_ ? 0U : 1U, .bits = 1}});
  }
  return std::exchange(packed_, {});
}

void Rar3Encoder::Add(const Rar3Block &block) {
  std::string bytes(block.contents);
  std::vector<std::string> filters;
  for (const Rar3FilterCall &call : block.calls)
    filters.push_back(call.Bytes());
  if (block.filter.has_value()) {
    std::string_view rest = block.contents.substr(block.lead);
    auto offset =
        static_cast<uint32_t>(history_.size() - file_begin_ + block.lead);
    bytes.resize(block.lead);
    bytes += ApplyRar3Filter(*block.filter, rest, offset, block.number);
    filters.push_back(FilterCall(block, rest.size()).Bytes());
  }
  if (block.ppmd) {
    AddPpmd(block, bytes, filters);
  } else {
    AddLz(bytes, filters);
  }
}

Rar3FilterCall Rar3Encoder::FilterCall(const Rar3Block &block, size_t length) {
  auto found = std::ranges::find(programs_, *block.filter);
  bool is_new = found == programs_.end();
  auto number = static_cast<uint32_t>(found - programs_.begin()) + 1;
  Rar3FilterCall call = {// 0 also stands for the first, and forgets the others.
                         .number = programs_.empty() ? 0 : number,
                         .lead = static_cast<uint32_t>(block.lead),
                         .length = static_cast<uint32_t>(length),
                         .registers = {block.number, 0},
                         .program = is_new ? Rar3Program(*block.filter) : ""};
  if (is_new) programs_.push_back(*block.filter);
  return call;
}

size_t Rar3Encoder::LengthAt(size_t place, size_t distance, size_t most) const {
  if (distance == 0 || distance > place || distance > kWindow) return 0;
  size_t length = 0;
  most = std::min(most, history_.size() - place);
  while (length < most &&
         history_[place + length] == history_[place + length - distance]) {
    ++length;
  }
  return length;
}

Rar3Encoder::Match Rar3Encoder::Find(size_t place) {
  constexpr size_t kLongest = 258;
  if (place + 3 > history_.size()) return {};
  uint32_t key = uint32_t{ByteAt(history_, place)} << 16 |
                 uint32_t{ByteAt(history_, place + 1)} << 8 |
                 ByteAt(history_, place + 2);
  auto [found, is_new] = places_.try_emplace(key, place);
  if (is_new) return {};
  Match match = {.distance = place - found->second};
  match.length = LengthAt(place, match.distance, kLongest);
  // At times, an old place stays.
  if (Random(4) > 0) found->second = place;
  return match;
}

void Rar3Encoder::AddLz(std::string_view bytes,
                        const std::vector<std::string> &filters) {
  bool goes_on = last_ == Last::kNone && codes_stay_ && Random(4) > 0;
  if (!goes_on) EndBlock();
  std::vector<Item> items;
  // Where the low bits of distances are, for the repeats below.
  std::vector<size_t> lows;
  for (const std::string &filter : filters) {
    items.push_back({.code = 0, .value = 257});
    for (char byte : filter) {
      items.push_back({.value = static_cast<uint8_t>(byte), .bits = 8});
    }
  }
  auto remember = [this](size_t place, size_t distance) {
    for (; place > 0; --place) distances_[place] = distances_[place - 1];
    distances_[0] = distance;
  };
  size_t place = history_.size();
  history_ += bytes;
  while (place < history_.size()) {
    Match match = Find(place);
    bool is_literal = Random(16) == 0;
    if (!is_literal && length_ > 0 &&
        LengthAt(place, distances_[0], length_) == length_) {
      items.push_back({.code = 0, .value = 258});
      place += length_;
      continue;
    }
    size_t old = 0;
    size_t old_length = 0;
    for (size_t i = 0; i < distances_.size(); ++i) {
      size_t length = LengthAt(place, distances_[i], 257);
      if (length > old_length) {
        old = i;
        old_length = length;
      }
    }
    if (!is_literal && old_length >= 2 && old_length + 2 >= match.length) {
      Coded length = EncodeLength(old_length - 2);
      items.push_back({.code = 0, .value = static_cast<uint32_t>(259 + old)});
      items.push_back({.code = 3, .value = length.symbol});
      items.push_back({.value = length.rest, .bits = length.bits});
      remember(old, distances_[old]);
      length_ = old_length;
      place += length_;
      continue;
    }
    size_t shortest = 3 + (match.distance >= 0x2000 ? size_t{1} : size_t{0}) +
                      (match.distance >= 0x40000 ? size_t{1} : size_t{0});
    if (!is_literal && match.length >= shortest) {
      Coded length =
          EncodeLength(std::min(match.length - shortest, size_t{255}));
      Coded distance = Encode(match.distance - 1, DistanceBits);
      items.push_back({.code = 0, .value = 271 + length.symbol});
      items.push_back({.value = length.rest, .bits = length.bits});
      items.push_back({.code = 1, .value = distance.symbol});
      if (distance.bits < 4) {
        items.push_back({.value = distance.rest, .bits = distance.bits});
      } else {
        items.push_back(
            {.value = distance.rest >> 4, .bits = distance.bits - 4});
        lows.push_back(items.size());
        items.push_back({.code = 2, .value = distance.rest & 0xF});
      }
      remember(3, match.distance);
      length_ = std::min(match.length, 255 + shortest);
      place += length_;
      continue;
    }
    size_t distance = 1 + Random(256);
    if (!is_literal && LengthAt(place, distance, 2) == 2) {
      constexpr std::array<uint32_t, 8> kShortBits = {2, 2, 3, 4, 5, 6, 6, 6};
      Coded coded = Encode(
          distance - 1, [&](uint32_t symbol) { return kShortBits.at(symbol); });
      items.push_back({.code = 0, .value = 263 + coded.symbol});
      items.push_back({.value = coded.rest, .bits = coded.bits});
      remember(3, distance);
      length_ = 2;
      place += 2;
      continue;
    }
    items.push_back({.code = 0, .value = ByteAt(history_, place++)});
  }

  // A symbol stands for the last low bits again, now and 15 times more, or to
  // the end of the block.
  if (!goes_on) {
    low_ = 0;
    codes_have_all_ = Random(3) == 0;
  }
  for (size_t i = 0; i < lows.size(); ++i) {
    size_t end = std::min(i + 16, lows.size());
    bool all = std::ranges::all_of(
        std::span(lows).subspan(i, end - i),
        [&](size_t low) { return items[low].value == low_; });
    // Another file might go on with those that are left over.
    if (all && (end == i + 16 || !codes_have_all_)) {
      items[lows[i]].value = 16;
      for (size_t j = i + 1; j < end; ++j) items[lows[j]] = {};
      i = end - 1;
    } else {
      low_ = items[lows[i]].value;
    }
  }
  if (!goes_on) WriteCodes(items);
  WriteItems(items);
  last_ = Last::kLz;
}

Rar3Encoder::Code Rar3Encoder::RandomCode(const std::vector<bool> &used) {
  auto count = static_cast<size_t>(std::ranges::count(used, true));
  Code code = {.lengths = std::vector<uint8_t>(used.size()),
               .words = std::vector<uint32_t>(used.size())};
  if (count == 0) return code;
  // Leaves of a tree, of which one is split until there are enough.
  std::vector<uint8_t> leaves = {count == 1 ? uint8_t{1} : uint8_t{0}};
  while (leaves.size() < count) {
    uint8_t &leaf = leaves[Random(static_cast<uint32_t>(leaves.size()))];
    if (leaf == kLongestCode) continue;
    ++leaf;
    leaves.push_back(leaf);
  }
  size_t next = 0;
  for (size_t i = 0; i < used.size(); ++i) {
    if (used[i]) code.lengths[i] = leaves[next++];
  }
  uint32_t word = 0;
  for (size_t length = 1; length <= kLongestCode; ++length) {
    word <<= 1;
    for (size_t i = 0; i < used.size(); ++i) {
      if (code.lengths[i] == length) code.words[i] = word++;
    }
  }
  return code;
}

void Rar3Encoder::WriteCodes(const std::vector<Item> &items) {
  std::vector<uint8_t> lengths;
  for (size_t i = 0; i < codes_.size(); ++i) {
    std::vector<bool> used(kSymbols[i], codes_have_all_);
    if (i == 0) used[256] = true;
    for (const Item &item : items) {
      if (item.code == i) used[item.value] = true;
    }
    codes_[i] = RandomCode(used);
    lengths.insert(lengths.end(), codes_[i].lengths.begin(),
                   codes_[i].lengths.end());
  }
  bool keep = Random(2) == 0;
  // The symbols of the code for the lengths, each with what follows it.
  std::vector<Item> table;
  for (size_t i = 0; i < lengths.size();) {
    auto same = static_cast<size_t>(
        std::ranges::find_if(std::span(lengths).subspan(i),
                             [&](uint8_t one) { return one != lengths[i]; }) -
        std::span(lengths).subspan(i).begin());
    bool repeats = i > 0 && lengths[i] == lengths[i - 1];
    if (same >= 3 && (repeats || lengths[i] == 0)) {
      size_t count = std::min(same, size_t{138});
      uint32_t few = count < 11 ? 0 : 1;
      table.push_back({.code = 0, .value = (repeats ? 16U : 18U) + few});
      table.push_back(
          {.value = static_cast<uint32_t>(count) - (few == 0 ? 3U : 11U),
           .bits = few == 0 ? 3U : 7U});
      i += count;
    } else {
      uint32_t old = keep ? lengths_[i] : 0;
      table.push_back({.code = 0, .value = (lengths[i] - old) & 0xF});
      ++i;
    }
  }
  std::vector<bool> used(20);
  for (const Item &item : table) {
    if (item.code == 0) used[item.value] = true;
  }
  Code code = RandomCode(used);

  Bits(0, 1);
  Bits(keep ? 1 : 0, 1);
  for (size_t i = 0; i < code.lengths.size();) {
    size_t zeros = 0;
    while (i + zeros < code.lengths.size() && code.lengths[i + zeros] == 0) {
      ++zeros;
    }
    if (zeros >= 3) {
      Bits(0xF, 4);
      Bits(static_cast<uint32_t>(std::min(zeros, size_t{17}) - 2), 4);
      i += std::min(zeros, size_t{17});
      continue;
    }
    Bits(code.lengths[i], 4);
    if (code.lengths[i] == 0xF) Bits(0, 4);
    ++i;
  }
  for (const Item &item : table) {
    if (item.code == 0) {
      Bits(code.words[item.value], code.lengths[item.value]);
    } else {
      Bits(item.value, item.bits);
    }
  }
  lengths_ = std::move(lengths);
}

void Rar3Encoder::WriteItems(const std::vector<Item> &items) {
  for (const Item &item : items) {
    if (item.code == Item::kBits) {
      Bits(item.value, item.bits);
    } else {
      const Code &code = codes_[item.code];
      ABSL_CHECK_GT(code.lengths[item.value], 0);
      Bits(code.words[item.value], code.lengths[item.value]);
    }
  }
}

void Rar3Encoder::PpmdSymbol(uint8_t symbol) {
  Ppmd7a_EncodeSymbol(&model_, symbol);
}

void Rar3Encoder::AddPpmd(const Rar3Block &block, std::string_view bytes,
                          const std::vector<std::string> &filters) {
  EndBlock();
  bool keep_model = block.keep_model && has_model_;
  bool new_escape = Random(2) == 0;
  if (new_escape) escape_ = static_cast<uint8_t>(Random(256));
  uint32_t flags = 0x80 | (new_escape ? 0x40 : 0);
  if (keep_model) {
    Bits(flags | Random(32), 8);
  } else {
    // An order of 2 to 16, or 19 and more in steps of 3.
    uint32_t order = 1 + Random(20);
    if (block.order.has_value()) {
      order =
          *block.order <= 16 ? *block.order - 1 : 15 + (*block.order - 16) / 3;
    }
    Bits(flags | 0x20 | order, 8);
    ++order;
    if (order > 16) order = 16 + (order - 16) * 3;
    uint32_t mebibytes = 1 + Random(8);
    if (block.mebibytes.has_value()) mebibytes = *block.mebibytes;
    Bits(mebibytes - 1, 8);
    ABSL_CHECK(Ppmd7_Alloc(&model_, mebibytes << 20, SdkAllocator()));
    Ppmd7_Init(&model_, order);
    has_model_ = true;
  }
  if (new_escape) Bits(escape_, 8);
  model_.rc.enc.Stream = &output_.interface;
  Ppmd7a_Init_RangeEnc(&model_);

  auto command = [&](uint8_t code) {
    PpmdSymbol(escape_);
    PpmdSymbol(code);
  };
  for (const std::string &filter : filters) {
    command(3);
    for (char byte : filter) PpmdSymbol(static_cast<uint8_t>(byte));
  }
  size_t place = history_.size();
  history_ += bytes;
  while (place < history_.size()) {
    Match match = Find(place);
    size_t same = LengthAt(place, 1, 4 + 255);
    if (same >= 4 && Random(2) == 0) {
      command(5);
      PpmdSymbol(static_cast<uint8_t>(same - 4));
      place += same;
    } else if (match.length >= 32 && match.distance >= 2 && Random(2) == 0) {
      command(4);
      size_t distance = match.distance - 2;
      for (int shift : {16, 8, 0}) {
        PpmdSymbol(static_cast<uint8_t>(distance >> shift));
      }
      PpmdSymbol(static_cast<uint8_t>(match.length - 32));
      place += match.length;
    } else {
      uint8_t byte = ByteAt(history_, place++);
      PpmdSymbol(byte);
      // Itself, not a command.
      if (byte == escape_) PpmdSymbol(block.itself);
    }
  }
  last_ = Last::kPpmd;
}

}  // namespace refold

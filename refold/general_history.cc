// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_history.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace refold {
namespace {

// How often the length of the records is looked for, from how many bytes, and
// how long they may be.
constexpr size_t kLookEvery = 2048;
constexpr size_t kLookAt = 8192;
constexpr size_t kLongestShort = 32;
constexpr size_t kLongest = 8192;

constexpr uint32_t kWordStep = 0x2F0B'4C47;

class Hash {
 public:
  void Add(uint64_t number) {
    hash_ = (hash_ ^ number) * 0xD6E8'FEB8'6659'FD93;
    hash_ ^= hash_ >> 32;
  }
  uint64_t value() const { return hash_; }

 private:
  uint64_t hash_ = 0x9E37'79B9'7F4A'7C15;
};

// How many of `here` are the same as in `above`, but not as in `left`, which
// are as long.
uint32_t CountLike(std::span<const uint8_t> here,
                   std::span<const uint8_t> above,
                   std::span<const uint8_t> left) {
  // Without a branch, and in few bits, compilers count many at once.
  static_assert(kLookAt <= UINT16_MAX);
  uint16_t count = 0;
  for (size_t i = 0; i < here.size(); ++i) {
    auto is_same = static_cast<uint8_t>(here[i] == above[i]);
    auto is_new = static_cast<uint8_t>(here[i] != left[i]);
    count = static_cast<uint16_t>(count + (is_same & is_new));
  }
  return count;
}

bool IsSmall(uint8_t byte) { return byte >= 'a' && byte <= 'z'; }
bool IsCapital(uint8_t byte) { return byte >= 'A' && byte <= 'Z'; }
bool IsDigit(uint8_t byte) { return byte >= '0' && byte <= '9'; }

uint8_t ShapeOf(uint8_t byte) {
  if (IsDigit(byte)) return '0';
  if (IsSmall(byte)) return 'a';
  if (IsCapital(byte)) return 'A';
  // Those beyond ASCII are of four kinds.
  return byte >= 128 ? static_cast<uint8_t>(128 + (byte >> 5)) : byte;
}

}  // namespace

uint64_t GeneralHistory::Above(size_t record) const {
  uint64_t above = 0;
  for (size_t i = 0; i < 8; ++i) {
    // To the right of here there may be nothing yet.
    above = above << 8 | (record + 3 > i ? Back(record + 3 - i) : 0);
  }
  return above;
}

void GeneralHistory::FindRecords() {
  std::span<const uint8_t> bytes = bytes_;
  size_t size = bytes.size();
  std::array<uint32_t, kLongest + 1> alike = {};
  for (size_t record = 2; record <= kLongest; ++record) {
    size_t begin = std::max(size - std::min(size, kLookAt), record + 1);
    if (begin + kLookAt / 8 > size) break;
    size_t count = size - begin;
    alike[record] = static_cast<uint32_t>(
        CountLike(bytes.subspan(begin), bytes.subspan(begin - record, count),
                  bytes.subspan(begin - 1, count)) *
        kLookAt / count);
  }
  auto first_of = [&](size_t from, size_t to, uint32_t percent) {
    auto some = std::span(alike).subspan(from, to - from + 1);
    uint32_t most = *std::ranges::max_element(some);
    auto found = std::ranges::find_if(
        some, [&](uint32_t n) { return n * 100 >= most * percent; });
    return from + static_cast<size_t>(found - some.begin());
  };
  // Twice a record is nearly as good, so one that is a little worse is taken.
  records_ = {first_of(2, kLongestShort, 85),
              first_of(kLongestShort + 1, kLongest, 100)};
}

void GeneralHistory::AddText(uint8_t byte) {
  uint8_t shape = ShapeOf(byte);
  shapes_[1] = shapes_[1] << 8 | shapes_[0] >> 56;
  shapes_[0] = shapes_[0] << 8 | shape;
  bool runs = shape == 'a' || shape == 'A' || shape == '0' || shape == ' ';
  if (!runs || (short_shape_ & 0xFF) != shape) {
    short_shape_ = short_shape_ << 8 | shape;
  }

  if (byte == '\n') {
    line_before_ = line_;
    line_ = bytes_.size();
    line_beginning_ = 0;
    field_ = 0;
    number_ = 0;
  } else {
    if (line_column() <= 2) line_beginning_ = line_beginning_ << 8 | byte;
    if (byte == ' ' || byte == '\t') ++field_;
    if (IsDigit(byte)) number_ = number_ * 31 + byte;
  }

  if (IsSmall(byte) || IsCapital(byte) || byte >= 128) {
    uint32_t letter = IsCapital(byte) ? byte + 32U : byte;
    words_[0] = (words_[0] + letter + 1) * kWordStep;
  } else if (words_[0] != 0) {
    words_ = {0, words_[0], words_[1]};
  }
}

void GeneralHistory::Add(uint8_t byte) {
  auto follow = [&](uint32_t &after) { after = after << 8 | byte; };
  follow(after_one_[last_ & 0xFF]);
  follow(after_two_[last_ & 0xFFFF]);
  follow(after_three_[PlaceOfThree(last_)]);
  before_last_ = before_last_ << 8 | last_ >> 56;
  last_ = last_ << 8 | byte;
  bytes_.push_back(byte);
  if (byte == 0) after_zero_ = bytes_.size();
  AddText(byte);
  x86_.Add(byte);
  if (bytes_.size() % kLookEvery == 0) FindRecords();
}

uint64_t GeneralHistory::HashOf(const GeneralContext &context) const {
  Hash hash;
  size_t at = bytes_.size();
  size_t record = records_[context.is_long ? 1 : 0];
  uint8_t left = Back(1);
  uint8_t above = Back(record);
  for (size_t i = 1; i <= std::min<size_t>(context.last, at); ++i) {
    hash.Add(Back(i) + 1U);
  }
  if (context.before != 0) hash.Add(last_ & context.before);
  if (context.above != 0) hash.Add(Above(record) & context.above);
  if (context.modulo != 0) hash.Add(at % context.modulo + 77);
  if (context.column) hash.Add(at % record + 999);
  if (context.fours) {
    size_t bits = 8 * (at % 4);
    uint64_t group = last_ & ((uint64_t{1} << bits) - 1);
    uint64_t before =
        bits == 0 ? last_ : last_ >> bits | before_last_ << (64 - bits);
    hash.Add(before & context.fours_before);
    hash.Add(group * 4 + at % 4);
  }
  if (context.x86 != 0) {
    hash.Add(x86_.Contexts()[(context.x86 - 1U) % X86Place::kContexts]);
  }

  using Guess = GeneralContext::Guess;
  auto guess = [&](int32_t value, uint32_t which) {
    hash.Add((static_cast<uint32_t>(value) & 0xFF) | which << 8);
  };
  switch (context.guess) {
    case Guess::kNone:
      break;
    case Guess::kLeftAndAbove:
      guess(left + above - Back(record + 1), 1);
      break;
    case Guess::kAboveAndItsAbove:
      guess(2 * above - Back(2 * record), 2);
      break;
  }

  using After = GeneralContext::After;
  uint32_t one = after_one_[left];
  uint32_t two = after_two_[last_ & 0xFFFF];
  uint32_t three = after_three_[PlaceOfThree(last_)];
  auto since_zero = static_cast<uint64_t>(at - after_zero_);
  switch (context.after) {
    case After::kNone:
      break;
    case After::kOneTwo:
      hash.Add((one & 0xFFFF) | uint64_t{left} << 32);
      break;
    case After::kOneThree:
      hash.Add(one & 0xFF'FFFF);
      break;
    case After::kTwoTwo:
      hash.Add((two & 0xFFFF) | uint64_t{left} << 32);
      break;
    case After::kTwoThree:
      hash.Add(two & 0xFF'FFFF);
      break;
    case After::kTwoOne:
      hash.Add((two & 0xFF) | (last_ & 0xFFFF) << 32);
      break;
    case After::kThreeTwo:
      hash.Add((three & 0xFFFF) | uint64_t{left} << 32);
      break;
    case After::kThreeOne:
      hash.Add((three & 0xFF) | (last_ & 0xFF'FFFF) << 32);
      break;
    case After::kEach:
      hash.Add((one & 0xFF) | (two & 0xFF) << 8 | (three & 0xFF) << 16);
      break;
    case After::kZeroAndBefore:
      hash.Add(since_zero);
      hash.Add(Back(static_cast<size_t>(since_zero) + 1));
      break;
  }

  if (context.words != 0) {
    for (size_t i = 0; i < words_.size(); ++i) {
      if ((context.words >> i & 1) != 0) hash.Add(words_[i]);
    }
  }
  using Text = GeneralContext::Text;
  size_t column = line_column();
  uint32_t in_line = LineAbove(column);
  uint32_t left_in_line = column == 0 ? 0 : LineAbove(column - 1);
  uint32_t right_in_line = LineAbove(column + 1);
  switch (context.text) {
    case Text::kNone:
      break;
    case Text::kColumnAndAbove:
      hash.Add(uint64_t{column} << 8 | in_line);
      break;
    case Text::kAboveAndLast:
      hash.Add(in_line << 8 | left);
      break;
    case Text::kThreeAboveAndLast:
      hash.Add(left_in_line << 24 | in_line << 16 | right_in_line << 8 | left);
      break;
    case Text::kTwoAboveAndTwoLast:
      hash.Add((in_line << 8 | right_in_line) << 16 | (last_ & 0xFFFF));
      break;
    case Text::kLineBeginningAndColumn:
      hash.Add(uint64_t{line_beginning_} << 8 | std::min<size_t>(column, 255));
      break;
    case Text::kShapeOfTwo:
      hash.Add(shapes_[0] & 0xFFFF);
      break;
    case Text::kShapeOfFour:
      hash.Add(shapes_[0] & 0xFFFF'FFFF);
      break;
    case Text::kShapeOfEight:
      hash.Add(shapes_[0]);
      break;
    case Text::kShapeOfTwelve:
      hash.Add(shapes_[0]);
      hash.Add(shapes_[1] & 0xFFFF'FFFF);
      break;
    case Text::kShapeOfFiveAndLast:
      hash.Add((shapes_[0] & 0xFF'FFFF'FFFF) << 8 | left);
      break;
    case Text::kShapeOfThreeAndAbove:
      hash.Add((shapes_[0] & 0xFF'FFFF) << 8 | in_line);
      break;
    case Text::kLineBeginningAndWord:
      hash.Add(line_beginning_);
      hash.Add(words_[0]);
      break;
    case Text::kFieldAndWord:
      hash.Add(uint64_t{field_} << 32 | line_beginning_);
      hash.Add(words_[0]);
      break;
    case Text::kNumberAndWords:
      hash.Add(uint64_t{number_} << 32 | words_[0]);
      hash.Add(words_[1]);
      break;
    case Text::kLastAndWordBefore:
      hash.Add(uint64_t{words_[1]} << 8 | left);
      break;
    case Text::kShortShapeAndLast:
      hash.Add(short_shape_);
      hash.Add(left);
      break;
    case Text::kShortShapeAndWord:
      hash.Add(short_shape_);
      hash.Add(words_[0]);
      break;
  }
  return hash.value();
}

}  // namespace refold

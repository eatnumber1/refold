// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes that GeneralModel (refold/general_model.h) has seen, and the
// contexts that it looks at them in: what the next byte may hang on, in data of
// any kind. A context is a number made of what is alike.
//
// Stored data depends on all of this.
#ifndef REFOLD_GENERAL_HISTORY_H_
#define REFOLD_GENERAL_HISTORY_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "refold/x86_place.h"

namespace refold {

// What of the bytes before is looked at. All that is not 0 counts.
struct GeneralContext {
  // Guesses at a byte, from those before it and those of the record above.
  enum class Guess : uint8_t {
    kNone,
    // What changed from the left to here above, or from above that to above.
    kLeftAndAbove,
    kAboveAndItsAbove,
  };
  // What came the last times after the bytes that are now the last.
  enum class After : uint8_t {
    kNone,
    // Two or three bytes after the last byte.
    kOneTwo,
    kOneThree,
    // The same after the last two, or one with both of them.
    kTwoTwo,
    kTwoThree,
    kTwoOne,
    // After the last three.
    kThreeTwo,
    kThreeOne,
    // One after each.
    kEach,
    // How long ago a zero was, with what was before it.
    kZeroAndBefore,
  };
  // What only text has: lines, words, and the shapes of what is written. A
  // shape has all digits as one, all small letters, and all capital ones.
  enum class Text : uint8_t {
    kNone,
    kColumnAndAbove,
    kAboveAndLast,
    kThreeAboveAndLast,
    kTwoAboveAndTwoLast,
    kLineBeginningAndColumn,
    kShapeOfTwo,
    kShapeOfFour,
    kShapeOfEight,
    kShapeOfTwelve,
    kShapeOfFiveAndLast,
    kShapeOfThreeAndAbove,
    kLineBeginningAndWord,
    kFieldAndWord,
    kNumberAndWords,
    kLastAndWordBefore,
    kShortShapeAndLast,
    kShortShapeAndWord,
  };

  // How many of the last bytes.
  uint8_t last = 0;
  // Which bits of the last 8 bytes. The lowest byte is the last one.
  uint64_t before = 0;
  // Which bits of the bytes above, in the record before: the highest three
  // bytes are left of here, the fourth is just above, and four are right of it.
  uint64_t above = 0;
  // Whether that and the column are of longer records, of 33 bytes and more.
  bool is_long = false;
  // Which byte of its record this is.
  bool column = false;
  // The place, modulo this.
  uint8_t modulo = 0;
  // Bits: the word that is being written, and the two before it.
  uint8_t words = 0;
  // Whether to look at the bytes of this group of four, and which bits of the
  // two groups before.
  bool fours = false;
  uint64_t fours_before = 0;
  Guess guess = Guess::kNone;
  After after = After::kNone;
  Text text = Text::kNone;
  // One of X86Place::Contexts(), and 1 more.
  uint8_t x86 = 0;
};

class GeneralHistory {
 public:
  // What the bytes may be followed from: up to `size` will be added.
  explicit GeneralHistory(size_t size) { bytes_.reserve(size); }

  void Add(uint8_t byte);

  std::span<const uint8_t> bytes() const { return bytes_; }
  std::vector<uint8_t> Take() { return std::move(bytes_); }
  // The byte `distance` before the next one, or 0.
  uint8_t Back(size_t distance) const {
    return distance == 0 || distance > bytes_.size()
               ? 0
               : bytes_[bytes_.size() - distance];
  }
  // The last 8 bytes, the last one lowest.
  uint64_t last() const { return last_; }
  // How long the records seem to be: of 2 to 32 bytes, and of 33 to 8,192.
  size_t short_record() const { return records_[0]; }
  size_t long_record() const { return records_[1]; }
  size_t line_column() const { return bytes_.size() - line_; }
  uint8_t above_in_line() const { return LineAbove(line_column()); }
  uint32_t word() const { return words_[0]; }
  uint64_t shape() const { return shapes_[0]; }

  uint64_t HashOf(const GeneralContext &context) const;

 private:
  // The byte of the line before in this column, or 0.
  uint8_t LineAbove(size_t column) const {
    size_t at = line_before_ + column;
    return at < line_ ? bytes_[at] : 0;
  }
  uint64_t Above(size_t record) const;
  static size_t PlaceOfThree(uint64_t last) {
    return static_cast<uint32_t>((last & 0xFF'FFFF) * 0x9E37'79B1U) >> 14;
  }
  void AddText(uint8_t byte);
  void FindRecords();

  std::vector<uint8_t> bytes_;
  // The last 16 bytes.
  uint64_t last_ = 0;
  uint64_t before_last_ = 0;
  std::array<size_t, 2> records_ = {4, 33};

  // By the last byte, the last two and a hash of the last three: the bytes that
  // followed, the last of them lowest.
  std::vector<uint32_t> after_one_ = std::vector<uint32_t>(size_t{1} << 8);
  std::vector<uint32_t> after_two_ = std::vector<uint32_t>(size_t{1} << 16);
  std::vector<uint32_t> after_three_ = std::vector<uint32_t>(size_t{1} << 18);
  // Behind the last zero.
  size_t after_zero_ = 0;

  // Where this line and the one before it begin.
  size_t line_ = 0;
  size_t line_before_ = 0;
  // Its first two bytes, and how many blanks it has.
  uint32_t line_beginning_ = 0;
  uint32_t field_ = 0;
  // Hashes of the word that is being written, or 0 between words, and of those
  // before it.
  std::array<uint32_t, 3> words_ = {};
  // The digits of this line.
  uint32_t number_ = 0;
  // The shapes of the last 16 bytes, and those of the last 8 with each run of
  // letters, digits or blanks as one.
  std::array<uint64_t, 2> shapes_ = {};
  uint64_t short_shape_ = 0;

  X86Place x86_;
};

}  // namespace refold

#endif  // REFOLD_GENERAL_HISTORY_H_

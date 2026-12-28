// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the encoders of all versions of RAR have in common.
#ifndef REFOLD_TESTONLY_RAR_BIT_WRITER_H_
#define REFOLD_TESTONLY_RAR_BIT_WRITER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"

namespace refold {

struct RarCoded {
  uint32_t symbol = 0;
  uint32_t rest = 0;
  uint32_t bits = 0;
};

// The symbol whose values, which follow those of the one before it, have
// `value`, and which of them it is.
template <typename BitsOf>
RarCoded EncodeRarValue(size_t value, BitsOf bits_of) {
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

class RarBitWriter {
 protected:
  // For so many prefix codes, and distances up to `window`.
  RarBitWriter(uint32_t seed, size_t codes, size_t window);

  // A symbol of one of the codes, or bits.
  struct Item {
    static constexpr size_t kBits = 4;
    size_t code = kBits;
    uint32_t value = 0;
    uint32_t bits = 0;
  };
  struct Code {
    std::vector<uint8_t> lengths;
    std::vector<uint32_t> words;
  };
  uint32_t Random(uint32_t below);
  Code RandomCode(const std::vector<bool> &used);
  void Bits(uint32_t value, uint32_t count);
  void SkipToByte();
  // With a random code of their own; as differences to `before`, if there is
  // any.
  void WriteLengths(const std::vector<uint8_t> &lengths,
                    const std::vector<uint8_t> &before);
  void WriteItems(const std::vector<Item> &items);

  // The last place with the three bytes at `place`, and how much is the same.
  struct Match {
    size_t distance = 0;
    size_t length = 0;
  };
  Match Find(size_t place, size_t longest);
  size_t LengthAt(size_t place, size_t distance, size_t most) const;
  uint8_t ByteAt(size_t place) const {
    return static_cast<uint8_t>(history_[place]);
  }

  std::string packed_;
  uint32_t bit_count_ = 0;

  // All bytes since the last file that was not solid, as the decoder has them.
  std::string history_;
  absl::flat_hash_map<uint32_t, size_t> places_;
  std::vector<Code> codes_;

 private:
  const size_t window_;
  uint32_t state_;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR_BIT_WRITER_H_

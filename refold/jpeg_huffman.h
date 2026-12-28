// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Huffman codes of JPEG (ITU-T T.81, annex C), and the bits of a scan. What
// is stored as the choices of a scan is made again with these.
#ifndef REFOLD_JPEG_HUFFMAN_H_
#define REFOLD_JPEG_HUFFMAN_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace refold {

inline constexpr size_t kMostJpegCodeBits = 16;

class JpegHuffmanCode {
 public:
  // `counts` says how many codes there are of 1 bit, of 2, and so on to
  // kMostJpegCodeBits, and `symbols` what they mean. False if there are not so
  // many codes, or a symbol has two or is beyond `most_symbol`.
  bool Set(std::span<const uint8_t> counts, std::span<const uint8_t> symbols,
           uint8_t most_symbol);
  bool is_set() const { return ends_.back() != 0; }

  struct Code {
    uint32_t code = 0;
    // 0 if there is none.
    uint32_t bits = 0;
  };
  const Code &Of(uint8_t symbol) const { return codes_.at(symbol); }

  struct Found {
    uint8_t symbol = 0;
    uint32_t bits = 0;
  };
  // What `next`, 16 bits, begins with. No bits if it is no code.
  Found Find(uint32_t next) const;

 private:
  std::array<Code, 256> codes_ = {};
  std::array<uint8_t, 256> symbols_ = {};
  std::array<size_t, kMostJpegCodeBits> firsts_ = {};
  std::array<uint32_t, kMostJpegCodeBits> ends_ = {};
};

// The bits of a scan that are not yet a byte.
struct JpegBitsLeft {
  uint32_t bits = 0;
  // Less than 8.
  uint32_t count = 0;
};

// Writes the bits of a scan, with a zero after each byte of ones.
class JpegBitsOut {
 public:
  explicit JpegBitsOut(std::vector<uint8_t> &out, JpegBitsLeft left = {})
      : out_(out), window_(left.bits), count_(left.count) {}

  // The lowest `count` bits, no more than 16. The others are 0.
  void Put(uint32_t bits, uint32_t count) {
    window_ = window_ << count | bits;
    count_ += count;
    while (count_ >= 8) {
      count_ -= 8;
      auto byte = static_cast<uint8_t>(window_ >> count_ & 0xFF);
      out_.push_back(byte);
      if (byte == 0xFF) out_.push_back(0);
    }
  }
  // Ends the last byte.
  void Fill(bool with_ones) {
    if (count_ == 0) return;
    uint32_t left = 8 - count_;
    Put(with_ones ? (1U << left) - 1 : 0, left);
  }
  JpegBitsLeft left() const {
    return {.bits = static_cast<uint32_t>(window_) & ((1U << count_) - 1),
            .count = count_};
  }

 private:
  std::vector<uint8_t> &out_;
  uint64_t window_ = 0;
  uint32_t count_ = 0;
};

}  // namespace refold

#endif  // REFOLD_JPEG_HUFFMAN_H_

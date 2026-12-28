// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a record of slices says of each beside its elements: where it is in the
// file, which parameter sets it needs, and its header (refold/h264_pack.h and
// refold/h265_pack.h).
//
// Stored data depends on all that is here and in the .cc file.
#ifndef REFOLD_SLICE_ITEMS_H_
#define REFOLD_SLICE_ITEMS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

namespace refold {

// Codes the items of a chunk, both ways: each method takes what is written, and
// returns what was, as those of MixingCoder.
class SliceItems {
 public:
  SliceItems() = default;
  virtual ~SliceItems();
  SliceItems(const SliceItems &) = delete;
  SliceItems &operator=(const SliceItems &) = delete;

  // The chunk's record, at the end.
  virtual std::vector<uint8_t> Finish() = 0;

  // Whether another slice comes.
  bool IsSlice(bool value) { return Bit(value, kIsSlice, {0}); }
  // How many bytes of the rest are before a slice.
  uint32_t Gap(uint32_t value) { return Number(value, kGap, last_gap_); }
  // How many bytes say how long a unit is.
  uint32_t LengthBytes(uint32_t value) {
    return Number(value, kLengthBytes, last_length_bytes_);
  }
  // Which sets of the file the slice needs.
  uint32_t SequenceNumber(uint32_t value) {
    return Number(value, kSequenceNumber, last_sequence_);
  }
  uint32_t PictureNumber(uint32_t value) {
    return Number(value, kPictureNumber, last_picture_);
  }
  // How many zeros are after a slice.
  uint32_t Zeros(uint32_t value) { return Number(value, kZeros, last_zeros_); }

  // The first bytes of a unit, up to the slice's data. `most` is how many they
  // are at most. If it reads, the result may be empty: then there were none, or
  // more.
  std::vector<uint8_t> Header(std::span<const uint8_t> header, size_t most);

 protected:
  // Kinds of bits, of which each number takes three.
  enum Kind : uint32_t {
    kIsSlice,
    kHeaderByte,
    kLengthBytes,
    kGap = kLengthBytes + 3,
    kSequenceNumber = kGap + 3,
    kPictureNumber = kSequenceNumber + 3,
    kHeaderSize = kPictureNumber + 3,
    kZeros = kHeaderSize + 3,
    kEndOfKinds = kZeros + 3,
  };
  virtual bool Code(bool bit, uint32_t kind,
                    std::span<const uint32_t> contexts) = 0;

  bool Bit(bool bit, uint32_t kind, std::initializer_list<uint32_t> contexts) {
    return Code(bit, kind, std::span(contexts.begin(), contexts.end()));
  }

 private:
  // Which kind of unit has this first byte, below 32. Headers of the same kind
  // are much alike.
  virtual uint32_t TypeOf(uint8_t first) const = 0;

  uint8_t Byte(uint8_t value, std::initializer_list<uint32_t> contexts);
  // Often it is `last`, which it is from then on. Otherwise it is written as
  // how many bits it has, and those.
  uint32_t Number(uint32_t value, uint32_t kind, uint32_t &last);

  uint32_t last_gap_ = 0;
  uint32_t last_length_bytes_ = 0;
  uint32_t last_sequence_ = 0;
  uint32_t last_picture_ = 0;
  uint32_t last_zeros_ = 0;
  uint32_t last_header_size_ = 0;
  uint32_t last_first_ = 0;
  std::array<std::vector<uint8_t>, 32> last_headers_;
};

}  // namespace refold

#endif  // REFOLD_SLICE_ITEMS_H_

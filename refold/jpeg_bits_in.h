// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bits of a JPEG scan, as they are read (ITU-T T.81, annex F).
#ifndef REFOLD_JPEG_BITS_IN_H_
#define REFOLD_JPEG_BITS_IN_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

class JpegBitsIn {
 public:
  // From `offset` of `file` on, which has to outlive this.
  JpegBitsIn(const Bytes &file, uint64_t offset) : file_(file), next_(offset) {}

  // The next 16 bits, with zeros from the next marker or the end of the file
  // on.
  absl::StatusOr<uint32_t> Next16();
  // No more than 16, after Next16.
  void Skip(uint32_t bits) { count_ -= bits; }
  // The next bits, no more than 16, which are taken.
  absl::StatusOr<uint32_t> Take(uint32_t bits);
  // Whether bits were taken that are made up.
  bool is_made_up() const { return count_ < made_up_; }

  // Takes what is left of the last byte.
  void EndByte();
  // Goes on behind the next marker. False if more is before it than what is
  // left of the last byte.
  absl::StatusOr<bool> Restart();
  // Ends the last byte. Where the marker behind it is, or the end of the file.
  // nullopt as Restart.
  absl::StatusOr<std::optional<uint64_t>> End();

  // Whether the last byte before a marker is filled with ones, as far as one
  // was read that has to be filled.
  std::optional<bool> fills_with_ones() const { return fills_with_ones_; }

 private:
  // The next byte, if there is one.
  absl::StatusOr<std::optional<uint8_t>> NextByte();

  const Bytes &file_;
  std::optional<bool> fills_with_ones_;

  // The place in the file of what comes after `read_`, and in that.
  uint64_t next_;
  std::vector<uint8_t> read_;
  size_t place_ = 0;
  // The bits that are read and not taken yet, and how many of them are made up.
  uint64_t window_ = 0;
  uint32_t count_ = 0;
  uint32_t made_up_ = 0;
};

}  // namespace refold

#endif  // REFOLD_JPEG_BITS_IN_H_

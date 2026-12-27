// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unpacks what the versions 2.9 to 4 of RAR packed, whose files need version 29
// of its unpacker.
//
// No text of RAR's describes the format. This reads it as rardecode does
// (third_party/rardecode/README.md). libarchive's decoder fails on good files
// that change between the two methods, among others.
#ifndef REFOLD_RAR3_DECODER_H_
#define REFOLD_RAR3_DECODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"

namespace refold {

class Rar3Decoder {
 public:
  Rar3Decoder();
  ~Rar3Decoder();
  Rar3Decoder(const Rar3Decoder &) = delete;
  Rar3Decoder &operator=(const Rar3Decoder &) = delete;

  // Begins with the file of `size` bytes that `packed` has, which must stay
  // until the next call. If it is solid, it needs what the one before it left,
  // which must have been read to its end.
  void Begin(ByteSource &packed, uint64_t size, bool solid);

  // The next bytes of the file; 0 at its end. An error is kDataLoss if this is
  // not the format, kUnimplemented for a filter that is not one of RAR's own,
  // and else that of `packed`. The file cannot go on after one, nor can a solid
  // one behind it.
  absl::StatusOr<size_t> Read(std::span<uint8_t> out);

 private:
  // Takes bits and bytes off the packed file.
  class Input;
  class Ppmd;

  // A prefix code, by the next 15 bits: a symbol and its length.
  class Code {
   public:
    absl::Status Init(std::span<const uint8_t> lengths);
    absl::StatusOr<size_t> Next(Input &input) const;

   private:
    struct Entry {
      uint16_t symbol = 0;
      // 0 if no symbol begins with these bits.
      uint16_t length = 0;
    };
    std::vector<Entry> entries_;
  };

  enum class FilterKind : uint8_t {
    kE8,
    kE8E9,
    kItanium,
    kDelta,
    kRgb,
    kAudio,
  };
  // One that the archive has defined.
  struct FilterProgram {
    FilterKind kind = FilterKind::kE8;
    uint32_t last_length = 0;
  };
  // One use of it.
  struct Filter {
    FilterKind kind = FilterKind::kE8;
    // In all that was unpacked.
    uint64_t begin = 0;
    uint64_t length = 0;
    std::array<uint32_t, 7> registers = {};
  };

  // Unpacked bytes, which stay until the next call; none at the end.
  absl::StatusOr<std::span<const uint8_t>> Next();
  // Unpacks until `goal` bytes were unpacked in all, or a filter comes, or the
  // file ends.
  absl::Status Unpack(uint64_t goal);
  absl::Status UnpackLz(uint64_t goal);
  absl::Status UnpackPpmd(uint64_t goal);
  absl::Status ReadBlockHeader();
  absl::Status ReadCodes();
  // The low bits of a long distance, which have a code of their own.
  absl::StatusOr<uint32_t> LowDistance();
  absl::StatusOr<uint32_t> Length(size_t symbol);
  // `bytes` are the filter's own, behind its flags.
  absl::Status AddFilter(uint8_t flags, std::span<const uint8_t> bytes);
  // Fills filtered_ with the output of the first filter, and of those after it
  // that are for the same bytes.
  absl::Status RunFilters();

  void Put(uint8_t byte);
  void Copy(uint64_t distance, uint64_t length);

  std::unique_ptr<Input> input_;
  std::unique_ptr<Ppmd> ppmd_;

  // Holds twice what a distance can reach, so that as much can wait for a
  // filter.
  std::vector<uint8_t> ring_;
  // All of these count from the decoder's first byte.
  uint64_t solid_begin_ = 0;
  uint64_t file_begin_ = 0;
  uint64_t unpacked_ = 0;
  uint64_t taken_ = 0;

  // Of the file.
  uint64_t size_ = 0;
  uint64_t read_ = 0;
  bool ended_ = true;
  absl::Status status_;
  // What Next() returned and Read() has not yet.
  std::span<const uint8_t> ready_;

  // Whether the next bits belong to a block whose header was read.
  bool in_block_ = false;
  bool is_ppmd_ = false;
  std::vector<uint8_t> lengths_;
  Code main_code_;
  Code distance_code_;
  Code low_distance_code_;
  Code length_code_;
  std::array<uint32_t, 4> distances_ = {};
  uint32_t length_ = 0;
  uint32_t low_distance_ = 0;
  int low_distance_repeats_ = 0;

  std::vector<FilterProgram> programs_;
  size_t last_program_ = 0;
  std::deque<Filter> filters_;
  std::vector<uint8_t> filtered_;
};

}  // namespace refold

#endif  // REFOLD_RAR3_DECODER_H_

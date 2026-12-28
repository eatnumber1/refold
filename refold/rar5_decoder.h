// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unpacks what RAR 5 packed (`rar -ma5`), as libarchive's reader does.
#ifndef REFOLD_RAR5_DECODER_H_
#define REFOLD_RAR5_DECODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"
#include "refold/rar_bits.h"
#include "refold/rar_decoder.h"
#include "refold/window_reads.h"

namespace refold {

// How far back an archive may reach here: it takes that much memory. RAR 5 can
// write up to 4 GiB.
inline constexpr uint64_t kMostRar5Dictionary = uint64_t{1} << 30;

// The four prefix codes of a block, whose lengths stand one after another, and
// the code that those are written with.
inline constexpr size_t kRar5MainSymbols = 306;
inline constexpr size_t kRar5DistanceSymbols = 64;
inline constexpr size_t kRar5LowDistanceSymbols = 16;
inline constexpr size_t kRar5LengthSymbols = 44;
inline constexpr size_t kRar5AllSymbols =
    kRar5MainSymbols + kRar5DistanceSymbols + kRar5LowDistanceSymbols +
    kRar5LengthSymbols;
inline constexpr size_t kRar5CodeLengthSymbols = 20;

// Symbols of the main code behind the 256 bytes, each the first of its kind.
inline constexpr size_t kRar5FilterSymbol = 256;
inline constexpr size_t kRar5RepeatSymbol = 257;
inline constexpr size_t kRar5OldDistanceSymbol = 258;
inline constexpr size_t kRar5MatchSymbol = 262;

enum class Rar5FilterKind : uint8_t {
  // The bytes of each channel stand together, as differences.
  kDelta,
  // The distances of x86's calls.
  kE8,
  // And of its jumps.
  kE8E9,
  // Those of ARM's calls.
  kArm,
};
// No filter is for more bytes.
inline constexpr uint64_t kLongestRar5Filter = uint64_t{4} << 20;

class Rar5Decoder : public RarDecoder {
 public:
  // No file reaches back farther than `dictionary`, which is not above
  // kMostRar5Dictionary. If all files together have less bytes, so many do.
  explicit Rar5Decoder(uint64_t dictionary)
      : RarDecoder(dictionary, kLongestRar5Filter) {}

  ByteSource::Forgets forgets() const override {
    return ByteSource::Forgets::kNever;
  }
  double Seconds(uint64_t packed, uint64_t unpacked) const override;

 private:
  struct FilterUse {
    Rar5FilterKind kind = Rar5FilterKind::kDelta;
    // In all that is unpacked.
    uint64_t begin = 0;
    uint64_t length = 0;
    // Of kDelta.
    uint32_t channels = 0;
  };

  absl::Status BeginFile() override;
  void Forget() override;
  absl::Status Unpack(uint64_t goal) override;
  std::optional<ByteRange> FirstFilter() const override;
  absl::Status RunFilters(uint32_t offset, std::vector<uint8_t> &data) override;
  void DropFilters() override { filters_.clear(); }
  absl::Status SaveState(std::string &state) override;
  absl::Status RestoreState(Decoder &state, Decoder &needed) override;

  absl::Status ReadBlockHeader();
  absl::Status ReadCodes();
  // From lengths_.
  absl::Status InitCodes();
  absl::Status UnpackBlock(uint64_t goal);
  // How many bits the block still has. Negative behind its end.
  int64_t left() {
    return static_cast<int64_t>(block_end_ - input().position());
  }
  absl::Status EndBlock();
  absl::StatusOr<uint32_t> Length(size_t symbol);
  absl::StatusOr<uint64_t> Distance();
  absl::StatusOr<uint32_t> FilterNumber();
  absl::Status ReadFilter();
  static bool IsRight(const FilterUse &filter);

  // Of the block that the next bits belong to, if they belong to one.
  bool in_block_ = false;
  bool is_last_block_ = false;
  // As a position of the input. Fewer than 8 bits behind it have no meaning.
  uint64_t block_end_ = 0;
  uint32_t padding_ = 0;

  // These stay for blocks, and solid files, that do not have their own.
  bool has_codes_ = false;
  std::array<uint8_t, kRar5AllSymbols> lengths_ = {};
  RarPrefixCode main_code_;
  RarPrefixCode distance_code_;
  RarPrefixCode low_distance_code_;
  RarPrefixCode length_code_;
  std::array<uint64_t, 4> distances_ = {};
  uint32_t length_ = 0;

  std::deque<FilterUse> filters_;
};

// About how long a processor core takes to unpack so much, or less.
double Rar5Seconds(uint64_t packed, uint64_t unpacked);

}  // namespace refold

#endif  // REFOLD_RAR5_DECODER_H_

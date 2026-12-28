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
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"
#include "refold/rar3_filter_calls.h"
#include "refold/rar3_filters.h"
#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"
#include "refold/rar_bits.h"
#include "refold/rar_decoder.h"
#include "refold/window_reads.h"

namespace refold {

class Rar3Decoder : public RarDecoder {
 public:
  Rar3Decoder();
  ~Rar3Decoder() override;

  ByteSource::Forgets forgets() const override;
  double Seconds(uint64_t packed, uint64_t unpacked) const override;

  // Tells `listener`, which must outlive the decoder, or nobody if it is null,
  // what the files say from now on.
  void set_listener(Rar3Listener *absl_nullable listener) {
    listener_ = listener;
  }

 private:
  class Ppmd;

  absl::Status BeginFile() override;
  void Forget() override;
  absl::Status Unpack(uint64_t goal) override;
  std::optional<ByteRange> FirstFilter() const override;
  absl::Status RunFilters(uint32_t offset, std::vector<uint8_t> &data) override;
  void DropFilters() override { filters_.clear(); }
  absl::Status SaveState(std::string &state) override;
  void SaveStateNeeded(std::string &needed) override;
  absl::Status RestoreState(Decoder &state, Decoder &needed) override;

  absl::Status UnpackLz(uint64_t goal);
  absl::Status UnpackPpmd(uint64_t goal);
  absl::Status ReadBlockHeader();
  absl::Status ReadCodes(Rar3LzHeader &header);
  // From lengths_.
  absl::Status InitCodes();
  // The low bits of a long distance, which have a code of their own.
  // `said_same` becomes true if that said that they are the last ones again.
  absl::StatusOr<uint32_t> LowDistance(bool &said_same);
  absl::StatusOr<uint32_t> Length(size_t symbol);
  // Reads a filter's call from what `next` gives, a byte each time.
  absl::Status ReadFilter(absl::FunctionRef<absl::StatusOr<uint32_t>()> next);
  absl::Status AddFilter(std::span<const uint8_t> call);
  void Tell(const Rar3Step &step) {
    if (listener_ != nullptr) listener_->OnStep(step);
  }
  Rar3Listener *absl_nullable listener_ = nullptr;
  std::unique_ptr<Ppmd> ppmd_;

  // Whether the next bits belong to a block whose header was read.
  bool in_block_ = false;
  bool is_ppmd_ = false;
  Rar3Lengths lengths_ = {};
  RarPrefixCode main_code_;
  RarPrefixCode distance_code_;
  RarPrefixCode low_distance_code_;
  RarPrefixCode length_code_;
  std::array<uint32_t, 4> distances_ = {};
  uint32_t length_ = 0;
  uint32_t low_distance_ = 0;
  int low_distance_repeats_ = 0;

  Rar3FilterCalls filter_calls_;
  std::deque<Rar3FilterUse> filters_;

  // How many bytes PPMd made: it is far slower than the other method.
  uint64_t ppmd_unpacked_ = 0;
};

// About how long a processor core takes to unpack so much, of which PPMd takes
// `ppmd_packed` and makes `ppmd_unpacked`.
double Rar3Seconds(uint64_t packed, uint64_t unpacked, uint64_t ppmd_packed,
                   uint64_t ppmd_unpacked);

}  // namespace refold

#endif  // REFOLD_RAR3_DECODER_H_

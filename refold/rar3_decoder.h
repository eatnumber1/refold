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
#include "refold/window_reads.h"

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

  // As those of ByteSource, for the file that is being read and what a solid
  // one behind it needs. The `packed` of Begin has to have them too. Restore
  // is for a new decoder, with the same of a source that was just opened.
  absl::Status Save(std::string &state);
  absl::Status SaveNeeded(std::string &needed);
  absl::Status Restore(ByteSource &packed, Decoder &state, Decoder &needed);
  ByteSource::Forgets forgets() const;

  // How many bytes PPMd took and made: it is far slower than the other method.
  uint64_t ppmd_packed() const;
  uint64_t ppmd_unpacked() const { return ppmd_unpacked_; }

  // Tells `listener`, which must outlive the decoder, or nobody if it is null,
  // what the files say from now on.
  void set_listener(Rar3Listener *absl_nullable listener) {
    listener_ = listener;
  }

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

  // Unpacked bytes, which stay until the next call; none at the end.
  absl::StatusOr<std::span<const uint8_t>> Next();
  // Unpacks until `goal` bytes were unpacked in all, or a filter comes, or the
  // file ends.
  absl::Status Unpack(uint64_t goal);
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
  // Fills filtered_ with the output of the first filter, and of those after it
  // that are for the same bytes.
  absl::Status RunFilters();

  void Tell(const Rar3Step &step) {
    if (listener_ != nullptr) listener_->OnStep(step);
  }
  void Put(uint8_t byte);
  void Copy(uint64_t distance, uint64_t length);
  // Notes that a copy is about to read what lies before a checkpoint.
  void Note(uint64_t distance, uint64_t length);

  Rar3Listener *absl_nullable listener_ = nullptr;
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
  Rar3Lengths lengths_ = {};
  Code main_code_;
  Code distance_code_;
  Code low_distance_code_;
  Code length_code_;
  std::array<uint32_t, 4> distances_ = {};
  uint32_t length_ = 0;
  uint32_t low_distance_ = 0;
  int low_distance_repeats_ = 0;

  Rar3FilterCalls filter_calls_;
  std::deque<Rar3FilterUse> filters_;
  std::vector<uint8_t> filtered_;

  // What was read since the last Save. None before the first.
  std::optional<WindowReads> reads_;
  uint64_t ppmd_unpacked_ = 0;
};

}  // namespace refold

#endif  // REFOLD_RAR3_DECODER_H_

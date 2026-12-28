// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unpacks the files of a rar archive, which may need those before them.
#ifndef REFOLD_RAR_DECODER_H_
#define REFOLD_RAR_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"
#include "refold/rar_bits.h"
#include "refold/window_reads.h"

namespace refold {

// What the versions of RAR have in common: a window that outlives a file, and
// filters for stretches of what is unpacked.
class RarDecoder {
 public:
  virtual ~RarDecoder();
  RarDecoder(const RarDecoder &) = delete;
  RarDecoder &operator=(const RarDecoder &) = delete;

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
  virtual ByteSource::Forgets forgets() const = 0;

  // About how long a processor core took to make `unpacked` bytes of `packed`.
  virtual double Seconds(uint64_t packed, uint64_t unpacked) const = 0;

 protected:
  // `window` is how far a copy can go back. As much as `most_waiting` can wait
  // for a filter.
  RarDecoder(uint64_t window, uint64_t most_waiting);

  // Leaves the old file for a new one, before the input is that of the new one.
  // An error is why no solid one can begin.
  virtual absl::Status BeginFile() = 0;
  // Forgets what files before this one left.
  virtual void Forget() = 0;
  // Unpacks until `goal` bytes were unpacked in all, or a filter comes, or the
  // file ends.
  virtual absl::Status Unpack(uint64_t goal) = 0;
  // The bytes that the first filter is for, if there is one. They are not
  // before those that were taken.
  virtual std::optional<ByteRange> FirstFilter() const = 0;
  // Undoes the first filter in `data`, which begins at `offset` in the file,
  // and those after it that are for the same bytes.
  virtual absl::Status RunFilters(uint32_t offset,
                                  std::vector<uint8_t> &data) = 0;
  virtual void DropFilters() = 0;
  virtual absl::Status SaveState(std::string &state) = 0;
  virtual void SaveStateNeeded(std::string & /*needed*/) {}
  // The input and the window are there already. The filters have to be for
  // bytes from taken() on.
  virtual absl::Status RestoreState(Decoder &state, Decoder &needed) = 0;

  RarInput &input() { return *input_; }
  uint64_t unpacked() const { return unpacked_; }
  uint64_t taken() const { return taken_; }
  bool ended() const { return ended_; }
  // Whether no more is read of the input.
  bool is_stopped() const { return ended_ || !failed_.ok(); }
  void set_ended(bool ended) { ended_ = ended; }
  // Whether all bytes that were made ready were read.
  bool is_drained() const { return ready_.empty(); }

  void Put(uint8_t byte) {
    ring_[end_] = byte;
    if (++end_ == ring_.size()) end_ = 0;
    ++unpacked_;
  }
  void Copy(uint64_t distance, uint64_t length);

 private:
  struct FreeRing {
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): it is from calloc.
    void operator()(uint8_t *absl_nullable ring) const { std::free(ring); }
  };

  absl::Status HasMemory() const;
  // Unpacked bytes, which stay until the next call; none at the end.
  absl::StatusOr<std::span<const uint8_t>> Next();
  // Fills filtered_ with those that the first filter is for.
  absl::Status Filter(const ByteRange &range);
  // Notes that a copy is about to read what lies before a checkpoint.
  void Note(WindowReads &reads, uint64_t distance, uint64_t length);

  std::unique_ptr<RarInput> input_;

  const uint64_t window_;
  // Has the byte at each place at that place modulo its size. By calloc, as
  // that of LzmaSource (refold/lzma_source.h). Empty if there is no memory.
  std::unique_ptr<uint8_t[], FreeRing> ring_memory_;
  std::span<uint8_t> ring_;
  // Where the next byte goes.
  size_t end_ = 0;
  // All of these count from the decoder's first byte.
  uint64_t solid_begin_ = 0;
  uint64_t file_begin_ = 0;
  uint64_t unpacked_ = 0;
  uint64_t taken_ = 0;

  // Of the file.
  uint64_t size_ = 0;
  uint64_t read_ = 0;
  bool ended_ = true;
  // Why Unpack could not go on. What it made before that is still handed out.
  absl::Status failed_;
  // Why nothing more is.
  absl::Status status_;
  // The same of what is behind its last byte, which only a solid file needs.
  absl::Status rest_;
  // What Next() returned and Read() has not yet.
  std::span<const uint8_t> ready_;
  std::vector<uint8_t> filtered_;

  // What was read since the last Save. None before the first.
  std::optional<WindowReads> reads_;
};

}  // namespace refold

#endif  // REFOLD_RAR_DECODER_H_

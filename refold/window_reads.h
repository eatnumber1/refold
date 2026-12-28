// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a decoder reads of its own output from before a checkpoint (DESIGN.md,
// "Sparse checkpoints for long streams").
#ifndef REFOLD_WINDOW_READS_H_
#define REFOLD_WINDOW_READS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/encoding.h"

namespace refold {

// The bytes [begin, end) of a stream's output.
struct ByteRange {
  uint64_t begin = 0;
  uint64_t end = 0;

  friend bool operator==(const ByteRange &, const ByteRange &) = default;
};

class WindowReads {
 public:
  // `window` is the farthest that a read goes back. kResourceExhausted if there
  // is no memory for a bit for each byte of it.
  static absl::StatusOr<WindowReads> Create(uint64_t window);

  // Forgets all. From here on the checkpoint is at `position`.
  void Begin(uint64_t position);

  // The output from `position` on was made from `bytes`, which lie `distance`
  // before it: at most the window and `position`. `position` is not before the
  // checkpoint. The bytes themselves are kept if `keep`.
  void OnRead(uint64_t position, uint64_t distance,
              std::span<const uint8_t> bytes, bool keep = true);

  // What was read from before the checkpoint, sorted.
  std::vector<ByteRange> Ranges() const;
  // The bytes of the ranges, in order, if all were kept.
  void ForEachKept(
      absl::FunctionRef<void(std::span<const uint8_t> bytes)> take) const;
  // The memory that the kept bytes take. ForgetKept gives it back.
  uint64_t kept_memory() const;
  void ForgetKept();

  uint64_t checkpoint() const { return checkpoint_; }
  // The first byte before the checkpoint that can be read.
  uint64_t begin() const { return begin_; }

  // Appends both: how many ranges, for each how far it is behind the one before
  // and how long, and all of their bytes.
  void Save(std::string &needed) const;

 private:
  // A stretch of kept bytes: where it begins in the window, and in `kept_`.
  // It ends where the next one begins there. No window has more than 4 GiB.
  struct Piece {
    uint32_t window;
    uint32_t kept;
  };

  WindowReads(uint64_t window, std::unique_ptr<uint64_t[]> read, size_t words);

  std::span<uint64_t> read() const;
  void Keep(uint32_t window, std::span<const uint8_t> bytes);

  uint64_t window_;
  uint64_t checkpoint_ = 0;
  uint64_t begin_ = 0;
  // A bit for each byte from begin_ on: whether it was read.
  std::unique_ptr<uint64_t[]> read_;
  size_t words_;
  // In the order that they were first read in.
  std::vector<uint8_t> kept_;
  std::vector<Piece> pieces_;
};

// Puts back what WindowReads::Save wrote at a checkpoint at `position`, whose
// Create had `reach`. `window`, which is not smaller, has the byte at each
// position of the output at that position modulo its size.
absl::Status RestoreWindow(Decoder &needed, uint64_t position, uint64_t reach,
                           std::span<uint8_t> window);

}  // namespace refold

#endif  // REFOLD_WINDOW_READS_H_

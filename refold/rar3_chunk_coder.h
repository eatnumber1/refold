// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the choices that a packer for RAR 3 or 4 made for a stretch of files
// (rar3_steps.h), in as little as it takes to tell them from those that can be
// foreseen. Both directions need the unpacked bytes, before a filter was
// undone, of the stretch, and the same ones of the window before it: all of
// them, or only the last ones or none. Each match with one that is not there
// takes some bytes more.
//
// A chunk is stored as
//   8 bytes   how long the first of the two parts after them is
//   outline   where blocks and files begin and end, and all of PPMd
//   steps     the steps of LZ, and the codes of its blocks
// each by a ChoiceCoder. So the outline says alone what a model of PPMd
// learned from.
//
// Stored data depends on all that the .cc file does.
#ifndef REFOLD_RAR3_CHUNK_CODER_H_
#define REFOLD_RAR3_CHUNK_CODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/rar3_steps.h"
#include "refold/rar3_writer.h"

namespace refold {

// One thing in a chunk, which are in its lists in the same order.
struct Rar3Event {
  enum class Kind : uint8_t {
    // No more.
    kStop,
    // `value` is 1 if the file is solid.
    kBegin,
    // `value` is the padding, and tails has what is behind it.
    kEnd,
    kLzHeader,
    // Steps of `size` bytes in all.
    kLz,
    // `value` is that of the step.
    kLzEnd,
    kPpmdHeader,
    // Literals and runs of `size` bytes in all.
    kPpmd,
    // A copy of `size` bytes from `distance`.
    kPpmdCopy,
    kPpmdEnd,
    // The next of the filters' calls, which are not stored with the chunk.
    kFilter,
  };
  Kind kind = Kind::kStop;
  uint8_t value = 0;
  uint32_t size = 0;
  uint32_t distance = 0;
};

// A step of LZ within a block. The bytes of literals are known.
struct Rar3ShortStep {
  Rar3Step::Kind kind = Rar3Step::Kind::kLiteral;
  // kOldDistance's.
  uint8_t value = 0;
  bool same_low = false;
  uint16_t length = 1;
  uint32_t distance = 0;
};

// A run of PPMd, `place` bytes behind the beginning of its chunk.
struct Rar3PpmdRun {
  uint32_t place = 0;
  uint32_t length = 0;
};

struct Rar3Chunk {
  // What came before it.
  struct Start {
    Rar3Writer::State writer = {};
    // Of LZ.
    std::array<uint32_t, 4> distances = {};
    uint32_t length = 0;
    // Of the model of PPMd. An order of 0 stands for none, or for one that the
    // chunk does not go on with.
    uint32_t order = 0;
    uint32_t mebibytes = 0;
    uint32_t learned = 0;
    // How many bytes before it a match may reach, at most the window.
    uint32_t reach = 0;
  };
  Start start;
  std::vector<Rar3Event> events;
  std::vector<Rar3ShortStep> steps;
  std::vector<Rar3LzHeader> lz_headers;
  std::vector<Rar3PpmdHeader> ppmd_headers;
  std::vector<Rar3PpmdRun> ppmd_runs;
  std::vector<std::vector<uint8_t>> tails;
};

// The bytes before a chunk, as many as a match may reach at least, and those of
// the chunk from `begin` on.
struct Rar3Raw {
  std::span<const uint8_t> bytes;
  size_t begin = 0;
};

// The most events that a chunk may have, the most blocks of LZ among them, and
// the most bytes in a tail.
inline constexpr size_t kRar3MostEvents = size_t{1} << 20;
inline constexpr size_t kRar3MostLzBlocks = size_t{1} << 14;
inline constexpr size_t kRar3MostTail = size_t{1} << 16;

// How long a run of the byte before `place` could be there: 0 if it is too
// short for one, or if there is no byte before it.
uint32_t Rar3PpmdRunAt(std::span<const uint8_t> bytes, size_t place,
                       size_t first, size_t end);

// `chunk` must be what `raw` was packed with. What it cannot say comes back
// otherwise, so the caller compares.
std::vector<uint8_t> EncodeRar3Chunk(const Rar3Chunk &chunk,
                                     const Rar3Raw &raw);

// kDataLoss for what is none. Else it need not be right, but its events have as
// many bytes as `raw`.
absl::StatusOr<Rar3Chunk> DecodeRar3Chunk(std::span<const uint8_t> stored,
                                          const Rar3Raw &raw);
// Without the steps, the headers of LZ and the tails.
absl::StatusOr<Rar3Chunk> DecodeRar3Outline(std::span<const uint8_t> stored,
                                            const Rar3Raw &raw);

}  // namespace refold

#endif  // REFOLD_RAR3_CHUNK_CODER_H_

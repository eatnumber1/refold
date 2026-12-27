// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the settings with which zlib makes a Deflate stream again, bit for bit
// (DESIGN.md, "Recompression").
#ifndef REFOLD_ZLIB_MATCHER_H_
#define REFOLD_ZLIB_MATCHER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"

namespace refold {

struct ZlibSettings {
  int level = 0;
  // zlib's memLevel: 8 is its default, and 9 its most.
  int memory = 0;

  bool operator==(const ZlibSettings &) const = default;
};

struct ZlibMatch {
  // Those that make the stream, as far as it was compared.
  std::vector<ZlibSettings> settings;
  // How many bytes of the stream the best settings make before the first that
  // differs.
  uint64_t longest_prefix = 0;
  // Whether the whole stream was compared, or differed from all of them.
  bool is_complete = true;
};

// How much of a Deflate stream is made again. One that is the same for this
// long can hardly differ later.
inline constexpr uint64_t kMostRecompressed = uint64_t{64} << 20;

class ZlibMatcher {
 public:
  // Compares what the first `limit` bytes are packed to: the slowest settings
  // pack a few MiB a second. `packed` is the stream. It is read little further
  // than what the bytes that Update got are packed to, until all the settings
  // have failed.
  static absl::StatusOr<std::unique_ptr<ZlibMatcher>> Create(
      std::unique_ptr<ByteSource> packed, uint64_t limit);
  ~ZlibMatcher();
  ZlibMatcher(const ZlibMatcher &) = delete;
  ZlibMatcher &operator=(const ZlibMatcher &) = delete;

  // The next bytes that the stream unpacks to.
  absl::Status Update(std::span<const uint8_t> data);
  absl::StatusOr<ZlibMatch> Finish();

 private:
  class Candidate;

  ZlibMatcher(std::unique_ptr<ByteSource> packed, uint64_t limit);

  void Stop();
  absl::Status Compress(std::span<const uint8_t> data, bool finish);
  // Compares what a candidate made from `position` on; false at a difference.
  absl::StatusOr<bool> Matches(uint64_t position,
                               std::span<const uint8_t> made);

  std::unique_ptr<ByteSource> packed_;
  // The bytes of the stream from kept_begin_ on, for the slowest candidate.
  std::deque<uint8_t> kept_;
  uint64_t kept_begin_ = 0;
  std::vector<std::unique_ptr<Candidate>> candidates_;
  std::vector<uint8_t> out_;
  // How many more bytes are to be compared.
  uint64_t left_;
  ZlibMatch match_;
};

}  // namespace refold

#endif  // REFOLD_ZLIB_MATCHER_H_

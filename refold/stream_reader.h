// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the members of an archive that is one stream, in their order.
#ifndef REFOLD_STREAM_READER_H_
#define REFOLD_STREAM_READER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/clocks.h"

namespace refold {

struct StreamEntry {
  std::string name;
  uint64_t size = 0;
  // Those of its bytes that a sparse file in a tar archive does not store.
  uint64_t hole_bytes = 0;
  bool directory = false;
  // A symbolic or a hard one.
  bool link = false;
  // One with contents, or a file without.
  bool regular = false;
  bool encrypted = false;
  bool modification_time = false;
  bool attributes = false;
};

class StreamReader {
 public:
  StreamReader() = default;
  virtual ~StreamReader();
  StreamReader(const StreamReader &) = delete;
  StreamReader &operator=(const StreamReader &) = delete;

  // The next member, nullopt at the end. An error of any call is kUnimplemented
  // for what the reader cannot unpack, kDataLoss for what it takes for damage,
  // kCancelled soon after a signal to stop, and else that of a system call.
  virtual absl::StatusOr<std::optional<StreamEntry>> Next() = 0;
  // The next bytes of the member; 0 at its end.
  virtual absl::StatusOr<size_t> Read(std::span<uint8_t> out) = 0;
  // Whether the members after an error can still be read.
  virtual bool can_go_on() const = 0;

  // Reads what is left of the volumes, and returns the BLAKE3 of each.
  virtual absl::StatusOr<std::vector<std::string>> HashVolumes() = 0;
  // How many of the bytes behind the archive's end are not zero, once
  // HashVolumes has read them; 0 if the reader does not know that end.
  virtual uint64_t bytes_after_end() const = 0;
  // What the hashes took so far.
  virtual const Clocks &hash_clocks() const = 0;
};

}  // namespace refold

#endif  // REFOLD_STREAM_READER_H_

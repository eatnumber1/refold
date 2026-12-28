// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The packed bytes of many Deflate streams, one after another, made again from
// what they unpack to and one record (DESIGN.md, "Recompression").
#ifndef REFOLD_DEFLATE_PACK_H_
#define REFOLD_DEFLATE_PACK_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/deflate_run.h"

namespace refold {

// Writes the record.
class DeflatePackWriter {
 public:
  // `out` is an empty file, and must outlive the writer.
  explicit DeflatePackWriter(const bedrock::FileDescriptor &out)
      : table_(out) {}

  // The next stream: `runs` are what SplitDeflate made of `packed`, and what
  // they unpack to lies in `contents` from `offset` on.
  absl::Status Add(const Bytes &packed, std::span<const DeflateRun> runs,
                   const Bytes &contents, uint64_t offset);
  // Returns how many bytes were written. Nothing may follow.
  absl::StatusOr<uint64_t> Finish();

 private:
  absl::Status EndChunk();

  ChunkTableWriter table_;
  // The chunk that is being collected: small streams share one. Its contents
  // have the window of its first run in front of them.
  uint64_t offset_ = 0;
  size_t window_ = 0;
  std::vector<uint8_t> contents_;
  std::vector<uint8_t> packed_;
  std::string runs_;
  uint64_t searched_ = 0;
};

// "deflate-pack": the streams, from the contents and the record. It has no
// parameters.
absl_nonnull std::unique_ptr<const Function> DeflatePackFunction();
// The version before it, whose record does not say how much is searched.
absl_nonnull std::unique_ptr<const Function> DeflatePackFunction2();

}  // namespace refold

#endif  // REFOLD_DEFLATE_PACK_H_

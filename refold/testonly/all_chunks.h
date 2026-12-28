// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_TESTONLY_ALL_CHUNKS_H_
#define REFOLD_TESTONLY_ALL_CHUNKS_H_

#include <cstdint>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"

namespace refold {

inline absl::StatusOr<std::vector<Chunk>> AllChunks(const ChunkTable &table) {
  std::vector<Chunk> chunks;
  for (uint64_t i = 0; i < table.count(); ++i) {
    ASSIGN_OR_RETURN(Chunk chunk, table.ChunkAt(i));
    chunks.push_back(chunk);
  }
  return chunks;
}

}  // namespace refold

#endif  // REFOLD_TESTONLY_ALL_CHUNKS_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What else a chunk of rar4-pack needs than its contents and its packer's
// choices: all of it is in the chunk's own record, so that a reader looks at no
// other chunk to know it.
#ifndef REFOLD_RAR3_CHUNK_HEAD_H_
#define REFOLD_RAR3_CHUNK_HEAD_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/encoding.h"
#include "refold/rar3_chunks.h"
#include "refold/rar3_raw.h"

namespace refold {

struct Rar3ChunkHead {
  // How many bytes before the chunk its matches may reach.
  uint64_t window = 0;
  // If the chunk goes on with a model of PPMd, how many chunks before it the
  // last one is that has symbols. 0 if there is none.
  uint64_t back = 0;
  // The calls of filters in its packed bytes.
  std::vector<Rar3FilterCallBytes> calls = {};
  // Those over any byte of the window and the chunk, which lie as ReadRar3Raw
  // wants them.
  std::vector<Rar3FilterGroup> groups = {};
  std::vector<Rar3Patch> patches = {};
};

// Which chunk it is, and where its contents are among those of all.
struct Rar3ChunkPlace {
  uint64_t index = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
  // Of all chunks.
  uint64_t contents_size = 0;
};

// The head of a chunk whose contents begin at `offset`.
void AppendRar3ChunkHead(std::string &out, const Rar3ChunkHead &head,
                         uint64_t offset);
// Takes it from the front. kDataLoss for one that the writer never makes, such
// as one with a group that does not lie in the contents.
absl::StatusOr<Rar3ChunkHead> TakeRar3ChunkHead(Decoder &decoder,
                                                const Rar3ChunkPlace &chunk);

}  // namespace refold

#endif  // REFOLD_RAR3_CHUNK_HEAD_H_

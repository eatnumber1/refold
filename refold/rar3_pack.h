// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The packed bytes of files that RAR 3 or 4 packed, one after another, made
// again from their contents and one record (DESIGN.md, "Recompression").
#ifndef REFOLD_RAR3_PACK_H_
#define REFOLD_RAR3_PACK_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/rar3_chunk_head.h"
#include "refold/rar3_chunks.h"

namespace refold {

struct Rar3PackedFile {
  std::shared_ptr<const Bytes> packed;
  // Of its contents.
  uint64_t size = 0;
  // Whether it needs those before it.
  bool solid = false;
};

// Unpacks files, and writes the record.
class Rar3PackWriter {
 public:
  // Both files are empty, and must outlive the writer.
  Rar3PackWriter(const bedrock::FileDescriptor &contents,
                 const bedrock::FileDescriptor &record,
                 const Rar3ChunkLimits &limits = {})
      : limits_(limits), contents_(contents), table_(record) {}

  struct Added {
    // How many of the files, from the first on, can be made again. Only these
    // were added.
    size_t files = 0;
    // Why the next one cannot, or OK. kResourceExhausted if it was too long,
    // kDataLoss if it is damaged, and kUnimplemented if refold has no way to
    // store the choices of its packer.
    absl::Status why;
  };
  // The next files. Only the first of them is not solid. `take_unpacked` says
  // whether there is room for so many bytes more.
  absl::StatusOr<Added> Add(std::span<const Rar3PackedFile> files,
                            absl::FunctionRef<bool(uint64_t)> take_unpacked);
  // Nothing may follow. Returns how long the record is. The file of the
  // contents has contents_size() bytes then.
  absl::StatusOr<uint64_t> Finish();

  uint64_t contents_size() const { return contents_size_; }

 private:
  class Run;
  // A chunk that is not in the table yet.
  struct Waiting {
    uint64_t offset = 0;
    Rar3ChunkBuilder::Built built;
    // What it was packed from.
    std::vector<uint8_t> raw;
    size_t raw_begin = 0;
    Rar3ChunkHead head = {};
  };

  // Puts the chunk of the last files into the table.
  absl::Status Flush();
  absl::Status AddChunk(uint64_t offset, uint64_t size,
                        std::span<const uint8_t> packed, Rar3ChunkHead &head,
                        bool goes_on, bool has_symbols, std::string_view coded);

  const Rar3ChunkLimits limits_;
  const bedrock::FileDescriptor &contents_;
  uint64_t contents_size_ = 0;
  ChunkTableWriter table_;
  // Small files share a chunk, so the last one waits for more of them.
  std::optional<Waiting> last_;
  // How many are in the table, and the index of the last with symbols of PPMd.
  uint64_t chunks_ = 0;
  std::optional<uint64_t> last_symbols_;
};

// "rar4-pack": the packed files, from their contents and the record. It has no
// parameters.
std::shared_ptr<const Function> Rar4PackFunction();

// Makes each chunk whose packer went on with a model of PPMd without any chunk
// before it, as a read of its middle does, and compares it with `packed`.
// Reading all in order does so for the others. kDataLoss for one that differs.
absl::Status CheckRar3Pack(std::shared_ptr<const Bytes> contents,
                           std::shared_ptr<const Bytes> record,
                           const Bytes &packed);

}  // namespace refold

#endif  // REFOLD_RAR3_PACK_H_

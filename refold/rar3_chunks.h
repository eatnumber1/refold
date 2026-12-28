// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Cuts what RAR 3 or 4 packed into chunks of choices (rar3_chunk_coder.h), and
// makes the packed bytes from them again.
#ifndef REFOLD_RAR3_CHUNKS_H_
#define REFOLD_RAR3_CHUNKS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "refold/rar3_chunk_coder.h"
#include "refold/rar3_steps.h"
#include "refold/rar3_writer.h"

namespace refold {

// The most unpacked bytes of a chunk.
inline constexpr size_t kRar3MostChunk = size_t{6} << 20;

using Rar3FilterCallBytes = std::vector<uint8_t>;

// How chunks are cut, which is no part of how they are stored.
struct Rar3ChunkLimits {
  // A chunk ends where the next block of LZ, or step of PPMd, begins after so
  // many unpacked bytes, or at the latest after kRar3MostChunk.
  size_t usual_size = size_t{4} << 20;
  // Sound and video hardly repeat what is far before. Then a chunk ends already
  // where a block of LZ begins after so many, or at the latest after half as
  // many again.
  size_t alone_size = size_t{512} << 10;
  // And after so many packed bytes.
  size_t most_packed = size_t{6} << 20;
  // A chunk that goes on with a model of PPMd needs all symbols that the model
  // learned from. There are at most so many, in chunks that unpack to at most
  // so much.
  uint64_t most_learned = uint64_t{32} << 20;
  uint64_t most_replayed = uint64_t{128} << 20;
};

// Listens to a decoder.
class Rar3ChunkBuilder final : public Rar3Listener {
 public:
  // What was between two cuts.
  struct Built {
    Rar3Chunk chunk;
    // How many unpacked bytes it has.
    size_t size = 0;
    std::vector<uint8_t> packed;
    std::vector<Rar3FilterCallBytes> filters;
    // Symbols of PPMd.
    uint64_t symbols = 0;
    // So few matches reach before the chunk that it is smaller, or hardly
    // larger, when it is stored without the bytes there.
    bool is_alone = false;
  };

  explicit Rar3ChunkBuilder(const Rar3ChunkLimits &limits = {})
      : limits_(limits) {}

  // Files follow one another as in the archive, each from Begin to End, with
  // what the decoder says between them. `rest` are the file's packed bytes from
  // file_size() on.
  void Begin(bool solid);
  void End(std::span<const uint8_t> rest);
  // After the last file.
  void Finish();

  // How many whole bytes were written since the file began. The bits behind
  // them, if there are any, are the first ones of the next byte.
  uint64_t file_size();

  // The chunks that are done, for the caller to take out.
  std::vector<Built> &built() { return built_; }
  // kUnimplemented if there was something that a chunk cannot say.
  const absl::Status &status() const { return status_; }

  void OnLzBlock(const Rar3LzHeader &header) override;
  void OnPpmdBlock(const Rar3PpmdHeader &header) override;
  void OnStep(const Rar3Step &step) override;
  void OnFilter(std::span<const uint8_t> call) override;

 private:
  void Check(const absl::Status &status) { status_.Update(status); }
  void Refuse();
  // Ends the chunk.
  void Close();
  // Ends it, and begins one that goes on where it was.
  void Cut();
  // Of the chunk since its last piece ended: whether few matches in it reach
  // before it.
  bool HardlyMatches();
  // Ends a piece that has `least` unpacked bytes. If it hardly matches, so does
  // the chunk.
  void EndPieceAfter(size_t least);
  // Cuts after `most` unpacked bytes, or if another limit is reached.
  void CutAfter(size_t most);
  // The chunk goes on with the model that was there where it begins.
  void UseModel();
  // After the writer got what is no longer than one step. `written` and
  // `learned` are what its model said before.
  void CountSymbols(uint64_t written, uint64_t learned);
  void Add(const Rar3Event &event);
  // Adds bytes to the last event, or to a new one of `kind`.
  void Extend(Rar3Event::Kind kind, uint32_t size);

  const Rar3ChunkLimits limits_;
  Rar3Writer writer_;
  Built now_;
  // The place in the chunk where the piece begins that is looked at, how many
  // packed bytes were before it, and how many matches reach before it.
  struct Piece {
    size_t begin = 0;
    size_t packed_begin = 0;
    uint64_t far_matches = 0;
  };
  Piece piece_;
  std::vector<Built> built_;
  // Of the start of the next chunk.
  Rar3Chunk::Start history_;
  // What file_size() is without the bytes that were not cut off yet, modulo
  // 2^64.
  uint64_t file_size_ = 0;
  // How many bytes there are since the last file that is not solid began.
  uint64_t place_ = 0;
  // What the chunks before this one unpack to that have symbols which the model
  // has learned from.
  uint64_t replayed_ = 0;
  // Whether the chunk goes on with the model that it began with, and whether it
  // has begun another.
  bool uses_model_ = false;
  bool has_new_model_ = false;
  absl::Status status_;
};

// Brings `writer` to where a chunk starts. `symbols` end with those that the
// model has learned from.
absl::Status StartRar3Writer(const Rar3Chunk::Start &start,
                             std::span<const uint8_t> symbols,
                             Rar3Writer &writer);

// Writes the bytes of `chunk`, whose unpacked bytes are `raw`, to `writer`,
// which must be where the chunk starts. `filters` are its filters' calls.
absl::Status WriteRar3Chunk(const Rar3Chunk &chunk, const Rar3Raw &raw,
                            std::span<const Rar3FilterCallBytes> filters,
                            Rar3Writer &writer);

// Appends what a model of PPMd learns from in the chunk. An outline is enough.
absl::Status AppendPpmdSymbols(const Rar3Chunk &chunk, const Rar3Raw &raw,
                               std::span<const Rar3FilterCallBytes> filters,
                               std::vector<uint8_t> &symbols);

}  // namespace refold

#endif  // REFOLD_RAR3_CHUNKS_H_

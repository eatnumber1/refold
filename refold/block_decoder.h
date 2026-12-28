// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Decodes a block of a 7z archive from front to back: every coder that the
// LZMA SDK decodes, linked as the block's header says.
#ifndef REFOLD_BLOCK_DECODER_H_
#define REFOLD_BLOCK_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/deflate_source.h"
#include "refold/lzma_source.h"

namespace refold {

// The method as 7-Zip's listing writes it, or its number in hexadecimal.
std::string MethodName(Method method);

// The names of the block's coders in the order of its header: "LZMA2 BCJ".
std::string MethodNames(const Block &block);

// The format of an LZMA or LZMA2 coder, nullopt for any other.
std::optional<LzmaFormat> LzmaFormatOf(const Coder &coder);

// The same for Deflate and Deflate64.
std::optional<DeflateFormat> DeflateFormatOf(const Coder &coder);

struct PpmdProps {
  unsigned order = 0;
  uint32_t memory = 0;
};
absl::StatusOr<PpmdProps> ParsePpmdProps(std::span<const uint8_t> props);

// The memory that decoding the block keeps: LZMA dictionaries, no longer than
// what they hold, Deflate windows, and PPMd models.
absl::StatusOr<uint64_t> DecoderMemory(const Block &block);

// About how long a processor core takes to unpack so much of the block, for
// `packed` and `unpacked` bytes of it: rather more than it takes.
double DecodeSeconds(const Block &block, uint64_t packed, uint64_t unpacked);

// Whether the sources have checkpoints (ByteSource::Save). zlib has none, so
// Deflate is then decoded by DeflateSource.
enum class Checkpoints : uint8_t { kNo, kYes };

// Opens the packed bytes that Block::inputs[index] names.
using PackedOpener =
    absl::FunctionRef<std::unique_ptr<ByteSource>(size_t index)>;

// The input `index` of the block's coders, and the block's whole output.
absl::StatusOr<std::unique_ptr<ByteSource>> OpenInput(
    const Block &block, size_t index, PackedOpener open_packed,
    Checkpoints checkpoints = Checkpoints::kNo);
absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(
    const Block &block, PackedOpener open_packed,
    Checkpoints checkpoints = Checkpoints::kNo);
// The same, straight from the archive's file, which must outlive the source.
absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(
    const Bytes &file, const Block &block,
    Checkpoints checkpoints = Checkpoints::kNo);
absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(
    const bedrock::FileDescriptor &file, const Block &block);

}  // namespace refold

#endif  // REFOLD_BLOCK_DECODER_H_

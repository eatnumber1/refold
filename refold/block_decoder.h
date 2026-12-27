// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Decodes a block of a 7z archive from front to back: every coder that the
// LZMA SDK decodes, linked as the block's header says.
#ifndef REFOLD_BLOCK_DECODER_H_
#define REFOLD_BLOCK_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/lzma_source.h"

namespace refold {

// The method as 7-Zip's listing writes it, or its number in hexadecimal.
std::string MethodName(Method method);

// The names of the block's coders in the order of its header: "LZMA2 BCJ".
std::string MethodNames(const Block &block);

// The format of an LZMA or LZMA2 coder, nullopt for any other.
std::optional<LzmaFormat> LzmaFormatOf(const Coder &coder);

// The memory that decoding the block keeps: LZMA dictionaries, no longer than
// what they hold, and PPMd models.
absl::StatusOr<uint64_t> DecoderMemory(const Block &block);

// The input `index` of the block's coders, and the block's whole output.
// `file` must outlive the source.
absl::StatusOr<std::unique_ptr<ByteSource>> OpenInput(
    const bedrock::FileDescriptor &file, const Block &block, size_t index);
absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(
    const bedrock::FileDescriptor &file, const Block &block);

}  // namespace refold

#endif  // REFOLD_BLOCK_DECODER_H_

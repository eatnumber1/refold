// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the headers of a 7z archive: its blocks, the coders each is made
// with, and where their packed bytes lie in the file.
#ifndef REFOLD_ARCHIVE_7Z_H_
#define REFOLD_ARCHIVE_7Z_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"

namespace refold {

// The ids of coders in a 7z header (7-Zip's DOC/Methods.txt).
enum class Method : uint32_t {
  kCopy = 0,
  kDelta = 3,
  kArm64 = 0xA,
  kRiscv = 0xB,
  kLzma2 = 0x21,
  kLzma = 0x30101,
  kX86 = 0x3030103,
  kBcj2 = 0x303011B,
  kPowerPc = 0x3030205,
  kIa64 = 0x3030401,
  kArm = 0x3030501,
  kArmThumb = 0x3030701,
  kSparc = 0x3030805,
  kPpmd = 0x30401,
  // Known by name only: nothing here decodes them.
  kDeflate = 0x40108,
  kDeflate64 = 0x40109,
  kBzip2 = 0x40202,
  kAes = 0x6F10701,
};

struct Coder {
  // Any number that a header holds, not only an enumerator.
  Method method = Method::kCopy;
  std::vector<uint8_t> props;
  uint64_t unpacked_size = 0;
  // Indexes into Block::inputs: BCJ2 has four, every other coder one.
  std::vector<size_t> inputs;
};

// What a coder reads: the output of another, or a stretch of the file.
struct CoderInput {
  std::optional<size_t> coder;
  uint64_t offset = 0;
  uint64_t size = 0;
};

// A file's bytes in a block's output, in the order they lie there.
struct Member {
  uint64_t size = 0;
  std::optional<uint32_t> crc32;
};

// One compressed stream, which holds many files in a solid archive. Each coder
// is reached from the main one exactly once.
struct Block {
  std::vector<Coder> coders;
  std::vector<CoderInput> inputs;
  // The coder whose output is the block's.
  size_t main_coder = 0;
  uint64_t packed_size = 0;
  std::vector<Member> members;

  uint64_t unpacked_size() const { return coders[main_coder].unpacked_size; }
};

struct Archive7z {
  // An error stands for a block whose coders cannot be described here.
  std::vector<absl::StatusOr<Block>> blocks;
};

// Memory grows with the archive's own header: about 100 bytes a file.
absl::StatusOr<Archive7z> ReadArchive7z(const bedrock::FileDescriptor &file);

}  // namespace refold

#endif  // REFOLD_ARCHIVE_7Z_H_

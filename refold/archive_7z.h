// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the headers of a 7z archive: its blocks, the coders each is made
// with, and where their packed bytes lie in the file.
#ifndef REFOLD_ARCHIVE_7Z_H_
#define REFOLD_ARCHIVE_7Z_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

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
  kDeflate = 0x40108,
  kDeflate64 = 0x40109,
  // Known by name only: nothing here decodes them.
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
  // The last characters of its name, such as ".bin"; "?" for one that is not
  // ASCII.
  std::string name_end;
  // VolumeSet of its name.
  uint64_t volume_set = 0;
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

// What a header says of the archive's files, in blocks or not.
struct ArchiveFacts {
  uint64_t files = 0;
  uint64_t empty_files = 0;
  uint64_t directories = 0;
  // Entries with each property. The SDK passes over access times.
  uint64_t with_modification_time = 0;
  uint64_t with_creation_time = 0;
  uint64_t with_attributes = 0;
  // Entries whose name another one before it has.
  uint64_t duplicate_names = 0;
  // Names that would leave the directory they are unpacked in, or that hold a
  // backslash, a drive's colon or a control character.
  uint64_t unsafe_names = 0;
  // The packed streams of the blocks lie in [packed_begin, packed_end) of the
  // file; all else is the header.
  uint64_t packed_begin = 0;
  uint64_t packed_end = 0;
};

struct Archive7z {
  ArchiveFacts facts;
  // An error stands for a block whose coders cannot be described here.
  std::vector<absl::StatusOr<Block>> blocks;
};

// kOutOfRange stands for a header larger than any that is read.
// Memory grows with the archive's own header: about 100 bytes a file.
absl::StatusOr<Archive7z> ReadArchive7z(const Bytes &file);
absl::StatusOr<Archive7z> ReadArchive7z(const bedrock::FileDescriptor &file);

}  // namespace refold

#endif  // REFOLD_ARCHIVE_7Z_H_

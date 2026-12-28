// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_7z.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/hash/hash.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "lzma_sdk/7z.h"
#include "lzma_sdk/7zTypes.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"
#include "refold/member_name.h"
#include "refold/sdk.h"

namespace refold {
namespace {

// The archive's file as the SDK reads it.
struct SdkFile {
  // First, so that the SDK's pointer to it is a pointer to the whole.
  ISeekInStream interface;
  const Bytes *absl_nonnull file;
  Int64 position = 0;
  // The first failed read, which the SDK's error code cannot carry.
  absl::Status status;
};

SdkFile &FromInterface(ISeekInStreamPtr interface) {
  return *reinterpret_cast<SdkFile *>(const_cast<ISeekInStream *>(interface));
}

SRes ReadSdkFile(ISeekInStreamPtr interface, void *buffer, size_t *size) {
  SdkFile &file = FromInterface(interface);
  // The SDK reads past the end to find it, but never before the beginning.
  uint64_t position = static_cast<uint64_t>(file.position);
  uint64_t end = file.file->size();
  *size = static_cast<size_t>(
      std::min<uint64_t>(*size, position < end ? end - position : 0));
  file.status = file.file->ReadAt(
      position, bedrock::SpanOf(static_cast<uint8_t *>(buffer), *size));
  if (!file.status.ok()) return SZ_ERROR_READ;
  file.position += static_cast<Int64>(*size);
  return SZ_OK;
}

SRes SeekSdkFile(ISeekInStreamPtr interface, Int64 *position, ESzSeek origin) {
  SdkFile &file = FromInterface(interface);
  Int64 base = 0;
  switch (origin) {
    case SZ_SEEK_SET:
      break;
    case SZ_SEEK_CUR:
      base = file.position;
      break;
    case SZ_SEEK_END:
      base = static_cast<Int64>(file.file->size());
      break;
  }
  // A damaged header may lead anywhere.
  if (*position < -base) return SZ_ERROR_ARCHIVE;
  file.position = base + *position;
  *position = file.position;
  return SZ_OK;
}

// The most that is read of a header, which may be compressed to next to
// nothing.
constexpr size_t kMostBlocks = 1'000'000;
constexpr size_t kMostFiles = 10'000'000;
constexpr size_t kMostHeaderMemory = size_t{1} << 30;

// Gives the SDK memory for a header, up to a limit.
struct HeaderAllocator {
  // First, as in SdkFile.
  ISzAlloc interface = {
      .Alloc = [](ISzAllocPtr allocator, size_t size) -> void * {
        HeaderAllocator &self = *reinterpret_cast<HeaderAllocator *>(
            const_cast<ISzAlloc *>(allocator));
        if (size > self.left) {
          self.is_used_up = true;
          return nullptr;
        }
        self.left -= size;
        return SdkAllocator()->Alloc(SdkAllocator(), size);
      },
      .Free =
          [](ISzAllocPtr, void *address) {
            SdkAllocator()->Free(SdkAllocator(), address);
          }};
  // What is freed is not given back. It is little beside the rest.
  size_t left = kMostHeaderMemory;
  bool is_used_up = false;
};

// Whether each coder is reached from the main one. A header may link the
// others in a circle, which has no first byte to decode.
bool AllCodersReached(const Block &block) {
  std::vector<size_t> reached = {block.main_coder};
  for (size_t next = 0; next < reached.size(); ++next) {
    for (size_t input : block.coders[reached[next]].inputs) {
      // The SDK has checked that no two inputs name the same coder.
      if (std::optional<size_t> coder = block.inputs[input].coder) {
        reached.push_back(*coder);
      }
    }
  }
  return reached.size() == block.coders.size();
}

// The name of file `index`.
std::u16string NameOf(const CSzArEx &archive, size_t index) {
  // With the 0 at its end.
  std::vector<UInt16> units(SzArEx_GetFileNameUtf16(&archive, index, nullptr));
  SzArEx_GetFileNameUtf16(&archive, index, units.data());
  units.pop_back();
  return std::u16string(units.begin(), units.end());
}

std::vector<Member> MembersOf(const CSzArEx &archive, UInt32 folder) {
  // The SDK makes none of the tables below for a header that lists no files.
  if (archive.NumFiles == 0) return {};
  std::span<const UInt32> first_file =
      bedrock::SpanOf(archive.FolderToFile, size_t{archive.db.NumFolders} + 1);
  std::span<const UInt32> folder_of =
      bedrock::SpanOf(archive.FileToFolder, archive.NumFiles);
  std::span<const UInt64> positions =
      bedrock::SpanOf(archive.UnpackPositions, size_t{archive.NumFiles} + 1);
  // One bit a file, the first file's the highest; null if no file has a CRC.
  std::span<const Byte> has_crc = bedrock::SpanOf(
      archive.CRCs.Defs,
      archive.CRCs.Defs == nullptr ? 0 : (size_t{archive.NumFiles} + 7) / 8);
  std::span<const UInt32> crcs = bedrock::SpanOf(
      archive.CRCs.Vals, archive.CRCs.Vals == nullptr ? 0 : archive.NumFiles);
  std::vector<Member> members;
  for (size_t i = first_file[folder]; i < first_file[folder + 1]; ++i) {
    // An empty file or a directory stands between the files of a block.
    if (folder_of[i] != folder) continue;
    std::u16string name = NameOf(archive, i);
    Member member = {.size = positions[i + 1] - positions[i],
                     .crc32 = {},
                     .name_end = NameEnd(name),
                     .volume_set = VolumeSet(name)};
    if (!has_crc.empty() && (has_crc[i / 8] & (0x80U >> (i % 8))) != 0) {
      member.crc32 = crcs[i];
    }
    members.push_back(std::move(member));
  }
  return members;
}

absl::StatusOr<Block> BlockOf(const CSzArEx &archive, UInt32 index) {
  const CSzAr &db = archive.db;
  size_t folders = size_t{db.NumFolders} + 1;
  std::span<const size_t> offsets =
      bedrock::SpanOf(db.FoCodersOffsets, folders);
  std::span<const Byte> description =
      bedrock::SpanOf(db.CodersData, offsets[folders - 1])
          .subspan(offsets[index], offsets[index + 1] - offsets[index]);
  CSzData data = {.Data = description.data(), .Size = description.size()};
  CSzFolder folder = {};
  RETURN_IF_ERROR(
      SdkStatus(SzGetNextFolderItem(&folder, &data), "The block's coders"));

  std::span<const UInt32> first_size =
      bedrock::SpanOf(db.FoToCoderUnpackSizes, folders);
  std::span<const UInt64> sizes =
      bedrock::SpanOf(db.CoderUnpackSizes, first_size[folders - 1])
          .subspan(first_size[index]);
  std::span<const UInt64> pack_positions =
      bedrock::SpanOf(db.PackPositions, size_t{db.NumPackStreams} + 1)
          .subspan(bedrock::SpanOf(db.FoStartPackStreamIndex, folders)[index]);

  Block block;
  block.main_coder = folder.UnpackStream;
  for (size_t i = 0; i < folder.NumCoders; ++i) {
    const CSzCoderInfo &info = std::span(folder.Coders)[i];
    std::span<const Byte> props =
        description.subspan(info.PropsOffset, info.PropsSize);
    Coder coder = {.method = static_cast<Method>(info.MethodID),
                   .props = {props.begin(), props.end()},
                   .unpacked_size = sizes[i],
                   .inputs = {}};
    for (size_t j = 0; j < info.NumStreams; ++j) {
      coder.inputs.push_back(block.inputs.size());
      block.inputs.emplace_back();
    }
    block.coders.push_back(std::move(coder));
  }
  for (const CSzBond &bond : std::span(folder.Bonds).first(folder.NumBonds)) {
    block.inputs[bond.InIndex].coder = bond.OutIndex;
  }
  for (size_t i = 0; i < folder.NumPackStreams; ++i) {
    CoderInput &input = block.inputs[std::span(folder.PackStreams)[i]];
    input.offset = archive.dataPos + pack_positions[i];
    input.size = pack_positions[i + 1] - pack_positions[i];
    block.packed_size += input.size;
  }
  if (!AllCodersReached(block)) {
    return absl::DataLossError("The block's coders are linked in a circle");
  }
  block.members = MembersOf(archive, index);
  return block;
}

// How many of the first `count` bits are set. `bits` is null if none is.
uint64_t CountBits(const Byte *bits, UInt32 count) {
  if (bits == nullptr) return 0;
  std::span<const Byte> bytes = bedrock::SpanOf(bits, (size_t{count} + 7) / 8);
  uint64_t set = 0;
  for (size_t i = 0; i < count; ++i) {
    if ((bytes[i / 8] & (0x80U >> (i % 8))) != 0) ++set;
  }
  return set;
}

ArchiveFacts FactsOf(const CSzArEx &archive) {
  const CSzAr &db = archive.db;
  ArchiveFacts facts = {
      .files = archive.NumFiles,
      .with_modification_time = CountBits(archive.MTime.Defs, archive.NumFiles),
      .with_creation_time = CountBits(archive.CTime.Defs, archive.NumFiles),
      .with_attributes = CountBits(archive.Attribs.Defs, archive.NumFiles),
      .packed_begin = archive.dataPos,
      .packed_end = archive.dataPos};
  if (db.NumPackStreams > 0) {
    facts.packed_end += bedrock::SpanOf(
        db.PackPositions, size_t{db.NumPackStreams} + 1)[db.NumPackStreams];
  }
  // The SDK makes none of the tables below for a header that lists no files.
  if (archive.NumFiles == 0) return facts;
  facts.directories = CountBits(archive.IsDirs, archive.NumFiles);
  std::span<const UInt32> folder_of =
      bedrock::SpanOf(archive.FileToFolder, archive.NumFiles);
  constexpr UInt32 kNoFolder = ~UInt32{0};
  facts.empty_files =
      static_cast<uint64_t>(absl::c_count(folder_of, kNoFolder)) -
      facts.directories;
  // Hashes, as there may be millions of names. Two different names with the
  // same 64 bits are too rare to matter to a count.
  absl::flat_hash_set<size_t> names;
  for (size_t i = 0; i < archive.NumFiles; ++i) {
    std::u16string name = NameOf(archive, i);
    if (IsUnsafeName(name)) ++facts.unsafe_names;
    if (!names.insert(absl::HashOf(name)).second) ++facts.duplicate_names;
  }
  return facts;
}

}  // namespace

absl::StatusOr<Archive7z> ReadArchive7z(const Bytes &file) {
  SdkFile sdk_file = {.interface = {.Read = &ReadSdkFile, .Seek = &SeekSdkFile},
                      .file = &file,
                      .status = {}};
  constexpr size_t kLookBuffer = size_t{1} << 16;
  std::vector<Byte> buffer(kLookBuffer);
  CLookToRead2 stream = {};
  LookToRead2_CreateVTable(&stream, 0);
  stream.buf = buffer.data();
  stream.bufSize = buffer.size();
  stream.realStream = &sdk_file.interface;
  LookToRead2_INIT(&stream)

      // The SDK checks the headers with the table that this makes.
      Crc32 crc_table;
  CSzArEx archive;
  SzArEx_Init(&archive);
  HeaderAllocator allocator;
  absl::Cleanup free_archive = [&] {
    SzArEx_Free(&archive, &allocator.interface);
  };
  SRes result = SzArEx_Open(&archive, &stream.vt, &allocator.interface,
                            &allocator.interface);
  RETURN_IF_ERROR(sdk_file.status);
  if (allocator.is_used_up) {
    return absl::OutOfRangeError("A 7z header that needs over a GiB");
  }
  RETURN_IF_ERROR(SdkStatus(result, "7z header"));
  if (archive.db.NumFolders > kMostBlocks || archive.NumFiles > kMostFiles) {
    return absl::OutOfRangeError(
        "More than a million blocks or ten million files");
  }

  Archive7z blocks = {.facts = FactsOf(archive), .blocks = {}};
  for (UInt32 i = 0; i < archive.db.NumFolders; ++i) {
    blocks.blocks.push_back(BlockOf(archive, i));
  }
  return blocks;
}

absl::StatusOr<Archive7z> ReadArchive7z(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadArchive7z(*bytes);
}

}  // namespace refold

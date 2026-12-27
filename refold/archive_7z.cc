// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_7z.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "lzma_sdk/7z.h"
#include "lzma_sdk/7zTypes.h"
#include "refold/sdk.h"

namespace refold {
namespace {

// The archive's file as the SDK reads it.
struct SdkFile {
  // First, so that the SDK's pointer to it is a pointer to the whole.
  ISeekInStream interface;
  const bedrock::FileDescriptor *file;
  Int64 size;
  Int64 position = 0;
  // The first failed read, which the SDK's error code cannot carry.
  absl::Status status;
};

SdkFile &FromInterface(ISeekInStreamPtr interface) {
  return *reinterpret_cast<SdkFile *>(const_cast<ISeekInStream *>(interface));
}

SRes ReadSdkFile(ISeekInStreamPtr interface, void *buffer, size_t *size) {
  SdkFile &file = FromInterface(interface);
  absl::StatusOr<size_t> count = bedrock::syscalls::pread(
      *file.file, buffer, *size, static_cast<off_t>(file.position));
  if (!count.ok()) {
    file.status.Update(count.status());
    return SZ_ERROR_READ;
  }
  *size = *count;
  file.position += static_cast<Int64>(*count);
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
      base = file.size;
      break;
  }
  file.position = base + *position;
  *position = file.position;
  return SZ_OK;
}

// Whether each coder is reached from the main one. A header may link the
// others in a circle, which has no first byte to decode.
bool AllCodersReached(const Block &block) {
  std::vector<size_t> reached = {block.main_coder};
  for (size_t next = 0; next < reached.size(); ++next) {
    for (size_t input : block.coders[reached[next]].inputs) {
      // The SDK has checked that no two inputs name the same coder.
      if (block.inputs[input].coder.has_value()) {
        reached.push_back(*block.inputs[input].coder);
      }
    }
  }
  return reached.size() == block.coders.size();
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
    Member member = {.size = positions[i + 1] - positions[i], .crc32 = {}};
    if (!has_crc.empty() && (has_crc[i / 8] & (0x80U >> (i % 8))) != 0) {
      member.crc32 = crcs[i];
    }
    members.push_back(member);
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

}  // namespace

absl::StatusOr<Archive7z> ReadArchive7z(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(file));
  SdkFile sdk_file = {.interface = {.Read = &ReadSdkFile, .Seek = &SeekSdkFile},
                      .file = &file,
                      .size = stat.st_size,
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
  absl::Cleanup free_archive = [&] { SzArEx_Free(&archive, SdkAllocator()); };
  SRes result =
      SzArEx_Open(&archive, &stream.vt, SdkAllocator(), SdkAllocator());
  RETURN_IF_ERROR(sdk_file.status);
  RETURN_IF_ERROR(SdkStatus(result, "7z header"));

  Archive7z blocks;
  for (UInt32 i = 0; i < archive.db.NumFolders; ++i) {
    blocks.blocks.push_back(BlockOf(archive, i));
  }
  return blocks;
}

}  // namespace refold

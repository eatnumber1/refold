// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/cost_forms.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gtest/gtest.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/LzmaDec.h"
#include "lzma_sdk/LzmaEnc.h"
#include "refold/adpcm_model.h"
#include "refold/adpcm_pack.h"
#include "refold/adx_model.h"
#include "refold/archive_7z.h"
#include "refold/archive_functions.h"
#include "refold/cd_image_split.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/checkpoints.h"
#include "refold/chunk_table.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/deflate_pack.h"
#include "refold/deflate_run.h"
#include "refold/disc_functions.h"
#include "refold/file_bytes.h"
#include "refold/functions.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/gcz_table.h"
#include "refold/h264_pack.h"
#include "refold/h265_pack.h"
#include "refold/hash.h"
#include "refold/jpeg_pack.h"
#include "refold/jpeg_scans_writer.h"
#include "refold/jpeg_writer.h"
#include "refold/lossless_jpeg.h"
#include "refold/lossless_tiles.h"
#include "refold/opened_objects.h"
#include "refold/program_stream_pack.h"
#include "refold/rar3_chunks.h"
#include "refold/rar3_pack.h"
#include "refold/rar_archive.h"
#include "refold/sdk.h"
#include "refold/sensor_pack.h"
#include "refold/sound_writer.h"
#include "refold/store.h"
#include "refold/subchannel_codec.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/fake_gamecube.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_photo.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/rar5_encoder.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/test_sounds.h"
#include "refold/testonly/test_videos.h"
#include "refold/transport_pack.h"
#include "refold/xz_blocks.h"
#include "zlib.h"

namespace refold {
namespace {

std::string Times(std::string_view part, size_t times) {
  std::string all;
  for (size_t i = 0; i < times; ++i) all += part;
  return all;
}

// Lines of numbers and some noise.
std::string Text(size_t size) {
  std::mt19937 random(1);
  std::string text;
  while (text.size() < size) {
    absl::StrAppend(&text, random() % 1000, random() % 3 == 0 ? "\n" : " and ");
  }
  text.resize(size);
  return text;
}

absl::StatusOr<bedrock::FileDescriptor> EmptyFile() {
  return OpenBytes("", testing::TempDir());
}

absl::StatusOr<std::string> Contents(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

absl::StatusOr<Made> MakeJoin(size_t times) {
  return Made{.parameters = "",
              .inputs = std::vector<std::string>(50 * times, Text(1000))};
}

absl::StatusOr<Made> MakeSlice(size_t times) {
  return Made{.parameters = SliceParameters(10, 5000 * times),
              .inputs = {Text(5000 * times + 20)}};
}

std::vector<GatheredPart> PartsToGather(size_t times) {
  std::vector<GatheredPart> parts;
  for (size_t i = 0; i < 50 * times; ++i) {
    parts.push_back({.input = i % 2, .offset = i / 2 * 1000, .size = 900});
  }
  return parts;
}

absl::StatusOr<Made> MakeGather(size_t times) {
  std::string input = Text(25'000 * times);
  return Made{.parameters = GatherParameters(PartsToGather(times)),
              .inputs = {input, input}};
}

absl::StatusOr<Made> MakeShortGather(size_t times) {
  std::string input = Text(25'000 * times);
  return Made{.parameters = ShortGatherParameters(PartsToGather(times)),
              .inputs = {input, input}};
}

absl::StatusOr<Made> MakeUnxz(size_t times) {
  std::string group = Text(20'000);
  std::vector<uint64_t> groups(8 * times, group.size());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(
      WriteXzBlocks(*computing, *InMemory(Times(group, 8 * times)), groups, out)
          .status());
  ASSIGN_OR_RETURN(std::string packed, Contents(out));
  return Made{.parameters = "", .inputs = {packed}};
}

absl::StatusOr<Made> MakeWholeUnxz() {
  std::vector<uint64_t> groups = {kXzBlockBytes};
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(
      WriteXzBlocks(*computing, *InMemory(Text(kXzBlockBytes)), groups, out)
          .status());
  ASSIGN_OR_RETURN(std::string packed, Contents(out));
  return Made{.parameters = "", .inputs = {packed}};
}

absl::StatusOr<Made> DeflatePackOf(std::string_view content,
                                   const std::string &stream, size_t streams) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  std::vector<DeflateRun> runs;
  RETURN_IF_ERROR(
      SplitDeflate(*InMemory(stream), [&](DeflateRun run, auto /*unpacked*/) {
        runs.push_back(std::move(run));
        return absl::OkStatus();
      }).status());
  std::string contents = Times(content, streams);
  DeflatePackWriter writer(out);
  for (size_t i = 0; i < streams; ++i) {
    RETURN_IF_ERROR(writer.Add(*InMemory(stream), runs, *InMemory(contents),
                               i * content.size()));
  }
  RETURN_IF_ERROR(writer.Finish().status());
  ASSIGN_OR_RETURN(std::string record, Contents(out));
  return Made{.parameters = "", .inputs = {contents, record}};
}

// One stream of `part` some times, each packed as the others and from a whole
// byte on.
absl::StatusOr<std::string> DeflateParts(const std::string &part, size_t times,
                                         int level) {
  // Zlib does so if it is told to end a block after each part.
  z_stream zlib{};
  if (deflateInit2(&zlib, level, Z_DEFLATED, -MAX_WBITS, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    return absl::InternalError("zlib");
  }
  absl::Cleanup end = [&] { deflateEnd(&zlib); };
  std::vector<uint8_t> in(part.begin(), part.end());
  std::vector<uint8_t> stream(part.size() * times);
  zlib.next_out = stream.data();
  zlib.avail_out = static_cast<uInt>(stream.size());
  for (size_t i = 0; i < times; ++i) {
    zlib.next_in = in.data();
    zlib.avail_in = static_cast<uInt>(in.size());
    deflate(&zlib, i + 1 < times ? Z_FULL_FLUSH : Z_FINISH);
  }
  stream.resize(zlib.total_out);
  return std::string(stream.begin(), stream.end());
}

// One stream, whose blocks are so long that each is a chunk.
absl::StatusOr<Made> MakeDeflatePack(size_t times) {
  std::string part = Times(Text(200), 5500);
  ASSIGN_OR_RETURN(std::string stream, DeflateParts(part, 8 * times, 9));
  return DeflatePackOf(Times(part, 8 * times), stream, 1);
}

absl::StatusOr<Made> MakeWholeDeflatePack() {
  std::string content = Text(size_t{4} << 20);
  return DeflatePackOf(content, ZlibDeflate(content, 9), 1);
}

// As version 2 has it: the records do not say how much is searched.
absl::StatusOr<Made> MakeDeflatePack2(size_t times) {
  constexpr size_t kCheckBytes = 8;
  ASSIGN_OR_RETURN(Made made, MakeDeflatePack(times));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed,
                   OpenOwning(DeflatePackFunction(), "", InputsOf(made)));
  std::unique_ptr<const Bytes> contents = InMemory(made.inputs[0]);
  std::unique_ptr<const Bytes> record = InMemory(made.inputs[1]);
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(contents.get(), *record));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ChunkTableWriter writer(out);
  for (uint64_t i = 0; i < table->count(); ++i) {
    ASSIGN_OR_RETURN(Chunk chunk, table->ChunkAt(i));
    ASSIGN_OR_RETURN(std::string old, table->RecordOf(chunk));
    Decoder decoder = {.left = std::string_view(old).substr(kCheckBytes)};
    decoder.ShortNumber();
    std::string_view runs = decoder.left;
    uint64_t window = decoder.ShortNumber();
    std::string there = made.inputs[0].substr(chunk.contents_offset - window,
                                              window + chunk.contents_size);
    Blake3 hash;
    hash.Update(bedrock::BlobOf(runs));
    hash.Update(bedrock::BlobOf(there));
    auto digest = hash.Digest();
    auto check = std::span(digest).first<kCheckBytes>();
    std::string text(check.begin(), check.end());
    text += runs;
    std::vector<uint8_t> bytes(chunk.packed_size);
    RETURN_IF_ERROR(packed->ReadAt(chunk.packed_offset, bytes));
    RETURN_IF_ERROR(
        writer.Add(chunk.contents_offset, chunk.contents_size, bytes, text));
  }
  RETURN_IF_ERROR(writer.Finish("").status());
  ASSIGN_OR_RETURN(made.inputs[1], Contents(out));
  return made;
}

absl::StatusOr<Made> MakeDeflatePackOfSmallStreams(size_t times) {
  std::string content = Text(30'000);
  return DeflatePackOf(content, ZlibDeflate(content, 1), 280 * times);
}

struct RarFiles {
  std::string contents;
  std::vector<std::string> packed;
  std::vector<bool> solid;
};

enum class RarKind : uint8_t { kLz, kPpmd, kFilters };

// Files of two blocks. Every four of them are the same, and need no others.
RarFiles PackRarFiles(size_t count, RarKind kind) {
  RarFiles files;
  std::string text = Text(20'000);
  auto encoder = std::make_unique<Rar3Encoder>(/*seed=*/1);
  for (size_t i = 0; i < count; ++i) {
    if (i % 4 == 0) encoder = std::make_unique<Rar3Encoder>(/*seed=*/1);
    files.solid.push_back(i % 4 != 0);
    encoder->Begin(files.solid.back());
    for (bool keep_model : {false, true}) {
      Rar3Block block = {.contents = text,
                         .ppmd = kind == RarKind::kPpmd,
                         .keep_model = keep_model};
      if (kind == RarKind::kFilters) block.filter = Rar3Filter::kDelta;
      encoder->Add(block);
      files.contents += text;
    }
    files.packed.push_back(encoder->End());
  }
  return files;
}

absl::StatusOr<Made> Rar4PackOf(size_t times, RarKind kind) {
  // With this many, some reads are of a chunk that goes on with the PPMd of the
  // one before it. With 32 every one begins a model.
  RarFiles files = PackRarFiles(36 * times, kind);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor contents, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  Rar3PackWriter writer(contents, record, {.usual_size = 15'000});
  size_t size = files.contents.size() / files.packed.size();
  for (size_t begin = 0; begin < files.packed.size(); begin += 4) {
    OpenedObjects read;
    std::vector<Rar3PackedFile> run;
    for (size_t i = begin; i < begin + 4; ++i) {
      run.push_back({.packed = &read.Add(InMemory(files.packed[i])),
                     .size = size,
                     .solid = files.solid[i]});
    }
    ASSIGN_OR_RETURN(Rar3PackWriter::Added added,
                     writer.Add(run, [](uint64_t) { return true; }));
    RETURN_IF_ERROR(added.why);
  }
  RETURN_IF_ERROR(writer.Finish().status());
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(contents));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> MakeRar4Pack(size_t times) {
  return Rar4PackOf(times, RarKind::kLz);
}
absl::StatusOr<Made> MakeRar4PackWithPpmd(size_t times) {
  return Rar4PackOf(times, RarKind::kPpmd);
}
absl::StatusOr<Made> MakeRar4PackWithFilters(size_t times) {
  return Rar4PackOf(times, RarKind::kFilters);
}

absl::StatusOr<Made> WholeRar4PackOf(RarKind kind, std::string_view text,
                                     size_t block_bytes = 100'000,
                                     Rar3Matches matches = Rar3Matches::kAny) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor contents, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  Rar3PackWriter writer(contents, record);
  Rar3Encoder encoder(1, matches);
  encoder.Begin(false);
  for (size_t at = 0; at < text.size(); at += block_bytes) {
    Rar3Block block = {.contents = text.substr(at, block_bytes),
                       .ppmd = kind == RarKind::kPpmd,
                       .keep_model = at != 0,
                       .mebibytes = 256};
    if (kind == RarKind::kFilters) block.filter = Rar3Filter::kDelta;
    encoder.Add(block);
  }
  std::unique_ptr<const Bytes> packed = InMemory(encoder.End());
  std::vector<Rar3PackedFile> run = {
      {.packed = packed.get(), .size = text.size(), .solid = false}};
  ASSIGN_OR_RETURN(Rar3PackWriter::Added added,
                   writer.Add(run, [](uint64_t) { return true; }));
  RETURN_IF_ERROR(added.why);
  RETURN_IF_ERROR(writer.Finish().status());
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(contents));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}
// Text in which each 700,000 bytes come some bytes again, `size` of them at a
// time. So a chunk needs those before it, and is as long as any.
std::string TextWithFarMatches(size_t size) {
  constexpr size_t kPeriod = 700'000;
  std::string text = Text(size_t{16} << 20);
  std::mt19937 random(2);
  std::string far(kPeriod, '\0');
  for (char &byte : far) byte = static_cast<char>(random());
  size_t every = size * 10;
  for (size_t at = 0; at + every <= text.size(); at += every) {
    text.replace(at, size, far, at % kPeriod, size);
  }
  return text;
}
absl::StatusOr<Made> MakeWholeRar4Pack() {
  // A chunk can only end where a block does, or at its largest size.
  std::string text = TextWithFarMatches(14);
  return WholeRar4PackOf(RarKind::kLz, text, text.size());
}
absl::StatusOr<Made> MakeWholeRar4PackWithPpmd() {
  // The model of the last chunks has learned nearly as much as it may have.
  return WholeRar4PackOf(RarKind::kPpmd, Text(size_t{34} << 20));
}
absl::StatusOr<Made> MakeWholeRar4PackWithFilters() {
  return WholeRar4PackOf(RarKind::kFilters, TextWithFarMatches(280));
}

absl::StatusOr<Made> MakeUnrar4(size_t times) {
  RarFiles files = PackRarFiles(64 * times, RarKind::kLz);
  std::string volume;
  std::vector<PackedRarMember> members;
  for (size_t i = 0; i < files.packed.size(); ++i) {
    members.push_back(
        {.size = files.contents.size() / files.packed.size(),
         .is_stored = false,
         .solid = files.solid[i],
         .parts = {{.offset = volume.size(), .size = files.packed[i].size()}}});
    volume += files.packed[i];
  }
  return Made{.parameters = Unrar4Parameters(files.contents.size(), members),
              .inputs = {volume}};
}

// Puts them behind the volume.
absl::StatusOr<Made> WithUnrar4Checkpoints(Made made,
                                           const CheckpointSpacing &spacing) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  std::unique_ptr<const Bytes> input = InMemory(made.inputs.at(0));
  RETURN_IF_ERROR(WriteUnrar4Checkpoints(made.parameters,
                                         std::array{input.get()}, spacing, out)
                      .status());
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}
absl::StatusOr<Made> MakeUnrar4WithCheckpoints(size_t times) {
  ASSIGN_OR_RETURN(Made made, MakeUnrar4(times));
  // Two files, so that there is one between those that need each other.
  return WithUnrar4Checkpoints(std::move(made), {.bytes = 80'000});
}
// Longer than a stretch between two checkpoints, of what takes PPMd most.
absl::StatusOr<Made> MakeWholeUnrar4WithCheckpoints() {
  std::mt19937 random(1);
  // NOLINTNEXTLINE(bugprone-string-constructor): it is meant to be long.
  std::string contents(24'000'000, '\0');
  absl::c_generate(contents, [&] { return static_cast<char>(random()); });
  Rar3Encoder encoder(1);
  encoder.Begin(false);
  encoder.Add(
      {.contents = contents, .ppmd = true, .mebibytes = 128, .order = 31});
  std::string packed = encoder.End();
  std::vector<PackedRarMember> members = {
      {.size = contents.size(),
       .is_stored = false,
       .solid = false,
       .parts = {{.offset = 0, .size = packed.size()}}}};
  return WithUnrar4Checkpoints(
      {.parameters = Unrar4Parameters(contents.size(), members),
       .inputs = {packed}},
      {});
}

absl::StatusOr<Made> MakeUnrar(size_t times) {
  std::string contents = Times(Text(100'000), 25 * times);
  std::string file = Rar(
      std::array{RarredFile{.name = "a", .contents = contents}}, 5, {"-m1"});
  ASSIGN_OR_RETURN(RarArchive archive, ReadRarVolume(*InMemory(file)));
  return Made{
      .parameters = UnrarParameters(contents.size(), archive.header_ends.at(0),
                                    archive.members.at(0).parts.at(0).header),
      .inputs = {file}};
}

// Many volumes, each with the same long file.
absl::StatusOr<Made> MakeUnrar5(size_t times) {
  const std::string contents = Text(1'500'000);
  const std::string file =
      Rar(std::array{RarredFile{.name = "a", .contents = contents}}, 5,
          {"-m1", "-md1m"});
  ASSIGN_OR_RETURN(RarArchive archive, ReadRarVolume(*InMemory(file)));
  const RarMember &member = archive.members.at(0);
  std::vector<PackedRarMember> members;
  for (size_t i = 0; i < times; ++i) {
    members.push_back(
        {.size = contents.size(),
         .parts = {{.offset = i * file.size() + member.parts.at(0).offset,
                    .size = member.parts.at(0).size}}});
  }
  return Made{.parameters = Unrar5Parameters(contents.size() * times,
                                             member.dictionary, members),
              .inputs = {Times(file, times)}};
}

// Puts them behind the volume.
absl::StatusOr<Made> WithUnrar5Checkpoints(Made made,
                                           const CheckpointSpacing &spacing) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  std::unique_ptr<const Bytes> input = InMemory(made.inputs.at(0));
  RETURN_IF_ERROR(WriteUnrar5Checkpoints(made.parameters,
                                         std::array{input.get()}, spacing, out)
                      .status());
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}
absl::StatusOr<Made> MakeUnrar5WithCheckpoints(size_t times) {
  ASSIGN_OR_RETURN(Made made, MakeUnrar5(times));
  return WithUnrar5Checkpoints(std::move(made), {.bytes = 100'000});
}
// Longer than a stretch between two checkpoints, and no byte is a copy: these
// take the most. The same block again and again, as packing takes long.
absl::StatusOr<Made> MakeWholeUnrar5WithCheckpoints() {
  constexpr size_t kBlockBytes = size_t{1} << 20;
  constexpr size_t kBlocks = 140;
  std::mt19937 random(1);
  std::vector<Rar5Encoder::Item> items;
  for (size_t i = 0; i < kBlockBytes; ++i) {
    items.push_back({.code = 0, .value = static_cast<uint8_t>(random())});
  }
  Rar5Encoder encoder(1, kBlockBytes);
  encoder.Begin(/*solid=*/false);
  encoder.AddItems(items);
  const std::string last = encoder.End();
  std::string block = last;
  // It is not the last one: a flag, which the byte behind it checks.
  for (size_t i : {0U, 1U}) block[i] = static_cast<char>(block[i] ^ 0x40);
  std::string packed = Times(block, kBlocks - 1) + last;
  std::vector<PackedRarMember> members = {
      {.size = kBlocks * kBlockBytes, .parts = {{.size = packed.size()}}}};
  return WithUnrar5Checkpoints(
      {.parameters =
           Unrar5Parameters(kBlocks * kBlockBytes, kBlockBytes, members),
       .inputs = {packed}},
      {});
}

struct PackedBlock {
  std::string packed;
  Block block;
};
absl::StatusOr<PackedBlock> MakeBlock(size_t times) {
  std::string part = Times(Text(100'000), 25);
  PackedBlock made;
  ASSIGN_OR_RETURN(made.packed, DeflateParts(part, times, 1));
  made.block.coders.push_back({.method = Method::kDeflate,
                               .props = {},
                               .unpacked_size = part.size() * times,
                               .inputs = {0}});
  made.block.inputs.push_back(
      {.coder = std::nullopt, .offset = 0, .size = made.packed.size()});
  return made;
}

absl::StatusOr<Made> MakeUnpack(size_t times) {
  ASSIGN_OR_RETURN(PackedBlock made, MakeBlock(times));
  return Made{
      .parameters = UnpackParameters(made.block, made.block.unpacked_size()),
      .inputs = {made.packed}};
}

absl::StatusOr<Made> MakeUnpackWithCheckpoints(size_t times) {
  ASSIGN_OR_RETURN(PackedBlock made, MakeBlock(times));
  std::string parameters =
      UnpackParameters(made.block, made.block.unpacked_size());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  std::unique_ptr<const Bytes> input = InMemory(made.packed);
  RETURN_IF_ERROR(WriteUnpackCheckpoints(parameters, std::array{input.get()},
                                         {.bytes = 100'000}, out)
                      .status());
  ASSIGN_OR_RETURN(std::string checkpoints, Contents(out));
  return Made{.parameters = parameters, .inputs = {made.packed, checkpoints}};
}

// Longer than a stretch between two checkpoints, of what takes LZMA most.
absl::StatusOr<Made> MakeWholeUnpackWithCheckpoints() {
  std::vector<uint8_t> contents(100'000'000);
  std::mt19937 random(1);
  absl::c_generate(contents, [&] { return static_cast<uint8_t>(random()); });
  CLzmaEncProps props;
  LzmaEncProps_Init(&props);
  props.level = 1;
  props.numThreads = 1;
  std::vector<uint8_t> packed(contents.size() + contents.size() / 50);
  size_t size = packed.size();
  std::vector<uint8_t> packed_props(LZMA_PROPS_SIZE);
  size_t props_size = packed_props.size();
  if (LzmaEncode(packed.data(), &size, contents.data(), contents.size(), &props,
                 packed_props.data(), &props_size, /*writeEndMark=*/0,
                 /*progress=*/nullptr, SdkAllocator(),
                 SdkAllocator()) != SZ_OK) {
    return absl::InternalError("LZMA");
  }
  packed.resize(size);
  Block block;
  block.coders.push_back({.method = Method::kLzma,
                          .props = packed_props,
                          .unpacked_size = contents.size(),
                          .inputs = {0}});
  block.inputs.push_back(
      {.coder = std::nullopt, .offset = 0, .size = packed.size()});
  std::string parameters = UnpackParameters(block, contents.size());
  std::string archive(packed.begin(), packed.end());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  std::unique_ptr<const Bytes> input = InMemory(archive);
  RETURN_IF_ERROR(
      WriteUnpackCheckpoints(parameters, std::array{input.get()}, {}, out)
          .status());
  ASSIGN_OR_RETURN(std::string checkpoints, Contents(out));
  return Made{.parameters = parameters, .inputs = {archive, checkpoints}};
}

absl::StatusOr<Made> ChdOf(CdSheet::TrackType type, const std::string &image) {
  std::vector<ChdTrack> tracks = {{.type = type,
                                   .sector_bytes = kChdSectorBytes,
                                   .sectors = image.size() / kChdSectorBytes}};
  MemoryBytes bytes(image);
  BytesSource source(bytes);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  RETURN_IF_ERROR(WriteChd(tracks, source, nullptr, out).status());
  ASSIGN_OR_RETURN(std::string chd, Contents(out));
  return Made{.parameters = ChdImageParameters(0, image.size()),
              .inputs = {chd}};
}

// A hunk that is the same as another is not stored again, so each differs.
absl::StatusOr<Made> MakeChdOfData(size_t times) {
  std::string image;
  for (uint32_t i = 0; i < times; ++i) {
    std::mt19937 random(1);
    image += MakeCdSectors(CdSectorKind::kMode1, 80, 80 * i, random, 16);
  }
  return ChdOf(CdSheet::TrackType::kMode1, image);
}

absl::StatusOr<Made> MakeChdOfSound(size_t times) {
  std::string part =
      SoundBytes(MakeSound({.frames = 80 * kChdSectorBytes / 4}));
  std::string image;
  for (size_t i = 0; i < times; ++i) {
    for (size_t at = 0; at < part.size(); at += kChdSectorBytes) {
      // Hardly another number, so that it takes as many steps.
      part[at] = static_cast<char>((part[at] & ~7) | static_cast<int>(i));
    }
    image += part;
  }
  return ChdOf(CdSheet::TrackType::kAudio, image);
}

absl::StatusOr<Made> MakeSubchannel(size_t times) {
  // One block of it.
  std::string part(size_t{16'384} * kChdSubchannelBytes, '\0');
  std::mt19937 random(1);
  for (size_t i = 0; i < 500; ++i) {
    part[random() % part.size()] = static_cast<char>(random());
  }
  MemoryBytes bytes(Times(part, 5 * times));
  BytesSource source(bytes);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  RETURN_IF_ERROR(WriteSubchannel(source, bytes.size(), out).status());
  ASSIGN_OR_RETURN(std::string packed, Contents(out));
  return Made{.parameters = "", .inputs = {packed}};
}

absl::StatusOr<Made> MakeGameCubeDisc(size_t times) {
  std::string image =
      MakeGameCube({.files = std::vector<std::string>(20 * times, Text(9'000)),
                    .gap = 3'000,
                    .size = 400'000 * times});
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSIGN_OR_RETURN(SplitDisc split, SplitGameCubeDisc(*file));
  Made made = {.parameters = "", .inputs = {std::move(split.map)}};
  for (const std::unique_ptr<const Bytes> &part : split.data) {
    ASSIGN_OR_RETURN(made.inputs.emplace_back(), ReadAll(*part));
  }
  return made;
}

absl::StatusOr<Made> GczOf(size_t blocks, size_t block_bytes) {
  std::string block = Text(block_bytes);
  uLongf size = compressBound(block_bytes);
  std::vector<uint8_t> bytes(size);
  if (compress(bytes.data(), &size, bedrock::BlobOf(block).data(),
               block_bytes) != Z_OK) {
    return absl::InternalError("zlib");
  }
  bytes.resize(size);
  std::string packed(bytes.begin(), bytes.end());
  std::string gcz = LittleEndian(0xB10BC001, 4) + LittleEndian(0, 4) +
                    LittleEndian(blocks * size, 8) +
                    LittleEndian(blocks * block_bytes, 8) +
                    LittleEndian(block_bytes, 4) + LittleEndian(blocks, 4);
  for (size_t i = 0; i < blocks; ++i) gcz += LittleEndian(i * size, 8);
  uLong checksum = adler32(1, bedrock::BlobOf(packed).data(),
                           static_cast<uInt>(packed.size()));
  for (size_t i = 0; i < blocks; ++i) gcz += LittleEndian(checksum, 4);
  gcz += Times(packed, blocks);

  std::unique_ptr<const Bytes> file = InMemory(gcz);
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSIGN_OR_RETURN(SplitGczFile split, SplitGcz(*file, *image));
  if (split.rest_blocks != 0) return absl::InternalError("not made again");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), ReadAll(*image));
  made.inputs.push_back(std::move(split.record));
  return made;
}
absl::StatusOr<Made> MakeGcz(size_t times) { return GczOf(20 * times, 16'384); }
absl::StatusOr<Made> MakeWholeGcz() { return GczOf(4, kMaxGczBlockBytes); }

absl::StatusOr<Made> MakeCdImageOfRuns(size_t times) {
  std::string image;
  std::mt19937 random(1);
  for (uint64_t frame = 0; frame < 400 * times; frame += 20) {
    image += MakeCdSectors(CdSectorKind::kMode2Form1, 10, frame, random, 16);
    image +=
        MakeCdSectors(CdSectorKind::kMode2Form2, 10, frame + 10, random, 16);
  }
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSIGN_OR_RETURN(SplitCd split, SplitCdImage(*file));
  Made made = {.parameters = "", .inputs = {std::move(split.record)}};
  for (const std::unique_ptr<const Bytes> &stream : split.streams) {
    if (stream == nullptr) continue;
    ASSIGN_OR_RETURN(made.inputs.emplace_back(), ReadAll(*stream));
  }
  return made;
}

template <class Writer, class Stream, class Options>
absl::StatusOr<Made> VideoPackOf(std::string_view name, size_t times,
                                 const Options &options) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> video, ReadTestVideo(name));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  Writer writer(options, rest, record);
  Stream stream;
  for (size_t i = 0; i < 2 * times; ++i) {
    for (std::span<const uint8_t> unit : UnitsOf(video)) {
      stream.Show(unit);
      ASSIGN_OR_RETURN(bool is_slice, writer.Slice(stream, unit, 4));
      if (is_slice) continue;
      RETURN_IF_ERROR(writer.Rest(bedrock::BlobOf("size")));
      RETURN_IF_ERROR(writer.Rest(unit));
    }
  }
  RETURN_IF_ERROR(writer.Finish().status());
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> H264PackOf(size_t times, const H264PackOptions &options) {
  return VideoPackOf<H264PackWriter, H264Stream>("main", times, options);
}
absl::StatusOr<Made> H265PackOf(size_t times, const H265PackOptions &options) {
  return VideoPackOf<H265PackWriter, H265Stream>("h265_usual.265", times,
                                                 options);
}

// Each picture that can begin a chunk does.
absl::StatusOr<Made> MakeH264FastPack(size_t times) {
  return H264PackOf(times, {.usual_chunk = 1});
}
absl::StatusOr<Made> MakeH264Pack(size_t times) {
  return H264PackOf(times, {.usual_chunk = 1, .level = H264Level::kSmall});
}
absl::StatusOr<Made> MakeH265Pack(size_t times) {
  return H265PackOf(times, {.level = H265Level::kSmall, .usual_chunk = 1});
}
absl::StatusOr<Made> MakeH265FastPack(size_t times) {
  return H265PackOf(times, {.level = H265Level::kFast, .usual_chunk = 1});
}
absl::StatusOr<Made> MakeWholeH264FastPack() { return H264PackOf(40, {}); }
absl::StatusOr<Made> MakeWholeH264Pack() {
  return H264PackOf(40, {.level = H264Level::kSmall});
}
absl::StatusOr<Made> MakeWholeH265Pack() {
  return H265PackOf(200, {.level = H265Level::kSmall});
}
absl::StatusOr<Made> MakeWholeH265FastPack() {
  return H265PackOf(200, {.level = H265Level::kFast});
}

template <JpegLevel kLevel>
absl::StatusOr<Made> MakeJpegPack(size_t times) {
  // Every row of a small picture is a chunk.
  return JpegPackOf(
      Times(MakeJpeg({.width = 160, .height = 128, .quality = 95}), times),
      times, {.level = kLevel, .usual_chunk = 1});
}
template <JpegLevel kLevel>
absl::StatusOr<Made> MakeWholeJpegPack() {
  return JpegPackOf(MakeJpeg({.width = 2400, .height = 1600, .quality = 95}), 1,
                    {.level = kLevel});
}

absl::StatusOr<Made> MakeJpegScans(size_t times) {
  // Every row that a scan has of a small picture is a chunk.
  return JpegScansOf({.width = 640,
                      .height = 128,
                      .quality = 98,
                      .noise = 30,
                      .is_progressive = true},
                     times, {.usual_chunk = 1});
}
absl::StatusOr<Made> MakeWholeJpegScans() {
  return JpegScansOf(
      {.width = 2400, .height = 1600, .quality = 95, .is_progressive = true}, 1,
      {});
}

struct Picture {
  bool has_lenses = false;
  size_t width = 200;
  size_t rows = 16;
  size_t chunk_rows = 16;
  // This many times the same, one below the other.
  size_t times = 1;
};
absl::StatusOr<Made> PictureOf(const Picture &picture) {
  std::vector<uint16_t> samples =
      MakeSensorPicture({.width = picture.width,
                         .rows = picture.rows,
                         .has_lenses = picture.has_lenses});
  std::string part =
      picture.has_lenses ? LensBytes(samples) : SensorBytes(samples);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(
      bool is_picture,
      WriteSensorPicture(
          {.has_lenses = picture.has_lenses, .chunk_rows = picture.chunk_rows},
          *InMemory(Times(part, picture.times)), picture.width, out));
  if (!is_picture) return absl::InternalError("no picture");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

absl::StatusOr<Made> MakeSensor(size_t times) {
  return PictureOf({.times = 8 * times});
}
absl::StatusOr<Made> MakeLens(size_t times) {
  return PictureOf({.has_lenses = true, .times = 8 * times});
}

// The last chunk may have half as many rows more. The widths are of cameras.
absl::StatusOr<Made> MakeWholeSensor() {
  constexpr size_t kRows = SensorPackOptions().chunk_rows;
  return PictureOf(
      {.width = 8000, .rows = kRows + kRows / 2, .chunk_rows = kRows});
}
absl::StatusOr<Made> MakeWholeLens() {
  constexpr size_t kRows = SensorPackOptions().chunk_rows;
  return PictureOf({.has_lenses = true,
                    .width = 7728,
                    .rows = kRows + kRows / 2,
                    .chunk_rows = kRows});
}

struct Tiles {
  uint16_t width = 0;
  uint16_t rows = 0;
  size_t across = 1;
  size_t down = 1;
};
// All tiles are the same, of samples of two components.
absl::StatusOr<Made> LosslessTilesOf(const Tiles &tiles) {
  std::vector<uint8_t> header = {0xFF, 0xD8, 0xFF, 0xC4, 0, 36, 0};
  for (int bits = 1; bits <= 16; ++bits) header.push_back(bits == 5 ? 17 : 0);
  for (uint8_t bits = 0; bits <= 16; ++bits) header.push_back(bits);
  std::string frame = {'\xFF', '\xC3', '\0', '\x0E', '\x10'};
  for (int number : {int{tiles.rows}, tiles.width / 2}) {
    frame.push_back(static_cast<char>(number >> 8));
    frame.push_back(static_cast<char>(number));
  }
  frame += std::string("\2\0\x11\0\1\x11\0\xFF\xDA\0\n\2\0\0\1\0\1\0\0", 19);
  header.insert(header.end(), frame.begin(), frame.end());
  std::vector<uint16_t> tile =
      MakeSensorPicture({.width = tiles.width, .rows = tiles.rows});
  ASSIGN_OR_RETURN(std::vector<uint8_t> packed,
                   WriteLosslessJpeg(header, tile, false));
  std::string band;
  for (size_t row = 0; row < tiles.rows; ++row) {
    band += Times(
        SensorBytes(std::span(tile).subspan(row * tiles.width, tiles.width)),
        tiles.across);
  }
  std::string samples = Times(band, tiles.down);
  std::unique_ptr<const Bytes> bytes = InMemory(samples);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  LosslessTilesWriter writer({.stride = tiles.width * tiles.across,
                              .width = tiles.width * tiles.across,
                              .rows = tiles.rows * tiles.down,
                              .tile_width = tiles.width,
                              .tile_rows = tiles.rows},
                             *bytes, out);
  std::vector<std::vector<uint8_t>> row(tiles.across, packed);
  for (size_t i = 0; i < tiles.down; ++i) RETURN_IF_ERROR(writer.AddRow(row));
  ASSIGN_OR_RETURN(TileCounts counts, writer.Finish());
  if (counts.kept != 0) return absl::InternalError("not made again");
  Made made = {.parameters = "", .inputs = {samples}};
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}
absl::StatusOr<Made> MakeLosslessTiles(size_t times) {
  return LosslessTilesOf({.width = 64, .rows = 32, .down = 8 * times});
}
absl::StatusOr<Made> MakeWholeLosslessTiles() {
  // A row of tiles is made at once, of up to 2^25 samples.
  return LosslessTilesOf({.width = 500, .rows = 5000, .across = 12});
}

absl::StatusOr<Made> TransportStreamOf(size_t times, size_t chunk_packets) {
  constexpr size_t kPacket = 188;
  std::string noise = Text(kPacket);
  std::string part;
  for (size_t i = 0; i < chunk_packets; ++i) {
    // One of four is of sound.
    bool is_video = i % 4 != 3;
    std::string packet = {'\x47', i == 0 ? '\x50' : '\x10',
                          is_video ? '\x11' : '\x12',
                          static_cast<char>(0x10 | (i % 16))};
    if (i == 0) {
      packet += std::string(
          {'\0', '\0', '\1', '\xE0', '\0', '\0', '\x80', '\x80', '\0'});
    }
    packet += noise;
    packet.resize(kPacket);
    part += packet;
  }
  ASSIGN_OR_RETURN(bedrock::FileDescriptor video, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  ASSIGN_OR_RETURN(bool is_transport,
                   WriteTransportParts({.chunk_packets = chunk_packets},
                                       *InMemory(Times(part, 8 * times)), video,
                                       rest, record));
  if (!is_transport) return absl::InternalError("no transport stream");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(video));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> ProgramStreamOf(size_t times, size_t packets) {
  constexpr size_t kPayload = 200;
  // The header of a pack, always of one time.
  std::string pack("\0\0\1\xBA\x44\0\4\0\4\1\1\x89\xC3\xF8", 14);
  std::string part;
  for (size_t i = 0; i < packets; ++i) {
    // One of four is of sound.
    part += pack;
    part += std::string("\0\0\1", 3);
    part += i % 4 == 3 ? '\xBD' : '\xE0';
    part += std::string(
        {'\0', static_cast<char>(kPayload + 3), '\x81', '\0', '\0'});
    part += Text(kPayload);
  }
  ASSIGN_OR_RETURN(bedrock::FileDescriptor video, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  ASSIGN_OR_RETURN(bool is_program,
                   WriteProgramStreamParts({.usual_chunk = part.size() - 1},
                                           *InMemory(Times(part, 8 * times)),
                                           video, rest, record));
  if (!is_program) return absl::InternalError("no program stream");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(video));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}
absl::StatusOr<Made> MakeProgramStream(size_t times) {
  return ProgramStreamOf(times, 16);
}
absl::StatusOr<Made> MakeWholeProgramStream() {
  return ProgramStreamOf(1, ProgramStreamPackOptions().usual_chunk / 200);
}

absl::StatusOr<Made> MakeTransportStream(size_t times) {
  return TransportStreamOf(times, 64);
}
absl::StatusOr<Made> MakeWholeTransportStream() {
  return TransportStreamOf(1, TransportPackOptions().chunk_packets);
}

absl::StatusOr<Made> SoundOf(size_t parts, size_t frames, size_t chunk_frames) {
  std::string part = SoundBytes(MakeSound({.frames = frames}));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  ASSIGN_OR_RETURN(bool is_sound,
                   WriteSound(*computing, {.chunk_frames = chunk_frames},
                              *InMemory(Times(part, parts)), 2, out));
  if (!is_sound) return absl::InternalError("no sound");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

absl::StatusOr<Made> MakeSoundRecord(size_t times) {
  return SoundOf(8 * times, 2048, 2048);
}
// The last chunk may be half as long again.
absl::StatusOr<Made> MakeWholeSound() {
  constexpr size_t kChunk = SoundPackOptions().chunk_frames;
  return SoundOf(1, kChunk + kChunk / 2, kChunk);
}

absl::StatusOr<Made> AdpcmPackOf(size_t chunks, size_t frames) {
  std::string part = AdpcmOf(
      MakeSound({.channels = 1, .frames = frames * kAdpcmFrameSamples}));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(WriteAdpcm(*computing, {.chunk_frames = frames},
                             *InMemory(Times(part, chunks)), out));
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}
absl::StatusOr<Made> MakeAdpcm(size_t times) {
  return AdpcmPackOf(8 * times, 128);
}
absl::StatusOr<Made> MakeWholeAdpcm() {
  return AdpcmPackOf(1, AdpcmPackOptions().chunk_frames);
}

// Two channels foresee each other, which takes longer than one.
absl::StatusOr<Made> AdxPackOf(size_t chunks, size_t frames) {
  constexpr size_t kPartFrames = 128;
  ASSIGN_OR_RETURN(std::string file, ReadTestAdx(2));
  std::string part =
      file.substr(kTestAdxHeaderBytes, kPartFrames * kAdxFrameBytes);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(
      WriteAdx(*computing, {.chunk_frames = frames},
               {.channels = 2, .last = 7334, .before = -3283},
               *InMemory(Times(part, chunks * frames / kPartFrames)), out));
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}
absl::StatusOr<Made> MakeAdx(size_t times) { return AdxPackOf(8 * times, 128); }
absl::StatusOr<Made> MakeWholeAdx() {
  return AdxPackOf(1, AdpcmPackOptions().chunk_frames);
}
// A read of the larger one looks at three places more in the list of a
// ChunkTable, and the numbers in a group are longer. To look at each chunk, 56
// more or many times so, would take more.
constexpr Cost kChunkSearch = {
    .steps = 80, .copied = 280, .most_memory = 256, .input_bytes = 80};

// A new function has to be here, with something that makes such objects, each
// of the same thing over and over. The larger one needs at least 32 chunks more
// than the smaller one, or a look at each of them does not show;
// and the smaller one 8, a whole group of a ChunkTable.
constexpr Form kForms[] = {
    {.name = "Join",
     .function = "join 1",
     .make = MakeJoin,
     .known = Known::kOpenGrows,
     .index = {.entries = 50, .most = kMostRecipeBytes / 40},
     .most_million_steps = 1},
    {.name = "Slice",
     .function = "slice 1",
     .make = MakeSlice,
     .most_million_steps = 1},
    {.name = "Gather",
     .function = "gather 1",
     .make = MakeGather,
     .known = Known::kOpenGrows,
     .index = {.entries = 50, .most = kMostGatheredParts},
     .most_million_steps = 1},
    {.name = "ShortGather",
     .function = "gather 2",
     .make = MakeShortGather,
     .known = Known::kOpenGrows,
     .index = {.entries = 50, .most = kMostGatheredParts},
     .most_million_steps = 1},
    {.name = "Unxz",
     .function = "unxz 1",
     .make = MakeUnxz,
     .make_whole = MakeWholeUnxz,
     .known = Known::kOpenGrows,
     .index = {.entries = 8, .most = kMostXzBlocks},
     .most_million_steps = 450,
     .reference_seconds = 1.18},
    {.name = "DeflatePack",
     .function = "deflate-pack 3",
     .make = MakeDeflatePack,
     .make_whole = MakeWholeDeflatePack,
     .search = kChunkSearch,
     .most_million_steps = 135,
     .reference_seconds = 0.18},
    {.name = "DeflatePack2",
     .function = "deflate-pack 2",
     .make = MakeDeflatePack2,
     .search = kChunkSearch,
     .most_million_steps = 6},
    {.name = "DeflatePackOfSmallStreams",
     .function = "deflate-pack 3",
     .make = MakeDeflatePackOfSmallStreams,
     .search = kChunkSearch,
     .most_million_steps = 4},
    {.name = "Rar4Pack",
     .function = "rar4-pack 3",
     .make = MakeRar4Pack,
     .make_whole = MakeWholeRar4Pack,
     .search = kChunkSearch,
     .most_million_steps = 700,
     .reference_seconds = 5.18},
    {.name = "Rar4PackWithPpmd",
     .function = "rar4-pack 3",
     .make = MakeRar4PackWithPpmd,
     .make_whole = MakeWholeRar4PackWithPpmd,
     .search = kChunkSearch,
     .most_million_steps = 900,
     .reference_seconds = 6.09},
    {.name = "Rar4PackWithFilters",
     .function = "rar4-pack 3",
     .make = MakeRar4PackWithFilters,
     .make_whole = MakeWholeRar4PackWithFilters,
     .search = kChunkSearch,
     .most_million_steps = 550,
     .reference_seconds = 3.6},
    {.name = "Unrar4",
     .function = "unrar4 1",
     .make = MakeUnrar4,
     .known = Known::kBothGrow,
     .index = {.entries = 64, .most = kMostGatheredParts}},
    {.name = "Unrar4WithCheckpoints",
     .function = "unrar4 2",
     .make = MakeUnrar4WithCheckpoints,
     .make_whole = MakeWholeUnrar4WithCheckpoints,
     .known = Known::kOpenGrows,
     .index = {.entries = 64, .most = kMostGatheredParts},
     // As that of "unpack".
     .search = {.steps = 60, .copied = 48, .input_bytes = 48},
     .most_million_steps = 2600,
     .reference_seconds = 4.26},
    {.name = "Unrar",
     .function = "unrar 1",
     .make = MakeUnrar,
     .known = Known::kReadGrows},
    {.name = "Unrar5",
     .function = "unrar 2",
     .make = MakeUnrar5,
     .known = Known::kBothGrow,
     .index = {.entries = 1, .most = kMostGatheredParts}},
    {.name = "Unrar5WithCheckpoints",
     .function = "unrar 3",
     .make = MakeUnrar5WithCheckpoints,
     .make_whole = MakeWholeUnrar5WithCheckpoints,
     .known = Known::kOpenGrows,
     .index = {.entries = 1, .most = kMostGatheredParts},
     // As that of "unpack".
     .search = {.steps = 60, .copied = 48, .input_bytes = 48},
     .most_million_steps = 1260,
     .reference_seconds = 1.63},
    {.name = "Unpack",
     .function = "unpack 1",
     .make = MakeUnpack,
     .known = Known::kReadGrows},
    {.name = "UnpackWithCheckpoints",
     .function = "unpack 2",
     .make = MakeUnpackWithCheckpoints,
     .make_whole = MakeWholeUnpackWithCheckpoints,
     // It reads three rows more of the table.
     .search = {.steps = 60, .copied = 48, .input_bytes = 48},
     .most_million_steps = 950,
     .reference_seconds = 2.01},
    {.name = "ChdOfData",
     .function = "chd-image 1",
     .make = MakeChdOfData,
     .known = Known::kOpenGrows,
     .index = {.entries = 10, .most = kChdMostHunks},
     .most_million_steps = 1},
    {.name = "ChdOfSound",
     .function = "chd-image 1",
     .make = MakeChdOfSound,
     .known = Known::kOpenGrows,
     .index = {.entries = 10, .most = kChdMostHunks},
     .most_million_steps = 1},
    {.name = "Subchannel",
     .function = "subchannel 1",
     .make = MakeSubchannel,
     .known = Known::kOpenGrows,
     .index = {.entries = 5, .most = kMostSubchannelBlocks},
     .most_million_steps = 1},
    {.name = "GameCubeDisc",
     .function = "gamecube-disc 1",
     .make = MakeGameCubeDisc,
     .known = Known::kOpenGrows,
     .index = {.entries = 40, .most = kMostGameCubePieces},
     .most_million_steps = 1},
    {.name = "Gcz",
     .function = "gcz 1",
     .make = MakeGcz,
     .make_whole = MakeWholeGcz,
     .known = Known::kOpenGrows,
     .index = {.entries = 20, .most = kMostGczBlocks},
     .most_million_steps = 130,
     .reference_seconds = 0.21},
    {.name = "CdImage",
     .function = "cd-image 1",
     .make = MakeCdImageOfRuns,
     .known = Known::kOpenGrows,
     .index = {.entries = 40, .most = kMostCdImageRuns},
     .most_million_steps = 1},
    {.name = "H264FastPack",
     .function = "h264-fast-pack 1",
     .make = MakeH264FastPack,
     .make_whole = MakeWholeH264FastPack,
     .search = kChunkSearch,
     .most_million_steps = 53,
     .reference_seconds = 0.24},
    {.name = "H264Pack",
     .function = "h264-pack 3",
     .make = MakeH264Pack,
     .make_whole = MakeWholeH264Pack,
     .search = kChunkSearch,
     .most_million_steps = 250,
     .reference_seconds = 1.07},
    {.name = "H265Pack",
     .function = "h265-pack 2",
     .make = MakeH265Pack,
     .make_whole = MakeWholeH265Pack,
     .search = kChunkSearch,
     .most_million_steps = 360,
     .reference_seconds = 1.87},
    {.name = "H265FastPack",
     .function = "h265-fast-pack 1",
     .make = MakeH265FastPack,
     .make_whole = MakeWholeH265FastPack,
     .search = kChunkSearch,
     .most_million_steps = 60,
     .reference_seconds = 0.21},
    {.name = "JpegPack",
     .function = "jpeg-pack 5",
     .make = MakeJpegPack<JpegLevel::kQuick>,
     .make_whole = MakeWholeJpegPack<JpegLevel::kQuick>,
     .search = kChunkSearch,
     .most_million_steps = 135,
     .reference_seconds = 0.66},
    {.name = "SmallJpegPack",
     .function = "jpeg-pack 4",
     .make = MakeJpegPack<JpegLevel::kSmall>,
     .make_whole = MakeWholeJpegPack<JpegLevel::kSmall>,
     .search = kChunkSearch,
     .most_million_steps = 560,
     .reference_seconds = 2.86},
    {.name = "JpegScans",
     .function = "jpeg-scans 1",
     .make = MakeJpegScans,
     .make_whole = MakeWholeJpegScans,
     .search = kChunkSearch,
     .most_million_steps = 35,
     .reference_seconds = 0.05},
    {.name = "SensorPicture",
     .function = "sensor-picture 2",
     .make = MakeSensor,
     .make_whole = MakeWholeSensor,
     .search = kChunkSearch,
     .most_million_steps = 130,
     .reference_seconds = 0.57},
    {.name = "LensPicture",
     .function = "lens-picture 2",
     .make = MakeLens,
     .make_whole = MakeWholeLens,
     .search = kChunkSearch,
     .most_million_steps = 80,
     .reference_seconds = 0.63},
    {.name = "LosslessTiles",
     .function = "lossless-tiles 2",
     .make = MakeLosslessTiles,
     .make_whole = MakeWholeLosslessTiles,
     .search = kChunkSearch,
     .most_million_steps = 450,
     .reference_seconds = 0.75},
    {.name = "TransportStream",
     .function = "transport-stream 2",
     .make = MakeTransportStream,
     .make_whole = MakeWholeTransportStream,
     .search = kChunkSearch,
     .most_million_steps = 4},
    {.name = "ProgramStream",
     .function = "program-stream 2",
     .make = MakeProgramStream,
     .make_whole = MakeWholeProgramStream,
     .search = kChunkSearch,
     .most_million_steps = 4},
    {.name = "Sound",
     .function = "sound 2",
     .make = MakeSoundRecord,
     .make_whole = MakeWholeSound,
     .search = kChunkSearch,
     .most_million_steps = 1000,
     .reference_seconds = 2.74},
    {.name = "Adpcm",
     .function = "adpcm 2",
     .make = MakeAdpcm,
     .make_whole = MakeWholeAdpcm,
     .search = kChunkSearch,
     .most_million_steps = 280,
     .reference_seconds = 0.91},
    {.name = "Adx",
     .function = "adx 2",
     .make = MakeAdx,
     .make_whole = MakeWholeAdx,
     .search = kChunkSearch,
     .most_million_steps = 420,
     .reference_seconds = 1.26},
};

// More than any chunk of an archive needs.
absl::StatusOr<Made> MakeMuchSound() {
  return SoundOf(1, size_t{11} << 18, SoundPackOptions().chunk_frames);
}
absl::StatusOr<Made> MakeMuchFastVideo() { return H264PackOf(500, {}); }
absl::StatusOr<Made> MakeMuchVideo() {
  return H264PackOf(500, {.level = H264Level::kSmall});
}

absl::StatusOr<Made> InDeflate(std::string_view contents) {
  return DeflatePackOf(contents, ZlibDeflate(contents, 6), 1);
}
absl::StatusOr<Made> InRar4(std::string_view contents) {
  // Which matches there are says how long the chunks are.
  return WholeRar4PackOf(RarKind::kLz, contents, 100'000,
                         Rar3Matches::kThatPay);
}

// In many small files, each packed by itself.
absl::StatusOr<Made> SmallFilesInRar4(std::string_view contents) {
  constexpr size_t kFile = 200'000;
  ASSIGN_OR_RETURN(bedrock::FileDescriptor unpacked, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  Rar3PackWriter writer(unpacked, record);
  Rar3Encoder encoder(1, Rar3Matches::kThatPay);
  for (size_t at = 0; at < contents.size(); at += kFile) {
    std::string_view file = contents.substr(at, kFile);
    encoder.Begin(false);
    encoder.Add({.contents = file});
    std::unique_ptr<const Bytes> packed = InMemory(encoder.End());
    std::vector<Rar3PackedFile> run = {
        {.packed = packed.get(), .size = file.size(), .solid = false}};
    ASSIGN_OR_RETURN(Rar3PackWriter::Added added,
                     writer.Add(run, [](uint64_t) { return true; }));
    RETURN_IF_ERROR(added.why);
  }
  RETURN_IF_ERROR(writer.Finish().status());
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(unpacked));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

// Zlib searches longest for matches at this level.
constexpr int kSlowest = 9;
absl::StatusOr<Made> InSlowDeflate(std::string_view contents) {
  return DeflatePackOf(contents, ZlibDeflate(contents, kSlowest), 1);
}
// With so little memory other bytes get into the same chains, and it tries more
// than it takes with the strategy that leaves short matches out.
absl::StatusOr<Made> InDeflateOfLittleMemory(std::string_view contents) {
  constexpr int kMemory = 3;
  constexpr int kLeavesShortOut = 1;
  return DeflatePackOf(
      contents, ZlibDeflate(contents, kSlowest, kMemory, kLeavesShortOut), 1);
}
// As of tiny files. The start of each stream is work too, and with this size it
// is the most for each byte.
absl::StatusOr<Made> InTinyDeflates(std::string_view contents) {
  constexpr size_t kSize = 45;
  std::string_view one = contents.substr(0, kSize);
  return DeflatePackOf(one, ZlibDeflate(one, kSlowest),
                       contents.size() / one.size());
}
absl::StatusOr<Made> InRar4WithPpmd(std::string_view contents) {
  return WholeRar4PackOf(RarKind::kPpmd, contents);
}
absl::StatusOr<Made> InSound(std::string_view contents) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  ASSIGN_OR_RETURN(bool is_sound,
                   WriteSound(*computing, {}, *InMemory(contents), 2, out));
  if (!is_sound) return bedrock::NotFoundErrorBuilder() << "no sound";
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

// The one plain scan of a progressive picture.
absl::StatusOr<Made> MakePlainScan() {
  ASSIGN_OR_RETURN(Made scans, MakeWholeJpegScans());
  // The slower one.
  return JpegPackOf(scans.inputs[0], 1, {.level = JpegLevel::kSmall});
}
// `contents` is what MakePlainScan packed.
absl::StatusOr<Made> ScansOfPlainScan(std::string_view contents) {
  ASSIGN_OR_RETURN(Made made, MakeWholeJpegScans());
  if (made.inputs[0] != contents) return absl::InternalError("other contents");
  return made;
}

constexpr FormOnForm kFormsOnForms[] = {
    {.name = "SoundInDeflate",
     .below = "sound 2",
     .make_below = MakeMuchSound,
     .function = "deflate-pack 3",
     .make = InDeflate,
     .most_million_steps = 1400},
    {.name = "SoundInRar4",
     .below = "sound 2",
     .make_below = MakeMuchSound,
     .function = "rar4-pack 3",
     .make = InRar4,
     .most_million_steps = 1450},
    {.name = "SmallSoundsInRar4",
     .below = "sound 2",
     .make_below = MakeMuchSound,
     .function = "rar4-pack 3",
     .make = SmallFilesInRar4,
     .most_million_steps = 1450},
    {.name = "FastVideoInDeflate",
     .below = "h264-fast-pack 1",
     .make_below = MakeMuchFastVideo,
     .function = "deflate-pack 3",
     .make = InDeflate,
     .most_million_steps = 550},
    {.name = "FastVideoInRar4",
     .below = "h264-fast-pack 1",
     .make_below = MakeMuchFastVideo,
     .function = "rar4-pack 3",
     .make = InRar4,
     .most_million_steps = 1700},
    {.name = "VideoInDeflate",
     .below = "h264-pack 3",
     .make_below = MakeMuchVideo,
     .function = "deflate-pack 3",
     .make = InDeflate,
     .most_million_steps = 2550},
    {.name = "VideoInRar4",
     .below = "h264-pack 3",
     .make_below = MakeMuchVideo,
     .function = "rar4-pack 3",
     .make = InRar4,
     .most_million_steps = 5100},
    {.name = "ProgressivePhoto",
     .below = "jpeg-pack 4",
     .make_below = MakePlainScan,
     .function = "jpeg-scans 1",
     .make = ScansOfPlainScan,
     .most_million_steps = 600},
};

}  // namespace

std::span<const Form> CostForms() { return kForms; }
std::span<const FormOnForm> CostFormsOnForms() { return kFormsOnForms; }
std::span<const CostPacker> CostPackers() {
  static constexpr CostPacker kPackers[] = {
      {.name = "Deflate", .function = "deflate-pack 3"},
      {.name = "DeflateOfLittleMemory", .function = "deflate-pack 3"},
      {.name = "TinyDeflates", .function = "deflate-pack 3"},
      {.name = "Rar4", .function = "rar4-pack 3"},
      {.name = "Rar4WithPpmd", .function = "rar4-pack 3"},
      {.name = "Sound", .function = "sound 2"}};
  return kPackers;
}

absl::StatusOr<Made> JpegPackOf(const std::string &file, size_t pictures,
                                const JpegPackOptions &options) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  ASSIGN_OR_RETURN(
      JpegPackFacts facts,
      WriteJpegPack(*computing, options, *InMemory(file), rest, record));
  if (facts.pictures != pictures) return absl::InternalError("not packed");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> JpegScansOf(const FakeJpeg &picture, size_t times,
                                 const JpegPackOptions &options) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  ASSIGN_OR_RETURN(
      JpegScansFacts facts,
      WriteJpegScans({.pack = options},
                     *InMemory(Times(MakeJpeg(picture), times)), rest, record));
  if (facts.pictures != times) return absl::InternalError("not packed");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> PackWith(const CostPacker &packer,
                              std::string_view contents) {
  if (packer.name == "Deflate") return InSlowDeflate(contents);
  if (packer.name == "DeflateOfLittleMemory") {
    return InDeflateOfLittleMemory(contents);
  }
  if (packer.name == "TinyDeflates") return InTinyDeflates(contents);
  if (packer.name == "Rar4") return InRar4(contents);
  if (packer.name == "Rar4WithPpmd") return InRar4WithPpmd(contents);
  if (packer.name == "Sound") return InSound(contents);
  return bedrock::InvalidArgumentErrorBuilder() << "no packer " << packer.name;
}

Functions FunctionsHere() {
  Functions functions = DecodingFunctions(testing::TempDir());
  functions.Add(OrderingFunctions());
  return functions;
}

std::string NameOf(const Function &function) {
  return absl::StrCat(function.name(), " ", function.version());
}

const Function *FindFunction(std::string_view name) {
  static const absl::NoDestructor<Functions> all(FunctionsHere());
  auto found = absl::c_find_if(
      *all, [&](const auto &one) { return NameOf(*one) == name; });
  return found == all->end() ? nullptr : found->get();
}

std::vector<std::unique_ptr<const Bytes>> InputsOf(const Made &made) {
  std::vector<std::unique_ptr<const Bytes>> inputs;
  for (const std::string &input : made.inputs)
    inputs.push_back(InMemory(input));
  return inputs;
}

}  // namespace refold

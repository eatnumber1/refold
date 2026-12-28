// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a read costs the same however large the object is, for every function
// that makes an object of normal mode (DESIGN.md, "Constant cost"). What a read
// does is counted, and not timed, for two objects of which the larger is eight
// times the smaller one.
#include "refold/testonly/read_cost.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "refold/adpcm_model.h"
#include "refold/adpcm_pack.h"
#include "refold/archive_7z.h"
#include "refold/archive_functions.h"
#include "refold/cd_image_split.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/deflate_pack.h"
#include "refold/deflate_run.h"
#include "refold/disc_functions.h"
#include "refold/file_bytes.h"
#include "refold/functions.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/h264_pack.h"
#include "refold/h265_pack.h"
#include "refold/jpeg_writer.h"
#include "refold/lossless_jpeg.h"
#include "refold/lossless_tiles.h"
#include "refold/program_stream_pack.h"
#include "refold/rar3_chunks.h"
#include "refold/rar3_pack.h"
#include "refold/rar_archive.h"
#include "refold/sensor_pack.h"
#include "refold/sound_writer.h"
#include "refold/subchannel_codec.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/fake_gamecube.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_photo.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/test_videos.h"
#include "refold/transport_pack.h"
#include "refold/xz_blocks.h"
#include "zlib.h"

namespace refold {
namespace {

// What a recipe names beside its function.
struct Made {
  std::string parameters;
  std::vector<std::string> inputs;
};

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
  RETURN_IF_ERROR(
      WriteXzBlocks(*InMemory(Times(group, 8 * times)), groups, out).status());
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

absl::StatusOr<Made> MakeDeflatePackOfSmallStreams(size_t times) {
  std::string content = Text(30'000);
  return DeflatePackOf(content, ZlibDeflate(content, 1), 160 * times);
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
  std::optional<Rar3Encoder> encoder;
  for (size_t i = 0; i < count; ++i) {
    if (i % 4 == 0) encoder.emplace(/*seed=*/1);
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
  RarFiles files = PackRarFiles(8 * times, kind);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor contents, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  Rar3PackWriter writer(contents, record, {.usual_size = 15'000});
  size_t size = files.contents.size() / files.packed.size();
  for (size_t begin = 0; begin < files.packed.size(); begin += 4) {
    std::vector<Rar3PackedFile> run;
    for (size_t i = begin; i < begin + 4; ++i) {
      run.push_back({.packed = InMemory(files.packed[i]),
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

absl::StatusOr<Made> MakeUnrar4WithCheckpoints(size_t times) {
  ASSIGN_OR_RETURN(Made made, MakeUnrar4(times));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  // Two files, so that there is one between those that need each other.
  constexpr CheckpointSpacing kSpacing = {.bytes = 80'000};
  RETURN_IF_ERROR(WriteUnrar4Checkpoints(made.parameters,
                                         {InMemory(made.inputs.at(0))},
                                         kSpacing, out)
                      .status());
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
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
  RETURN_IF_ERROR(WriteUnpackCheckpoints(parameters, {InMemory(made.packed)},
                                         {.bytes = 100'000}, out)
                      .status());
  ASSIGN_OR_RETURN(std::string checkpoints, Contents(out));
  return Made{.parameters = parameters, .inputs = {made.packed, checkpoints}};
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
  ASSIGN_OR_RETURN(SplitDisc split, SplitGameCubeDisc(InMemory(image)));
  Made made = {.parameters = "", .inputs = {std::move(split.map)}};
  for (const std::shared_ptr<const Bytes> &part : split.data) {
    ASSIGN_OR_RETURN(made.inputs.emplace_back(), ReadAll(*part));
  }
  return made;
}

absl::StatusOr<Made> MakeGcz(size_t times) {
  constexpr size_t kBlock = 16'384;
  std::string block = Text(kBlock);
  size_t blocks = 20 * times;
  uLongf size = compressBound(kBlock);
  std::vector<uint8_t> bytes(size);
  if (compress(bytes.data(), &size, bedrock::BlobOf(block).data(), kBlock) !=
      Z_OK) {
    return absl::InternalError("zlib");
  }
  bytes.resize(size);
  std::string packed(bytes.begin(), bytes.end());
  std::string gcz = LittleEndian(0xB10BC001, 4) + LittleEndian(0, 4) +
                    LittleEndian(blocks * size, 8) +
                    LittleEndian(blocks * kBlock, 8) + LittleEndian(kBlock, 4) +
                    LittleEndian(blocks, 4);
  for (size_t i = 0; i < blocks; ++i) gcz += LittleEndian(i * size, 8);
  uLong checksum = adler32(1, bedrock::BlobOf(packed).data(),
                           static_cast<uInt>(packed.size()));
  for (size_t i = 0; i < blocks; ++i) gcz += LittleEndian(checksum, 4);
  gcz += Times(packed, blocks);

  std::shared_ptr<const Bytes> file = InMemory(gcz);
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> image, OpenGczImage(file));
  ASSIGN_OR_RETURN(SplitGczFile split, SplitGcz(file, *image));
  if (split.rest_blocks != 0) return absl::InternalError("not made again");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), ReadAll(*image));
  made.inputs.push_back(std::move(split.record));
  return made;
}

absl::StatusOr<Made> MakeCdImageOfRuns(size_t times) {
  std::string image;
  std::mt19937 random(1);
  for (uint64_t frame = 0; frame < 400 * times; frame += 20) {
    image += MakeCdSectors(CdSectorKind::kMode2Form1, 10, frame, random, 16);
    image +=
        MakeCdSectors(CdSectorKind::kMode2Form2, 10, frame + 10, random, 16);
  }
  ASSIGN_OR_RETURN(SplitCd split, SplitCdImage(InMemory(image)));
  Made made = {.parameters = "", .inputs = {std::move(split.record)}};
  for (const std::shared_ptr<const Bytes> &stream : split.streams) {
    if (stream == nullptr) continue;
    ASSIGN_OR_RETURN(made.inputs.emplace_back(), ReadAll(*stream));
  }
  return made;
}

template <class Writer, class Stream>
absl::StatusOr<Made> MakeVideoPack(std::string_view name, size_t times) {
  // Each picture that can begin a chunk does.
  ASSIGN_OR_RETURN(std::vector<uint8_t> video, ReadTestVideo(name));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  Writer writer({.usual_chunk = 1}, rest, record);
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

absl::StatusOr<Made> MakeH264Pack(size_t times) {
  return MakeVideoPack<H264PackWriter, H264Stream>("main", times);
}

absl::StatusOr<Made> MakeH265Pack(size_t times) {
  return MakeVideoPack<H265PackWriter, H265Stream>("h265_usual.265", times);
}

absl::StatusOr<Made> MakeJpegPack(size_t times) {
  // Every row of a small picture is a chunk.
  std::string picture = MakeJpeg({.width = 160, .height = 128, .quality = 95});
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest, EmptyFile());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record, EmptyFile());
  ASSIGN_OR_RETURN(
      JpegPackFacts facts,
      WriteJpegPack({.usual_chunk = 1}, *InMemory(Times(picture, times)), rest,
                    record));
  if (facts.pictures != times) return absl::InternalError("not packed");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> PictureOf(size_t times, bool has_lenses) {
  constexpr size_t kWidth = 200;
  constexpr size_t kRows = 16;
  std::vector<uint16_t> samples = MakeSensorPicture(
      {.width = kWidth, .rows = kRows, .has_lenses = has_lenses});
  std::string part = has_lenses ? LensBytes(samples) : SensorBytes(samples);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(
      bool is_picture,
      WriteSensorPicture({.has_lenses = has_lenses, .chunk_rows = kRows},
                         *InMemory(Times(part, 8 * times)), kWidth, out));
  if (!is_picture) return absl::InternalError("no picture");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

absl::StatusOr<Made> MakeSensor(size_t times) {
  return PictureOf(times, /*has_lenses=*/false);
}
absl::StatusOr<Made> MakeLens(size_t times) {
  return PictureOf(times, /*has_lenses=*/true);
}

absl::StatusOr<Made> MakeLosslessTiles(size_t times) {
  // One tile across, of samples of two components.
  constexpr size_t kWidth = 64;
  constexpr size_t kTileRows = 32;
  std::vector<uint8_t> header = {0xFF, 0xD8, 0xFF, 0xC4, 0, 36, 0};
  for (int bits = 1; bits <= 16; ++bits) header.push_back(bits == 5 ? 17 : 0);
  for (uint8_t bits = 0; bits <= 16; ++bits) header.push_back(bits);
  header.insert(header.end(),
                {0xFF, 0xC3, 0, 14, 16,   0, kTileRows, 0,    kWidth / 2, 2,
                 0,    0x11, 0, 1,  0x11, 0, 0xFF,      0xDA, 0,          10,
                 2,    0,    0, 1,  0,    1, 0,         0});
  std::vector<uint16_t> tile =
      MakeSensorPicture({.width = kWidth, .rows = kTileRows});
  ASSIGN_OR_RETURN(std::vector<uint8_t> packed,
                   WriteLosslessJpeg(header, tile, false));
  size_t tiles = 8 * times;
  std::string samples = Times(SensorBytes(tile), tiles);
  std::shared_ptr<const Bytes> bytes = InMemory(samples);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  LosslessTilesWriter writer({.stride = kWidth,
                              .width = kWidth,
                              .rows = kTileRows * tiles,
                              .tile_width = kWidth,
                              .tile_rows = kTileRows},
                             *bytes, out);
  for (size_t i = 0; i < tiles; ++i) {
    RETURN_IF_ERROR(writer.AddRow(std::array{packed}));
  }
  ASSIGN_OR_RETURN(TileCounts counts, writer.Finish());
  if (counts.made != tiles) return absl::InternalError("not made again");
  Made made = {.parameters = "", .inputs = {samples}};
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

absl::StatusOr<Made> MakeTransportStream(size_t times) {
  constexpr size_t kPacket = 188;
  constexpr size_t kChunkPackets = 64;
  std::string noise = Text(kPacket);
  std::string part;
  for (size_t i = 0; i < kChunkPackets; ++i) {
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
                   WriteTransportParts({.chunk_packets = kChunkPackets},
                                       *InMemory(Times(part, 8 * times)), video,
                                       rest, record));
  if (!is_transport) return absl::InternalError("no transport stream");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(video));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(rest));
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(record));
  return made;
}

absl::StatusOr<Made> MakeProgramStream(size_t times) {
  constexpr size_t kPayload = 200;
  // The header of a pack, always of one time.
  std::string pack("\0\0\1\xBA\x44\0\4\0\4\1\1\x89\xC3\xF8", 14);
  std::string part;
  for (size_t i = 0; i < 16; ++i) {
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

absl::StatusOr<Made> MakeSoundRecord(size_t times) {
  constexpr size_t kFrames = 2048;
  std::string part = SoundBytes(MakeSound({.frames = kFrames}));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(bool is_sound,
                   WriteSound({.chunk_frames = kFrames},
                              *InMemory(Times(part, 4 * times)), 2, out));
  if (!is_sound) return absl::InternalError("no sound");
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

absl::StatusOr<Made> MakeAdpcmRecord(size_t times) {
  constexpr size_t kFrames = 128;
  std::string part = AdpcmOf(
      MakeSound({.channels = 1, .frames = kFrames * kAdpcmFrameSamples}));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  RETURN_IF_ERROR(WriteAdpcm({.chunk_frames = kFrames},
                             *InMemory(Times(part, 8 * times)), out));
  Made made;
  ASSIGN_OR_RETURN(made.inputs.emplace_back(), Contents(out));
  return made;
}

// What still breaks the rule. A form may only move up in this list.
enum class Known : uint8_t {
  kConstant,
  // To open the object, its whole index is read.
  kOpenGrows,
  // A read makes all that is before it. Opening costs the same.
  kReadGrows,
  // Both.
  kBothGrow,
};

struct Form {
  // Of the test.
  std::string_view name;
  // The function's, and its version.
  std::string_view function;
  // Makes an object that is `times` the same, or nearly.
  absl::StatusOr<Made> (*make)(size_t times);
  Known known = Known::kConstant;
  // What a binary search in the object, and not in memory, adds to a read.
  Cost search = {};

  friend void PrintTo(const Form &form, std::ostream *out) {
    *out << form.function;
  }
};

// A new function has to be here, with something that makes such objects, each
// of the same thing over and over. The larger one needs at least 32 chunks more
// than the smaller one, or a look at each of them does not show.
constexpr Form kForms[] = {
    {"Join", "join 1", MakeJoin, Known::kOpenGrows},
    {"Slice", "slice 1", MakeSlice},
    {"Gather", "gather 1", MakeGather, Known::kOpenGrows},
    {"ShortGather", "gather 2", MakeShortGather, Known::kOpenGrows},
    {"Unxz", "unxz 1", MakeUnxz, Known::kOpenGrows},
    {"DeflatePack", "deflate-pack 1", MakeDeflatePack, Known::kOpenGrows},
    {"DeflatePackOfSmallStreams", "deflate-pack 1",
     MakeDeflatePackOfSmallStreams, Known::kOpenGrows},
    {"Rar4Pack", "rar4-pack 1", MakeRar4Pack, Known::kOpenGrows},
    {"Rar4PackWithPpmd", "rar4-pack 1", MakeRar4PackWithPpmd,
     Known::kOpenGrows},
    {"Rar4PackWithFilters", "rar4-pack 1", MakeRar4PackWithFilters,
     Known::kOpenGrows},
    {"Unrar4", "unrar4 1", MakeUnrar4, Known::kBothGrow},
    {"Unrar4WithCheckpoints",
     "unrar4 2",
     MakeUnrar4WithCheckpoints,
     Known::kOpenGrows,
     // As that of "unpack".
     {.steps = 60, .copied = 48, .input_bytes = 48}},
    {"Unrar", "unrar 1", MakeUnrar, Known::kReadGrows},
    {"Unpack", "unpack 1", MakeUnpack, Known::kReadGrows},
    {"UnpackWithCheckpoints",
     "unpack 2",
     MakeUnpackWithCheckpoints,
     Known::kConstant,
     // It reads three rows more of the table.
     {.steps = 60, .copied = 48, .input_bytes = 48}},
    {"ChdOfData", "chd-image 1", MakeChdOfData, Known::kOpenGrows},
    {"ChdOfSound", "chd-image 1", MakeChdOfSound, Known::kOpenGrows},
    {"Subchannel", "subchannel 1", MakeSubchannel, Known::kOpenGrows},
    {"GameCubeDisc", "gamecube-disc 1", MakeGameCubeDisc, Known::kOpenGrows},
    {"Gcz", "gcz 1", MakeGcz, Known::kOpenGrows},
    {"CdImage", "cd-image 1", MakeCdImageOfRuns, Known::kOpenGrows},
    {"H264Pack", "h264-pack 2", MakeH264Pack, Known::kOpenGrows},
    {"H265Pack", "h265-pack 1", MakeH265Pack, Known::kOpenGrows},
    {"JpegPack", "jpeg-pack 1", MakeJpegPack, Known::kOpenGrows},
    {"SensorPicture", "sensor-picture 1", MakeSensor, Known::kOpenGrows},
    {"LensPicture", "lens-picture 1", MakeLens, Known::kOpenGrows},
    {"LosslessTiles", "lossless-tiles 1", MakeLosslessTiles, Known::kOpenGrows},
    {"TransportStream", "transport-stream 1", MakeTransportStream,
     Known::kOpenGrows},
    {"ProgramStream", "program-stream 1", MakeProgramStream, Known::kOpenGrows},
    {"Sound", "sound 1", MakeSoundRecord, Known::kOpenGrows},
    {"Adpcm", "adpcm 1", MakeAdpcmRecord, Known::kOpenGrows},
};

// As AllFunctions, but in this process, where the same work takes the same
// number of steps. read_cost_meter_test has a function in a process of its own,
// too.
Functions FunctionsHere() {
  Functions functions = DecodingFunctions(testing::TempDir());
  for (const auto &function : OrderingFunctions()) {
    functions.push_back(function);
  }
  return functions;
}

std::string NameOf(const Function &function) {
  return absl::StrCat(function.name(), " ", function.version());
}

TEST(ReadCostTest, EveryFunctionOfNormalModeIsMeasured) {
  std::set<std::string> found;
  for (const auto &function : FunctionsHere()) {
    if (function->is_deep()) continue;
    std::string name = NameOf(*function);
    found.insert(name);
    EXPECT_TRUE(absl::c_any_of(
        kForms, [&](const Form &form) { return form.function == name; }))
        << name << " has nothing in kForms that makes it";
  }
  for (const Form &form : kForms) {
    EXPECT_TRUE(found.contains(std::string(form.function))) << form.function;
  }
}

class ReadCostTest : public testing::TestWithParam<Form> {};

TEST_P(ReadCostTest, DoesNotGrow) {
  std::vector<std::shared_ptr<const Function>> all = FunctionsHere();
  auto function = absl::c_find_if(
      all, [](const auto &one) { return NameOf(*one) == GetParam().function; });
  ASSERT_NE(function, all.end());
  std::vector<Cost> open;
  std::vector<Cost> read;
  for (size_t times : {size_t{1}, size_t{8}}) {
    ASSERT_OK_AND_ASSIGN(Made made, GetParam().make(times));
    std::vector<std::shared_ptr<const Bytes>> inputs;
    for (const std::string &input : made.inputs) {
      inputs.push_back(InMemory(input));
    }
    ASSERT_OK_AND_ASSIGN(
        ReadCost cost,
        MeasureReads(**function, made.parameters, inputs, times));
    // An index is a small part of what there is.
    uint64_t input_bytes = 0;
    for (const std::string &input : made.inputs) input_bytes += input.size();
    EXPECT_LE(cost.open.input_bytes, input_bytes / 8);
    open.push_back(cost.open);
    read.push_back(cost.read);
  }
  Known known = GetParam().known;
  bool open_grows = known == Known::kOpenGrows || known == Known::kBothGrow;
  bool read_grows = known == Known::kReadGrows || known == Known::kBothGrow;
  constexpr std::string_view kNoLonger =
      "It no longer grows: say so in kForms.";
  std::string growing = GrowingParts(open);
  if (open_grows) {
    EXPECT_NE(growing, "") << kNoLonger;
  } else {
    EXPECT_EQ(growing, "") << "to open it";
  }
  // The larger one may be so much more.
  read.front().steps += GetParam().search.steps;
  read.front().copied += GetParam().search.copied;
  read.front().input_bytes += GetParam().search.input_bytes;
  growing = GrowingParts(read);
  if (read_grows) {
    EXPECT_NE(growing, "") << kNoLonger;
  } else {
    EXPECT_EQ(growing, "") << "to read it";
  }
}

INSTANTIATE_TEST_SUITE_P(Forms, ReadCostTest, testing::ValuesIn(kForms),
                         [](const testing::TestParamInfo<Form> &form) {
                           return std::string(form.param.name);
                         });

}  // namespace
}  // namespace refold

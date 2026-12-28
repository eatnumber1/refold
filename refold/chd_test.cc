// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The writer and the reader of CHD. The reader decodes with libchdr, which
// shares no code with the writer.
#include "libchdr/chd.h"

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <sys/types.h>

#include <algorithm>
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

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "lzma_sdk/Sha1.h"
#include "refold/byte_source.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"
#include "refold/chd_reader.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/core/bytes.h"
#include "refold/sdk.h"
#include "refold/testonly/fake_disc.h"
#include "refold/testonly/file_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::ElementsAreArray;
using ::testing::Gt;
using ::testing::HasSubstr;

using Image = std::vector<uint8_t>;
using TrackType = CdSheet::TrackType;

struct ReadFile {
  std::unique_ptr<const Bytes> bytes;
};
// A reader, and before it the file that it reads.
class OpenedChd : private ReadFile, public ChdReader {
 public:
  OpenedChd(std::unique_ptr<const Bytes> file, ChdReader reader)
      : ReadFile{std::move(file)}, ChdReader(std::move(reader)) {}
};

absl::StatusOr<OpenedChd> OpenChd(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BytesOf(file));
  ASSIGN_OR_RETURN(ChdReader reader, ChdReader::Open(*bytes));
  return OpenedChd(std::move(bytes), std::move(reader));
}

absl::StatusOr<bedrock::FileDescriptor> EmptyFile() {
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                   O_TMPFILE | O_RDWR, 0600);
}

absl::Status WriteAt(const bedrock::FileDescriptor &file, off_t offset,
                     std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                       file, data.data(), data.size(), offset));
    data = data.subspan(count);
    offset += static_cast<off_t>(count);
  }
  return absl::OkStatus();
}

struct Chd {
  bedrock::FileDescriptor file;
  uint64_t bytes;
};

// A file with these bytes.
absl::StatusOr<bedrock::FileDescriptor> FileOf(std::span<const uint8_t> bytes) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, EmptyFile());
  RETURN_IF_ERROR(WriteAt(file, 0, bytes));
  return file;
}

absl::StatusOr<Chd> Write(std::span<const ChdTrack> tracks,
                          std::span<const uint8_t> image,
                          std::span<const uint8_t> subchannel = {}) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor plain, FileOf(image));
  FileSource source(plain, 0, image.size());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor plain_subchannel,
                   FileOf(subchannel));
  FileSource subchannel_source(plain_subchannel, 0, subchannel.size());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, EmptyFile());
  ASSIGN_OR_RETURN(
      uint64_t bytes,
      WriteChd(tracks, source,
               subchannel.empty() ? nullptr : &subchannel_source, file));
  return Chd{.file = std::move(file), .bytes = bytes};
}

TEST(ChdTest, AMixedDiscSurvives) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  EXPECT_LT(chd.bytes, disc.image.size() * 2 / 3);

  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  ASSERT_EQ(reader.image_bytes(), disc.image.size());
  Image read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);
}

// A disc has 40,000 hunks and more, so that a little for each is a lot.
TEST(ChdTest, TheWriterKeepsNoMemory) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  // What is made once and kept, such as tables, is there after the first.
  ASSERT_THAT(Write(disc.tracks, disc.image), IsOk());
  size_t before = mallinfo2().uordblks;
  ASSERT_THAT(Write(disc.tracks, disc.image), IsOk());
  EXPECT_LT(mallinfo2().uordblks, before + 16 * 1024);
}

TEST(ChdTest, ReadsAtAnyPlace) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(OpenedChd opened, OpenChd(chd.file));
  ChdReader reader = std::move(opened);
  std::mt19937 random(2);
  for (int i = 0; i < 300; ++i) {
    size_t offset = random() % disc.image.size();
    // Often within a sector, and often of an odd length.
    size_t size = std::min<size_t>(random() % (i % 2 == 0 ? 10 : 30'000),
                                   disc.image.size() - offset);
    Image read(size);
    ASSERT_THAT(reader.Read(offset, read), IsOk());
    ASSERT_TRUE(
        std::ranges::equal(read, std::span(disc.image).subspan(offset, size)))
        << size << " bytes at " << offset;
  }
  EXPECT_THAT(reader.Read(disc.image.size(), {}), IsOk());
  std::array<uint8_t, 2> two;
  EXPECT_THAT(reader.Read(disc.image.size() - 1, two),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ChdTest, SectorsWithoutTheirFramingSurvive) {
  std::mt19937 random(3);
  FakeDisc disc;
  for (auto [type, sector_bytes] : {std::pair{TrackType::kMode1, 2048U},
                                    std::pair{TrackType::kMode2, 2336U},
                                    std::pair{TrackType::kMode2, 2048U},
                                    std::pair{TrackType::kMode2, 2324U}}) {
    disc.tracks.push_back(
        {.type = type, .sector_bytes = sector_bytes, .sectors = 9});
    for (uint32_t i = 0; i < 9 * sector_bytes; ++i) {
      disc.image.push_back(static_cast<uint8_t>(random() % 16));
    }
  }
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  Image read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);
  EXPECT_THAT(reader.Check(), IsOk());
}

TEST(ChdTest, ACloneCdImageSurvivesWithItsSubchannelData) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadCloneCdDisc());
  ASSERT_EQ(disc.subchannel.size(), 221 * 96);
  ASSERT_OK_AND_ASSIGN(Chd chd,
                       Write(disc.tracks, disc.image, disc.subchannel));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  Image read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);

  ASSERT_EQ(reader.subchannel_bytes(), disc.subchannel.size());
  read.resize(disc.subchannel.size());
  ASSERT_THAT(reader.ReadSubchannel(0, read), IsOk());
  EXPECT_TRUE(read == disc.subchannel);
  EXPECT_THAT(reader.Check(), IsOk());
  std::mt19937 random(5);
  for (int i = 0; i < 100; ++i) {
    size_t offset = random() % disc.subchannel.size();
    size_t size =
        std::min<size_t>(random() % 300, disc.subchannel.size() - offset);
    read.resize(size);
    ASSERT_THAT(reader.ReadSubchannel(offset, read), IsOk());
    ASSERT_TRUE(std::ranges::equal(
        read, std::span(disc.subchannel).subspan(offset, size)))
        << size << " bytes at " << offset;
  }
  std::array<uint8_t, 2> two;
  EXPECT_THAT(reader.ReadSubchannel(disc.subchannel.size() - 1, two),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ChdTest, AGdRomSurvivesWithoutItsPadding) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadGdDisc());
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  ASSERT_EQ(reader.image_bytes(), disc.image.size());
  Image read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);
  EXPECT_THAT(reader.Check(), IsOk());

  // The second track as one of a CD.
  std::string start(1000, '\0');
  ASSERT_THAT(bedrock::syscalls::pread(chd.file, start.data(), start.size(), 0),
              IsOkAndHolds(start.size()));
  size_t second = start.find("CHGD", start.find("CHGD") + 1);
  size_t padding = start.find("PAD:", second);
  ASSERT_NE(padding, std::string::npos);
  std::string_view tag = "CHT2";
  std::string_view other = "X";
  ASSERT_THAT(
      WriteAt(chd.file, static_cast<off_t>(second), bedrock::BlobOf(tag)),
      IsOk());
  ASSERT_THAT(
      WriteAt(chd.file, static_cast<off_t>(padding), bedrock::BlobOf(other)),
      IsOk());
  EXPECT_THAT(OpenChd(chd.file),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("partly")));

  // All tracks are of a GD-ROM, or none is.
  disc.tracks[1].gd_padding = std::nullopt;
  EXPECT_THAT(Write(disc.tracks, disc.image),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ChdTest, BytesThatNoReadShowsAreReported) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadCloneCdDisc());
  std::span<const ChdTrack> track = std::span(disc.tracks).first(1);
  ASSERT_OK_AND_ASSIGN(
      Chd chd,
      Write(track, std::span(disc.image).first(track[0].image_bytes()),
            std::span(disc.subchannel).first(track[0].subchannel_bytes())));
  std::string start(400, '\0');
  ASSERT_THAT(bedrock::syscalls::pread(chd.file, start.data(), start.size(), 0),
              IsOkAndHolds(start.size()));
  // The text of the track comes after the header and its own of 16 bytes.
  std::string text = start.substr(140, start.find('\0', 140) + 1 - 140);
  for (std::pair<std::string_view, std::string_view> change :
       {std::pair("RW_RAW", "NONE  "), std::pair("MODE1_RAW", "MODE1    ")}) {
    std::string changed = absl::StrReplaceAll(text, {change});
    ASSERT_NE(changed, text);
    // The SHA-1 of the file is over that of its frames and those of its texts.
    Sha1 sha1;
    sha1.Update(bedrock::BlobOf(std::string_view(start)).subspan(64, 20));
    sha1.Update(bedrock::BlobOf(std::string_view("CHT2")));
    sha1.Update(Sha1Of(bedrock::BlobOf(changed)));
    ASSERT_THAT(WriteAt(chd.file, 140, bedrock::BlobOf(changed)), IsOk());
    ASSERT_THAT(WriteAt(chd.file, 84, sha1.Finish()), IsOk());
    ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
    EXPECT_THAT(reader.Check(), StatusIs(absl::StatusCode::kUnimplemented))
        << changed;
  }
}

TEST(ChdTest, OnlySomeTracksHaveSubchannelData) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadCloneCdDisc());
  // The first and the last of three.
  disc.tracks[0].subchannel = ChdTrack::Subchannel::kRw;
  disc.tracks[1].subchannel = ChdTrack::Subchannel::kNone;
  uint64_t gone = disc.tracks[1].sectors * 96;
  disc.subchannel.resize(disc.subchannel.size() - gone);
  ASSERT_OK_AND_ASSIGN(Chd chd,
                       Write(disc.tracks, disc.image, disc.subchannel));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  ASSERT_EQ(reader.subchannel_bytes(), disc.subchannel.size());
  Image read(disc.subchannel.size());
  ASSERT_THAT(reader.ReadSubchannel(0, read), IsOk());
  EXPECT_TRUE(read == disc.subchannel);
  read.resize(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);
}

TEST(ChdTest, TheSubchannelDataMustBeAsLongAsItsTracks) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadCloneCdDisc());
  Image longer = disc.subchannel;
  longer.push_back(0);
  std::span<const uint8_t> shorter = std::span(disc.subchannel).first(96);
  for (std::span<const uint8_t> wrong : {std::span<const uint8_t>(longer),
                                         shorter, std::span<const uint8_t>()}) {
    EXPECT_THAT(Write(disc.tracks, disc.image, wrong),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  // Data that no track has.
  for (ChdTrack &track : disc.tracks) {
    track.subchannel = ChdTrack::Subchannel::kNone;
  }
  EXPECT_THAT(Write(disc.tracks, disc.image, disc.subchannel),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ChdTest, StoresARepeatedHunkOnce) {
  // 100 hunks of noise that are the same, then 100 that are silent.
  std::mt19937 random(4);
  Image image(800 * kCdSectorBytes);
  std::ranges::generate(std::span(image).first(8 * kCdSectorBytes),
                        [&] { return static_cast<uint8_t>(random()); });
  for (size_t i = 1; i < 100; ++i) {
    std::ranges::copy(std::span(image).first(8 * kCdSectorBytes),
                      &image[i * 8 * kCdSectorBytes]);
  }
  image.resize(1600 * kCdSectorBytes);
  ChdTrack track = {
      .type = TrackType::kAudio, .sector_bytes = 2352, .sectors = 1600};
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(std::span(&track, 1), image));
  EXPECT_LT(chd.bytes, 2 * kChdHunkBytes);
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  Image read(image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == image);
}

// Opens `chd` with libchdr alone, which closes neither the stream nor the file
// behind it.
struct Decoder {
  struct CloseStream {
    void operator()(FILE *opened) const { fclose(opened); }
  };
  struct CloseChd {
    void operator()(chd_file *opened) const { chd_close(opened); }
  };
  std::unique_ptr<FILE, CloseStream> stream;
  std::unique_ptr<chd_file, CloseChd> file;
};

absl::StatusOr<Decoder> OpenWithLibchdr(const Chd &chd) {
  Decoder decoder;
  std::string path =
      absl::StrCat("/proc/self/fd/", bedrock::DescriptorNumber(chd.file));
  decoder.stream.reset(fopen(path.c_str(), "rb"));
  if (decoder.stream == nullptr) return absl::ErrnoToStatus(errno, path);
  chd_file *file = nullptr;
  chd_error error =
      chd_open_file(decoder.stream.get(), CHD_OPEN_READ, nullptr, &file);
  if (error != CHDERR_NONE) return absl::DataLossError(chd_error_string(error));
  decoder.file.reset(file);
  return decoder;
}

TEST(ChdTest, EachCodecIsTheSmallestForSomeData) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(Decoder decoder, OpenWithLibchdr(chd));
  const chd_header &header = *chd_get_header(decoder.file.get());
  // The map has 12 bytes for each hunk, the first of them its codec.
  std::array<int, 16> uses{};
  for (size_t i = 0; i < header.totalhunks; ++i) {
    ++uses[bedrock::SpanOf(header.rawmap, header.totalhunks * 12)[i * 12] % 16];
  }
  EXPECT_THAT(std::span(uses).first(3), Each(Gt(0)));
}

TEST(ChdTest, AHunkOfDataAndMusicSurvivesAsFlac) {
  // Four sectors of data, which have a sync pattern and an ECC, then four of
  // music, which only FLAC makes much smaller.
  Image image;
  for (uint8_t i = 0; i < 4; ++i) {
    std::array<uint8_t, kCdSectorBytes> sector;
    Image payload(CdPayloadBytes(CdSectorKind::kMode1));
    ASSERT_THAT(RebuildCdSector(CdSectorKind::kMode1, CdAddress{0, 2, i},
                                payload, sector),
                IsOk());
    image.insert(image.end(), sector.begin(), sector.end());
  }
  ASSERT_OK_AND_ASSIGN(FakeDisc music, LoadDisc("hidden_track"));
  image.insert(image.end(), &music.image[30 * kCdSectorBytes],
               &music.image[34 * kCdSectorBytes]);
  std::vector<ChdTrack> tracks = {
      {.type = TrackType::kMode1, .sector_bytes = 2352, .sectors = 4},
      {.type = TrackType::kAudio, .sector_bytes = 2352, .sectors = 4}};
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(tracks, image));
  ASSERT_OK_AND_ASSIGN(Decoder decoder, OpenWithLibchdr(chd));
  EXPECT_EQ(chd_get_header(decoder.file.get())->rawmap[0], 2);

  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  Image read(image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == image);
}

TEST(ChdTest, TheHeaderHasTheHashOfTheFrames) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(Decoder decoder, OpenWithLibchdr(chd));
  chd_file *file = decoder.file.get();
  chd_header header = *chd_get_header(file);
  EXPECT_EQ(header.version, 5);
  // 36 + 20 + 92 + 16 frames with what fills up each track, half a hunk more
  // than 20 hunks.
  EXPECT_EQ(header.logicalbytes, 164 * kChdFrameBytes);
  EXPECT_EQ(header.unitbytes, kChdFrameBytes);

  CSha1 sha1;
  Sha1_Init(&sha1);
  Image hunk(header.hunkbytes);
  for (uint32_t i = 0; i < header.totalhunks; ++i) {
    ASSERT_EQ(chd_read(file, i, hunk.data()), CHDERR_NONE);
    Sha1_Update(
        &sha1, hunk.data(),
        std::min<uint64_t>(hunk.size(), header.logicalbytes - i * hunk.size()));
  }
  std::array<uint8_t, SHA1_DIGEST_SIZE> digest;
  Sha1_Final(&sha1, digest.data());
  EXPECT_THAT(header.rawsha1, ElementsAreArray(digest));
}

// Changes the byte at `offset` to `value`.
void Patch(const Chd &chd, uint64_t offset, uint8_t value) {
  ASSERT_THAT(
      WriteAt(chd.file, static_cast<off_t>(offset), std::span(&value, 1)),
      IsOk());
}

uint8_t ByteAt(const Chd &chd, uint64_t offset) {
  uint8_t byte = 0;
  EXPECT_THAT(
      bedrock::syscalls::pread(chd.file, &byte, 1, static_cast<off_t>(offset)),
      IsOk());
  return byte;
}

uint64_t NumberAt(const Chd &chd, uint64_t offset, uint64_t size) {
  uint64_t number = 0;
  for (uint64_t i = 0; i < size; ++i) {
    number = number << 8 | ByteAt(chd, offset + i);
  }
  return number;
}

constexpr uint64_t kMapOffsetAt = 40;

TEST(ChdTest, DamageIsAnErrorAndNeverWrongBytes) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  uint64_t map = NumberAt(chd, kMapOffsetAt, 8);
  int errors = 0;
  // Each byte of the header, the tracks' texts and the map, and some between.
  for (uint64_t offset = 0; offset < chd.bytes;
       offset += offset < 700 || offset >= map ? 1 : 997) {
    uint8_t byte = ByteAt(chd, offset);
    Patch(chd, offset, byte ^ 0x02);
    absl::StatusOr<OpenedChd> reader = OpenChd(chd.file);
    if (reader.ok()) {
      EXPECT_THAT(reader->tracks(), ElementsAreArray(disc.tracks)) << offset;
      ASSERT_EQ(reader->image_bytes(), disc.image.size()) << offset;
      Image read(disc.image.size());
      if (reader->Read(0, read).ok()) {
        EXPECT_TRUE(read == disc.image) << offset;
      } else {
        ++errors;
      }
    } else {
      ++errors;
    }
    Patch(chd, offset, byte);
  }
  EXPECT_GT(errors, 700);
}

TEST(ChdTest, ComparesTheHashOfAllFrames) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  EXPECT_THAT(reader.Check(), IsOk());

  // A CHD of other frames, with the hash of these.
  std::array<uint8_t, 40> hashes;
  ASSERT_THAT(
      bedrock::syscalls::pread(chd.file, hashes.data(), hashes.size(), 64),
      IsOk());
  disc.image[1'000] ^= 1;
  ASSERT_OK_AND_ASSIGN(Chd other, Write(disc.tracks, disc.image));
  ASSERT_THAT(WriteAt(other.file, 64, hashes), IsOk());
  ASSERT_OK_AND_ASSIGN(OpenedChd other_reader, OpenChd(other.file));
  EXPECT_THAT(other_reader.Check(), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ChdTest, WhatItCannotServeIsRefused) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  auto open_with = [&](uint64_t offset, std::span<const uint8_t> bytes) {
    absl::StatusOr<Chd> chd = Write(disc.tracks, disc.image);
    if (!chd.ok()) return chd.status();
    absl::Status status = WriteAt(chd->file, static_cast<off_t>(offset), bytes);
    if (!status.ok()) return status;
    return OpenChd(chd->file).status();
  };
  using enum absl::StatusCode;
  // An older version, no codec, and the SHA-1 of a parent.
  EXPECT_THAT(open_with(12, std::array<uint8_t, 4>{0, 0, 0, 4}),
              StatusIs(kUnimplemented));
  EXPECT_THAT(open_with(16, std::array<uint8_t, 16>{}),
              StatusIs(kUnimplemented));
  EXPECT_THAT(open_with(104, std::array<uint8_t, 1>{1}),
              StatusIs(kUnimplemented));
  // The first track as one of a GD-ROM in the old form, and in the new one.
  EXPECT_THAT(open_with(124, std::array<uint8_t, 4>{'C', 'H', 'G', 'T'}),
              StatusIs(kUnimplemented));
  EXPECT_THAT(open_with(124, std::array<uint8_t, 4>{'C', 'H', 'G', 'D'}),
              StatusIs(kDataLoss, HasSubstr("GD-ROM")));
  // Units of 512 bytes, as of a hard disk.
  EXPECT_THAT(open_with(60, std::array<uint8_t, 4>{0, 0, 2, 0}),
              StatusIs(kInvalidArgument));
  // A length that no CD has.
  EXPECT_THAT(open_with(32, std::array<uint8_t, 1>{1}), StatusIs(kDataLoss));
}

// To open a CHD, the places of all of its hunks are read. No proof: the reader
// calls libchdr and a hash.
TEST(ChdTest, TooManyHunksAreRefused) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  // Hunks of one frame, and one more of them than there may be.
  std::array<uint8_t, 8> length{};
  uint64_t bytes = (kChdMostHunks + 1) * kChdFrameBytes;
  for (size_t i = 0; i < length.size(); ++i) {
    length[length.size() - 1 - i] = static_cast<uint8_t>(bytes >> (8 * i));
  }
  const std::array<uint8_t, 4> kOneFrame = {0, 0, kChdFrameBytes >> 8,
                                            kChdFrameBytes & 0xFF};
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_THAT(WriteAt(chd.file, 32, length), IsOk());
  ASSERT_THAT(WriteAt(chd.file, 56, kOneFrame), IsOk());
  EXPECT_THAT(OpenChd(chd.file), StatusIs(absl::StatusCode::kDataLoss,
                                          HasSubstr("too many hunks")));
}

TEST(ChdTest, AnErrorOfTheFileIsReported) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  // The reader's file becomes one that nobody can read.
  ASSERT_OK_AND_ASSIGN(chd.file, bedrock::syscalls::openat(
                                     bedrock::DirFd::kCwd, testing::TempDir(),
                                     O_TMPFILE | O_WRONLY, 0600));
  ASSERT_THAT(bedrock::syscalls::ftruncate(chd.file, 5000), IsOk());
  std::array<uint8_t, 1> byte;
  EXPECT_THAT(reader.Read(0, byte), StatusIs(absl::ErrnoToStatusCode(EBADF)));
  EXPECT_THAT(OpenChd(chd.file), StatusIs(absl::ErrnoToStatusCode(EBADF)));
}

// A map of one hunk of the kind `kind`, with the right CRC and nothing else.
std::vector<uint8_t> MapOfOneHunk(uint8_t kind) {
  uint32_t crc = 0xFFFF;
  for (int i = 0; i < 12; ++i) {
    crc ^= i == 0 ? uint32_t{kind} << 8 : 0;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc << 1 ^ ((crc & 0x8000) != 0 ? 0x1021 : 0)) & 0xFFFF;
    }
  }
  std::vector<uint8_t> map = {0, 0, 0, 9, 0, 0, 0, 0, 0, 0};
  map.push_back(static_cast<uint8_t>(crc >> 8));
  map.push_back(static_cast<uint8_t>(crc));
  // No bits for the numbers. Then 4 bits for the code of each kind.
  map.resize(16);
  map.resize(24, 0x44);
  map.push_back(static_cast<uint8_t>(kind << 4));
  return map;
}

TEST(ChdTest, AMapThatLeadsNowhereIsAnError) {
  ChdTrack track = {
      .type = TrackType::kAudio, .sector_bytes = 2352, .sectors = 8};
  Image image(8 * kCdSectorBytes, 7);
  // A kind that is not there, then a hunk that is the same as itself.
  for (uint8_t kind : {uint8_t{14}, uint8_t{5}}) {
    ASSERT_OK_AND_ASSIGN(Chd chd, Write(std::span(&track, 1), image));
    ASSERT_THAT(
        WriteAt(chd.file, static_cast<off_t>(NumberAt(chd, kMapOffsetAt, 8)),
                MapOfOneHunk(kind)),
        IsOk());
    absl::StatusOr<OpenedChd> reader = OpenChd(chd.file);
    Image read(image.size());
    EXPECT_THAT(reader.ok() ? reader->Read(0, read) : reader.status(),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(ChdTest, AFileThatIsCutShortIsAnError) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc("mixed"));
  ASSERT_OK_AND_ASSIGN(Chd chd, Write(disc.tracks, disc.image));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(chd.file));
  ASSERT_THAT(bedrock::syscalls::ftruncate(chd.file, 5000), IsOk());
  Image read(disc.image.size());
  EXPECT_THAT(reader.Read(0, read), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_FALSE(OpenChd(chd.file).ok());
}

TEST(ChdTest, AnotherFileIsRefused) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, EmptyFile());
  EXPECT_FALSE(OpenChd(file).ok());
  ASSERT_THAT(WriteAt(file, 0, Image(10'000, 7)), IsOk());
  EXPECT_THAT(OpenChd(file), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ChdTest, TheImageMustBeAsLongAsItsTracks) {
  ChdTrack track = {
      .type = TrackType::kMode1, .sector_bytes = 2048, .sectors = 10};
  std::span<const ChdTrack> tracks(&track, 1);
  EXPECT_THAT(Write(tracks, Image(20'479)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(Write(tracks, Image(20'481)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(Write({}, {}), StatusIs(absl::StatusCode::kInvalidArgument));
  track.sectors = kChdMaxFrames + 1;
  EXPECT_THAT(Write(tracks, {}), StatusIs(absl::StatusCode::kInvalidArgument));
  track.sectors = 10;
  track.gd_padding = kChdMaxFrames;
  EXPECT_THAT(Write(tracks, Image(20'480)),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold

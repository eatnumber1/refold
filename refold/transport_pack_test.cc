// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/transport_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;
using ::testing::Not;
using ::testing::SizeIs;

constexpr size_t kPacket = 188;
constexpr uint32_t kVideo = 0x1011;
constexpr uint32_t kSound = 0x1100;

struct Parts {
  bool is_transport = false;
  std::string video;
  std::string rest;
  std::string record;
};

absl::StatusOr<Parts> TakeApart(std::string_view file,
                                size_t chunk_packets = 16) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor video,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  Parts parts;
  ASSIGN_OR_RETURN(parts.is_transport,
                   WriteTransportParts({.chunk_packets = chunk_packets},
                                       *InMemory(file), video, rest, record));
  if (!parts.is_transport) return parts;
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(video));
  ASSIGN_OR_RETURN(parts.video, ReadAll(*bytes));
  ASSIGN_OR_RETURN(bytes, BorrowFile(rest));
  ASSIGN_OR_RETURN(parts.rest, ReadAll(*bytes));
  ASSIGN_OR_RETURN(bytes, BorrowFile(record));
  ASSIGN_OR_RETURN(parts.record, ReadAll(*bytes));
  return parts;
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(const Parts &parts) {
  return OpenOwning(
      TransportStreamFunction(), "",
      Own(InMemory(parts.video), InMemory(parts.rest), InMemory(parts.record)));
}

absl::StatusOr<std::string> PutTogether(const Parts &parts) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file, Open(parts));
  return ReadAll(*file);
}

absl::StatusOr<std::string> Video(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> video, ReadTestVideo(name));
  return std::string(video.begin(), video.end());
}

// One packet of 188 bytes: what is given, and then `fill`.
std::string Packet(uint32_t stream, uint8_t flags, uint8_t has,
                   std::string_view bytes, char fill = 'v') {
  std::string packet = {'\x47', static_cast<char>(flags | stream >> 8),
                        static_cast<char>(stream & 0xFF),
                        static_cast<char>(has)};
  packet += bytes;
  packet.resize(kPacket, fill);
  return packet;
}

constexpr uint8_t kBegins = 0x40;
constexpr uint8_t kPayload = 0x10;
constexpr uint8_t kAdaptation = 0x20;

// The header of a PES packet with `more` bytes in its field for more.
std::string PesHeader(uint8_t more, char stream = '\xE0') {
  std::string header = {'\0', '\0', '\1', stream, '\0', '\0', '\x80', '\x80'};
  header.push_back(static_cast<char>(more));
  header.append(more, 'p');
  return header;
}

// Packets of video, so that what comes after them is in a transport stream.
std::string Begin() {
  std::string begin = Packet(kVideo, kBegins, kPayload, PesHeader(5));
  for (uint8_t i = 1; i < 16; ++i) begin += Packet(kVideo, 0, kPayload | i, "");
  return begin;
}

void ExpectSame(const std::string &file) {
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  ASSERT_TRUE(parts.is_transport);
  ASSERT_OK_AND_ASSIGN(std::string again, PutTogether(parts));
  EXPECT_TRUE(again == file);
}

TEST(TransportPackTest, RealOnesComeBack) {
  ASSERT_OK_AND_ASSIGN(std::string alone, Video("high.264"));
  for (std::string_view name : {"high.ts", "high.m2ts"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string file, Video(name));
    ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file, 4096));
    ASSERT_TRUE(parts.is_transport);
    EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
    size_t headers = file.size() - parts.video.size() - parts.rest.size();
    EXPECT_THAT(parts.record, SizeIs(Lt(headers / 4)));
    // The bytes of the video are in one piece.
    std::vector<uint8_t> video(parts.video.begin(), parts.video.end());
    std::vector<uint8_t> before(alone.begin(), alone.end());
    std::vector<std::span<const uint8_t>> units = UnitsOf(before);
    for (std::span<const uint8_t> unit : units) {
      EXPECT_FALSE(std::ranges::search(video, unit).empty());
    }
  }
}

TEST(TransportPackTest, AnyPartCanBeReadAlone) {
  ASSERT_OK_AND_ASSIGN(std::string file, Video("high.m2ts"));
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  for (size_t offset = 0; offset < file.size(); offset += 5003) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(parts));
    size_t size = std::min<size_t>(file.size() - offset, 7000);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(file.substr(offset, size)));
  }
}

TEST(TransportPackTest, TheHeadersOfTheVideoAreNoPartOfIt) {
  std::string file = Begin();
  file += Packet(kSound, kBegins, kPayload, PesHeader(5, '\xBD'), 's');
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  EXPECT_THAT(parts.video, testing::Eq(std::string(16 * 184 - 14, 'v')));
  EXPECT_THAT(parts.rest,
              testing::Eq(PesHeader(5, '\xBD') + std::string(170, 's')));
  EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
}

TEST(TransportPackTest, APacketThatSaysToHaveNothingIsNoPartOfTheVideo) {
  std::string file = Begin() + Packet(kVideo, 0, 0, "", 'n') + Begin();
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  EXPECT_THAT(parts.video, SizeIs(2 * (16 * 184 - 14)));
  EXPECT_THAT(parts.rest, testing::Eq(std::string(184, 'n')));
  EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
}

TEST(TransportPackTest, TheLargestVideoIsTaken) {
  // Another picture beside it, as for a menu.
  std::string file = Packet(kSound, kBegins, kPayload, PesHeader(5), 'm');
  file += Begin();
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  EXPECT_THAT(parts.video, SizeIs(16 * 184 - 14));
  EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
}

TEST(TransportPackTest, WhatMayBeSoundIsTheVideoOnlyIfThereIsNoOther) {
  std::string file = Packet(kSound, kBegins, kPayload, PesHeader(5, '\xFD'));
  for (size_t i = 0; i < 40; ++i) file += Packet(kSound, 0, kPayload, "");
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  EXPECT_THAT(parts.video, SizeIs(41 * 184 - 14));
  ASSERT_OK_AND_ASSIGN(parts, TakeApart(file + Begin()));
  EXPECT_THAT(parts.video, SizeIs(16 * 184 - 14));
}

TEST(TransportPackTest, PacketsAtTheirLimitsComeBack) {
  // Each alone, between others.
  std::vector<std::string> packets = {
      // Adaptation fields that fill the packet, or nearly, or would be longer.
      Packet(kVideo, 0, kAdaptation, "\xB7"),
      Packet(kVideo, 0, kAdaptation | kPayload, "\xB7"),
      Packet(kVideo, kBegins, kAdaptation | kPayload, "\xB7"),
      Packet(kVideo, 0, kAdaptation | kPayload, "\xB6"),
      Packet(kVideo, 0, kAdaptation | kPayload, "\xB8"),
      Packet(kVideo, 0, kAdaptation | kPayload, "\xFF"),
      Packet(kVideo, 0, kAdaptation | kPayload, std::string(1, '\0')),
      // Neither, and an error, which some recorders note.
      Packet(kVideo, 0x80, 0, ""),
      // Headers of PES that fill it, or would be longer.
      Packet(kVideo, kBegins, kPayload, PesHeader(175)),
      Packet(kVideo, kBegins, kPayload, PesHeader(176)),
      Packet(kVideo, kBegins, kPayload, PesHeader(255).substr(0, 184)),
      // No room for the size of the header.
      Packet(kVideo, kBegins, kAdaptation | kPayload,
             '\xAF' + std::string(175, 'a') + PesHeader(0).substr(0, 8)),
      Packet(kVideo, kBegins, kAdaptation | kPayload,
             '\xAE' + std::string(174, 'a') + PesHeader(0)),
      // It begins, but not with a header.
      Packet(kVideo, kBegins, kPayload, "abc"),
      // Nothing but 0xFF, in the video and outside of it, and all but one byte.
      Packet(0x1FFF, 0, kPayload, "", '\xFF'),
      Packet(kVideo, 0, kPayload, "", '\xFF'),
      Packet(kVideo, 0, kPayload, "x", '\xFF'),
      Packet(kVideo, kBegins, kPayload, PesHeader(3), '\xFF'),
  };
  for (size_t i = 0; i < packets.size(); ++i) {
    SCOPED_TRACE(i);
    ASSERT_THAT(packets[i], SizeIs(kPacket));
    ExpectSame(Begin() + packets[i] + Begin());
    ExpectSame(Begin() + packets[i]);
  }
}

TEST(TransportPackTest, WhatIsNoPacketComesBack) {
  std::string begin = Begin();
  for (size_t size : {1U, 4U, 187U, 188U, 189U, 192U, 5000U}) {
    SCOPED_TRACE(size);
    for (char byte : {'x', '\x47'}) {
      std::string others(size, byte);
      ExpectSame(begin + others);
      ExpectSame(begin + others + begin);
    }
    // One that ends early, and one that begins late.
    ExpectSame(begin + begin.substr(0, size) + begin);
    ExpectSame(begin + begin.substr(std::min(size, begin.size())) + begin);
  }
}

TEST(TransportPackTest, PacketsAreFoundAgainBehindOtherBytes) {
  std::string begin = Begin();
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(begin + "others" + begin, 4096));
  EXPECT_THAT(parts.rest, testing::Eq("others"));
  EXPECT_THAT(parts.video, SizeIs(2 * (16 * 184 - 14)));
}

TEST(TransportPackTest, AnyTimesAndCountsComeBack) {
  std::mt19937 random(1);
  for (uint32_t range : {1U, 3U, 1U << 20, 0U}) {
    std::string file;
    uint32_t time = 0xFFFFF000;
    for (size_t i = 0; i < 500; ++i) {
      uint32_t more = static_cast<uint32_t>(random());
      time += range == 0 ? more : 900 + more % range;
      for (uint32_t shift : {24U, 16U, 8U, 0U}) {
        file.push_back(static_cast<char>(time >> shift));
      }
      // Now and then a packet is lost, or comes twice.
      auto count = static_cast<uint8_t>((i + i / 50) & 0x0F);
      file += Packet(kVideo, i % 9 == 0 ? kBegins : 0, kPayload | count,
                     i % 9 == 0 ? PesHeader(10) : "");
    }
    ExpectSame(file);
  }
}

TEST(TransportPackTest, AnyBytesInPacketsComeBack) {
  std::mt19937 random(2);
  for (size_t round = 0; round < 40; ++round) {
    std::string file = Begin();
    for (size_t i = 0; i < 200; ++i) {
      std::string packet;
      for (size_t j = 0; j < kPacket; ++j) {
        packet.push_back(static_cast<char>(random()));
      }
      packet[0] = '\x47';
      // Half of them are of the video, and half of these begin.
      if (random() % 2 == 0) {
        packet[1] = static_cast<char>((packet[1] & 0xE0) | kVideo >> 8);
        packet[2] = static_cast<char>(kVideo & 0xFF);
        packet[3] = static_cast<char>((packet[3] & 0xCF) | kPayload);
        if (random() % 2 == 0) {
          packet[1] = static_cast<char>(packet[1] | kBegins);
          packet.replace(4, 3, std::string_view("\0\0\1", 3));
        }
      }
      if (random() % 16 == 0) packet.resize(random() % kPacket);
      file += packet;
    }
    ExpectSame(file);
  }
}

TEST(TransportPackTest, OtherFilesAreRefused) {
  std::string no_video;
  for (size_t i = 0; i < 16; ++i) no_video += Packet(kSound, 0, kPayload, "");
  for (const std::string &file : {std::string(), std::string(10000, 'x'),
                                  Begin().substr(0, kPacket), no_video}) {
    ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
    EXPECT_FALSE(parts.is_transport);
  }
  EXPECT_THAT(IsTransportStream(*InMemory(Begin())), IsOkAndHolds(true));
  EXPECT_THAT(IsTransportStream(*InMemory(no_video)), IsOkAndHolds(true));
  EXPECT_THAT(IsTransportStream(*InMemory(std::string(10000, 'x'))),
              IsOkAndHolds(false));
}

TEST(TransportPackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::string file = Begin() + Packet(kSound, 0, kPayload, "", 's') + "others";
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  for (std::string Parts::*part :
       {&Parts::video, &Parts::rest, &Parts::record}) {
    size_t errors = 0;
    size_t size = (parts.*part).size();
    for (size_t i = 0; i < size; ++i) {
      Parts damaged = parts;
      (damaged.*part)[i] = static_cast<char>((damaged.*part)[i] ^ 0x10);
      absl::StatusOr<std::string> again = PutTogether(damaged);
      if (again.ok()) {
        // The last bits of a chunk may say nothing.
        EXPECT_EQ(*again, file);
        continue;
      }
      ++errors;
      EXPECT_THAT(again, StatusIs(absl::StatusCode::kDataLoss));
    }
    EXPECT_GT(errors + 8, size);
    Parts cut = parts;
    (cut.*part).pop_back();
    EXPECT_THAT(PutTogether(cut), StatusIs(absl::StatusCode::kDataLoss));
  }
}

// Its last packet says to have a PES header that ends a byte behind it, and
// nothing but 0xFF after that. A changed copy of the writer made it.
TEST(TransportPackTest, AHeaderThatIsLongerThanItsPacketIsDamage) {
  constexpr std::string_view kWhole =
      "00f2163fbaffbfc1fffffc3ffffefefff47d46344608b7e473d093ed155d2489cfbb";
  constexpr std::string_view kDamaged =
      "f216003fbaffbfc1fffffc3ffffefefe9e7d463446089df5f83198dd3d5d5d5d5d5d"
      "5d5d61bce6b14a4b8ba7a7a7a636e4b16d487736b736afd57416b3b3b3b3b3b7a907"
      "8cafe7e7e8ad770285312523b483edaadaff3835cc537aff8010bebdcb43566af29b"
      "336fffbdc94e6f62e57f16cab3a8d4005bf3704a00b26961a28f1b55357df6c4a64e"
      "c76e5d38abcaa46912059bb2b98c3949c6cf894d1363ef3fe328197aa73d4f3ca801"
      "506a276fb1f27c0a42eb121e0b3f773cd84e2692d8f160";
  std::string whole;
  std::string damaged;
  ASSERT_TRUE(absl::HexStringToBytes(kWhole, &whole));
  ASSERT_TRUE(absl::HexStringToBytes(kDamaged, &damaged));
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor out,
                       OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(out);
  EXPECT_THAT(writer.Add(0, 0, bedrock::BlobOf(Begin()), whole),
              absl_testing::IsOk());
  EXPECT_THAT(writer.Add(0, 0, std::vector<uint8_t>(kPacket), damaged),
              absl_testing::IsOk());
  // No time before each packet, and the video is in stream kVideo.
  EXPECT_THAT(writer.Finish(std::string("\0\x91\x20", 3)),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> record, BorrowFile(out));
  ASSERT_OK_AND_ASSIGN(std::string record_text, ReadAll(*record));
  Parts parts = {.is_transport = true,
                 .video = std::string(16 * 184 - 14, 'v'),
                 .rest = "",
                 .record = record_text};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> file, Open(parts));
  EXPECT_THAT(ReadText(*file, 0, 16 * kPacket), IsOkAndHolds(Begin()));
  EXPECT_THAT(ReadText(*file, 16 * kPacket, kPacket),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("damaged record")));
}

TEST(TransportPackTest, OtherInputsAreRefused) {
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(Begin()));
  std::unique_ptr<const Function> function = TransportStreamFunction();
  EXPECT_THAT(OpenOwning(*function, "x",
                         Own(InMemory(parts.video), InMemory(parts.rest),
                             InMemory(parts.record))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, "", Own(InMemory(parts.video))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, "", {}), Not(absl_testing::IsOk()));
}

}  // namespace
}  // namespace refold

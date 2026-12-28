// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/program_stream_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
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
using ::testing::Eq;
using ::testing::Lt;
using ::testing::Not;
using ::testing::SizeIs;

constexpr uint8_t kVideo = 0xE0;
constexpr uint8_t kSound = 0xBD;
constexpr uint8_t kPadding = 0xBE;

struct Parts {
  bool is_program = false;
  std::string video;
  std::string rest;
  std::string record;
};

absl::StatusOr<Parts> TakeApart(std::string_view file,
                                size_t usual_chunk = 1000) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor video,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  Parts parts;
  ASSIGN_OR_RETURN(parts.is_program, WriteProgramStreamParts(
                                         {.usual_chunk = usual_chunk},
                                         *InMemory(file), video, rest, record));
  if (!parts.is_program) return parts;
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
      ProgramStreamFunction(), "",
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

// The header of a pack at a time that counts 27,000,000 a second, with `more`
// bytes to fill it.
std::string Pack(uint64_t time, uint8_t more = 0) {
  uint64_t base = time / 300;
  uint64_t bits = 0x4400'0400'0401 | (base >> 30 & 7) << 43 |
                  (base >> 15 & 0x7FFF) << 27 | (base & 0x7FFF) << 11 |
                  time % 300 << 1;
  std::string pack("\0\0\1\xBA", 4);
  for (uint32_t i = 6; i > 0; --i) {
    pack.push_back(static_cast<char>(bits >> (8 * (i - 1))));
  }
  pack += std::string("\x01\x89\xC3", 3);
  pack.push_back(static_cast<char>(0xF8 | more));
  pack.append(more, '\xFF');
  return pack;
}
// One of the older standard.
std::string OldPack() {
  return std::string("\0\0\1\xBA\x21\0\1\0\1\x80\1\1", 12);
}

// All of `bytes` behind the length.
std::string Packet(uint8_t id, std::string_view bytes) {
  std::string packet("\0\0\1", 3);
  packet.push_back(static_cast<char>(id));
  packet.push_back(static_cast<char>(bytes.size() >> 8));
  packet.push_back(static_cast<char>(bytes.size()));
  packet += bytes;
  return packet;
}
// The end of a header with `more` bytes in its field for more.
std::string Header(uint8_t more) {
  std::string header = "\x81\x80";
  header.push_back(static_cast<char>(more));
  header.append(more, 'p');
  return header;
}

constexpr uint64_t kStep = 45'000;

// Eight packets of video, each in a pack of its own.
std::string Begin() {
  std::string begin;
  for (uint64_t i = 0; i < 8; ++i) {
    begin +=
        Pack(i * kStep) + Packet(kVideo, Header(5) + std::string(100, 'v'));
  }
  return begin;
}

void ExpectSame(const std::string &file) {
  // Many chunks, and one.
  for (size_t usual_chunk : {1U, 1000U, 1U << 20}) {
    ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file, usual_chunk));
    ASSERT_TRUE(parts.is_program);
    ASSERT_OK_AND_ASSIGN(std::string again, PutTogether(parts));
    EXPECT_TRUE(again == file);
  }
}

// The newer standard as on a DVD, and the older one.
TEST(ProgramStreamPackTest, RealOnesComeBack) {
  ASSERT_OK_AND_ASSIGN(std::string alone, Video("high.264"));
  for (std::string_view name : {"high.vob", "high.mpg"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string file, Video(name));
    ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file, 1 << 20));
    ASSERT_TRUE(parts.is_program);
    EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
    size_t headers = file.size() - parts.video.size() - parts.rest.size();
    EXPECT_THAT(parts.record, SizeIs(Lt(headers / 2)));
    // The bytes of the video are in one piece.
    std::vector<uint8_t> video(parts.video.begin(), parts.video.end());
    std::vector<uint8_t> before(alone.begin(), alone.end());
    for (std::span<const uint8_t> unit : UnitsOf(before)) {
      EXPECT_FALSE(std::ranges::search(video, unit).empty());
    }
  }
}

TEST(ProgramStreamPackTest, AnyPartCanBeReadAlone) {
  ASSERT_OK_AND_ASSIGN(std::string file, Video("high.vob"));
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file, 3000));
  for (size_t offset = 0; offset < file.size(); offset += 5003) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(parts));
    size_t size = std::min<size_t>(file.size() - offset, 7000);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(file.substr(offset, size)));
  }
}

class CountedBytes final : public Bytes {
 public:
  CountedBytes(std::string bytes, uint64_t &read)
      : bytes_(InMemory(std::move(bytes))), read_(read) {}

  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    read_ += out.size();
    return bytes_->ReadAt(offset, out);
  }

 private:
  std::unique_ptr<const Bytes> bytes_;
  uint64_t &read_;
};

// The video may be slow to make, so a read asks for little more of it than
// one of its chunks has (H264PackOptions).
TEST(ProgramStreamPackTest, AReadAsksForLittleOfTheVideo) {
  std::string file;
  for (uint64_t i = 0; i < 1000; ++i) {
    file +=
        Pack(i * kStep) + Packet(kVideo, Header(0) + std::string(2000, 'v'));
  }
  ASSERT_OK_AND_ASSIGN(Parts parts,
                       TakeApart(file, ProgramStreamPackOptions{}.usual_chunk));
  uint64_t read = 0;
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> opened,
      OpenOwning(ProgramStreamFunction(), "",
                 Own(std::make_unique<CountedBytes>(parts.video, read),
                     InMemory(parts.rest), InMemory(parts.record))));
  EXPECT_THAT(ReadText(*opened, file.size() / 2, 100),
              IsOkAndHolds(file.substr(file.size() / 2, 100)));
  EXPECT_THAT(read, Lt(300'000U));
}

TEST(ProgramStreamPackTest, HeadersAreInNoOtherPart) {
  // As on a disc of the PSP, which has 2,048 bytes of its own before it.
  std::string first(2048, 'f');
  std::string file =
      first + Begin() + Pack(9 * kStep) + Packet(kSound, Header(7) + "sound") +
      Packet(kPadding, std::string(50, '\xFF')) + Packet(0xBB, "system");
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  ASSERT_TRUE(parts.is_program);
  EXPECT_THAT(parts.video, Eq(std::string(800, 'v')));
  EXPECT_THAT(parts.rest, Eq(first + "sound"));
  EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
}

TEST(ProgramStreamPackTest, OldHeadersAreInNoOtherPart) {
  for (const std::string &header : {
           std::string("\x0F"),
           std::string("\x21pppp"),
           std::string("\x31ppppppppp"),
           std::string("\x60s\x21pppp"),
           std::string(16, '\xFF') + "\x60s\x31ppppppppp",
       }) {
    SCOPED_TRACE(testing::PrintToString(header));
    std::string file;
    for (size_t i = 0; i < 8; ++i) {
      file += OldPack() + Packet(kVideo, header + "video");
    }
    ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
    ASSERT_TRUE(parts.is_program);
    EXPECT_THAT(parts.video, SizeIs(8 * 5));
    EXPECT_THAT(parts.rest, Eq(""));
    EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
  }
}

TEST(ProgramStreamPackTest, TheLargestVideoIsTaken) {
  std::string file = Begin();
  for (size_t i = 0; i < 4; ++i) {
    file += Packet(kVideo + 1, Header(0) + std::string(300, 'w'));
  }
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
  EXPECT_THAT(parts.video, Eq(std::string(1200, 'w')));
  EXPECT_THAT(parts.rest, Eq(std::string(800, 'v')));
  EXPECT_THAT(PutTogether(parts), IsOkAndHolds(file));
}

TEST(ProgramStreamPackTest, PacketsAtTheirLimitsComeBack) {
  std::vector<std::string> packets = {
      Pack(0, 7),
      OldPack(),
      // A pack of neither standard, and one that says to be of the newer one
      // but lacks a bit that has to be 1.
      std::string("\0\0\1\xBA\xF1", 5) + std::string(20, 'x'),
      std::string("\0\0\1\xBA\x40", 5) + std::string(20, '\0'),
      Packet(kPadding, ""),
      Packet(0xBB, ""),
      // As long as a header that is kept may be, and a byte more.
      Packet(0xBB, std::string(258, 's')),
      Packet(0xBB, std::string(259, 's')),
      Packet(0xBF, std::string(980, 'n')),
      // The end of a stream, which has no length.
      std::string("\0\0\1\xB9", 4),
      // Headers that fill the packet, or would be longer.
      Packet(kVideo, Header(255)),
      Packet(kVideo, Header(200).substr(0, 100)),
      Packet(kVideo, Header(0).substr(0, 1)),
      Packet(kVideo, Header(0).substr(0, 2)),
      Packet(kVideo, std::string(5, '\xFF')),
      Packet(kVideo, std::string(16, '\xFF')),
      Packet(kVideo, std::string(17, '\xFF')),
      Packet(kVideo, std::string(40, '\xFF')),
      Packet(kVideo, "\x60"),
      Packet(kVideo, "\x60s"),
      Packet(kVideo, "\x60s\x31pp"),
      Packet(kVideo, "\x21p"),
      // The longest.
      Packet(kVideo, Header(5) + std::string(0xFFFF - 8, 'v')),
      Packet(kSound, Header(5) + std::string(0xFFFF - 8, '\xFF')),
      // Nothing but 0xFF, and all but one byte.
      Packet(kVideo, Header(5) + std::string(9, '\xFF')),
      Packet(kPadding, std::string(9, '\xFF') + "x"),
  };
  for (size_t i = 0; i < packets.size(); ++i) {
    SCOPED_TRACE(i);
    ExpectSame(Begin() + packets[i] + Begin());
    ExpectSame(Begin() + packets[i]);
    ExpectSame(Begin() + packets[i].substr(0, packets[i].size() - 1));
  }
}

TEST(ProgramStreamPackTest, WhatIsNoPacketComesBack) {
  std::string begin = Begin();
  for (size_t size : {1U, 3U, 4U, 5U, 13U, 14U, 20U, 500U}) {
    SCOPED_TRACE(size);
    ExpectSame(begin + std::string(size, '\0'));
    ExpectSame(begin + std::string(size, '\0') + begin);
    // One that ends early, and one that begins late.
    ExpectSame(begin + begin.substr(0, size) + begin);
    ExpectSame(begin + begin.substr(size) + begin);
  }
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(begin + "others" + begin));
  EXPECT_THAT(parts.rest, Eq("others"));
  EXPECT_THAT(parts.video, SizeIs(1600));
}

TEST(ProgramStreamPackTest, AnyTimesComeBack) {
  constexpr uint64_t kEnd = (uint64_t{1} << 33) * 300;
  std::mt19937_64 random(1);
  // Steps of one size, of two, of any, and to any time.
  for (uint64_t range : {uint64_t{1}, uint64_t{2}, uint64_t{1} << 34, kEnd}) {
    std::string file;
    uint64_t time = kEnd - 300 * kStep;
    for (size_t i = 0; i < 400; ++i) {
      time = (time + kStep + random() % range * 1000) % kEnd;
      file += Pack(time) + Packet(kVideo, Header(0) + "video");
    }
    ExpectSame(file);
  }
}

TEST(ProgramStreamPackTest, TimesThatGoOnEvenlyTakeNoRoom) {
  std::string even;
  std::string uneven;
  std::mt19937 random(1);
  for (uint64_t i = 0; i < 1000; ++i) {
    // The hour of a film, which is far from 0.
    uint64_t time = 3600 * uint64_t{27'000'000} + i * kStep;
    std::string packet = Packet(kVideo, Header(0) + "video");
    even += Pack(time) + packet;
    uneven += Pack(time + random() % 1000) + packet;
  }
  ASSERT_OK_AND_ASSIGN(Parts one, TakeApart(even, 1 << 20));
  EXPECT_THAT(one.record, SizeIs(Lt(200U)));
  ASSERT_OK_AND_ASSIGN(Parts other, TakeApart(uneven, 1 << 20));
  EXPECT_THAT(other.record, SizeIs(Lt(2500U)));
}

TEST(ProgramStreamPackTest, AnyBytesInPacketsComeBack) {
  std::mt19937 random(2);
  for (size_t round = 0; round < 40; ++round) {
    std::string file = Begin();
    for (size_t i = 0; i < 100; ++i) {
      std::string bytes;
      size_t size = random() % 40;
      for (size_t j = 0; j < size; ++j) {
        bytes.push_back(static_cast<char>(random()));
      }
      if (random() % 4 == 0) {
        file += std::string("\0\0\1\xBA", 4) + bytes;
      } else {
        auto id = static_cast<uint8_t>(0xB8 + random() % 0x48);
        file += Packet(random() % 2 == 0 ? kVideo : id, bytes);
      }
    }
    ExpectSame(file);
  }
}

TEST(ProgramStreamPackTest, OtherFilesAreRefused) {
  std::string no_video;
  std::string late(5000, 'x');
  for (uint64_t i = 0; i < 16; ++i) {
    no_video += Pack(i * kStep) + Packet(kSound, Header(0) + "sound");
  }
  for (const std::string &file :
       {std::string(), std::string("x"), std::string(10000, 'x'),
        Begin().substr(0, 100), Pack(0) + std::string(10000, 'x'), no_video,
        late + Begin()}) {
    ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(file));
    EXPECT_FALSE(parts.is_program);
  }
}

TEST(ProgramStreamPackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::string file =
      Begin() + Packet(kSound, Header(3) + std::string(50, 's')) + "others";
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

TEST(ProgramStreamPackTest, OtherInputsAreRefused) {
  ASSERT_OK_AND_ASSIGN(Parts parts, TakeApart(Begin()));
  std::unique_ptr<const Function> function = ProgramStreamFunction();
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

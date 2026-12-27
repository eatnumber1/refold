// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/video_pack.h"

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

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_pack.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/h264_random_elements.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::Lt;

constexpr uint64_t kSlices = 30;

absl::StatusOr<std::string> ReadVideo(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> video, ReadTestVideo(name));
  return std::string(video.begin(), video.end());
}

std::string RandomBytes(size_t size, std::mt19937 &random) {
  std::string bytes(size, '\0');
  for (char &byte : bytes) byte = static_cast<char>(random());
  return bytes;
}

struct Found {
  uint64_t slices = 0;
  uint64_t wasted = 0;
};

// What a record of `file` has, after the file came back from it.
absl::StatusOr<Found> Find(std::string_view file,
                           const VideoPackOptions &options) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  H264PackWriter writer({.usual_chunk = 10'000}, rest, record);
  Found found;
  ASSIGN_OR_RETURN(found.wasted, PackVideo(*InMemory(file), options, writer));
  ASSIGN_OR_RETURN(H264PackWriter::Written written, writer.Finish());
  std::vector<std::shared_ptr<const Bytes>> inputs;
  for (const bedrock::FileDescriptor *input : {&rest, &record}) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> borrowed, BorrowFile(*input));
    ASSIGN_OR_RETURN(std::string bytes, ReadAll(*borrowed));
    inputs.push_back(InMemory(bytes));
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed,
                   H264PackFunction()->Open("", inputs));
  ASSIGN_OR_RETURN(std::string rebuilt, ReadAll(*packed));
  EXPECT_TRUE(rebuilt == file);
  found.slices = written.slices;
  return found;
}

absl::StatusOr<uint64_t> SlicesFound(std::string_view file) {
  ASSIGN_OR_RETURN(Found found, Find(file, {}));
  return found.slices;
}

TEST(VideoPackTest, FindsEachSliceInEachContainer) {
  for (std::string_view name : {"high.264", "high.mkv", "high.flv"}) {
    ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo(name));
    EXPECT_THAT(SlicesFound(file), IsOkAndHolds(kSlices)) << name;
    EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(true)) << name;
  }
}

// Sound looks like the start of a unit in many places, most of them with a
// length that a slice of a large file could have. Random bytes stand in for it:
// no other kind of data has as many.
TEST(VideoPackTest, FindsSlicesBehindALotOfSound) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("high.flv"));
  std::mt19937 random(1);
  std::string sound = RandomBytes(3'000'000, random);
  // The sets are before the first frame.
  EXPECT_THAT(SlicesFound(file.substr(0, 1'000) + sound + file),
              IsOkAndHolds(kSlices));
}

// As in an MP4 file that has its header at the end.
TEST(VideoPackTest, FindsSlicesBeforeTheirSets) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("high.flv"));
  size_t half = file.size() / 2;
  // One slice is cut in two.
  EXPECT_THAT(SlicesFound(file.substr(half) + file.substr(0, half)),
              IsOkAndHolds(kSlices - 1));
}

TEST(VideoPackTest, FindsWhatDamageLeaves) {
  std::mt19937 random(1);
  for (std::string_view name : {"high.264", "high.mkv", "high.flv"}) {
    ASSERT_OK_AND_ASSIGN(const std::string file, ReadVideo(name));
    for (int i = 0; i < 20; ++i) {
      std::string damaged = file;
      // Behind the sets.
      size_t at = file.size() / 4 + random() % (file.size() / 2);
      damaged.replace(at, random() % 50, std::string(random() % 50, 'x'));
      EXPECT_THAT(SlicesFound(damaged),
                  IsOkAndHolds(AllOf(Ge(kSlices - 3), Lt(kSlices + 1))));
    }
  }
}

std::string UnitWithLength(std::span<const uint8_t> unit, size_t length_bytes) {
  std::string bytes;
  for (size_t i = length_bytes; i > 0; --i) {
    bytes += static_cast<char>(unit.size() >> (8 * (i - 1)));
  }
  bytes.append(unit.begin(), unit.end());
  return bytes;
}

// Matroska can leave out the first byte of all frames, if it is always the
// same. x264 does not make such files, so this one is made here.
TEST(VideoPackTest, FindsLengthsWithoutTheirFirstByte) {
  ASSERT_OK_AND_ASSIGN(std::string flv, ReadVideo("high.flv"));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  std::string file = flv.substr(0, 1000);
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    file += "frame" + UnitWithLength(unit, 3);
  }
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(Ge(kSlices)));
}

// The sets may change among the units, with those of the header only first.
TEST(VideoPackTest, TakesSetsAmongTheUnits) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("high.flv"));
  uint64_t slices = kSlices;
  for (std::string_view name : {"temporal", "slices", "high"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    file += "sound";
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      uint32_t type = unit[0] & 31U;
      if (type == 1 || type == 5) ++slices;
      file += UnitWithLength(unit, 4);
    }
  }
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(slices));
}

// A decoder configuration record with the sets of a stream (ISO/IEC 14496-15,
// 5.3.3.1).
std::string ConfigurationOf(std::span<const uint8_t> stream) {
  std::string sequence;
  std::string picture;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    uint32_t type = unit[0] & 31U;
    if (type == 7) sequence = UnitWithLength(unit, 2);
    if (type == 8) picture = UnitWithLength(unit, 2);
  }
  return absl::StrCat("\1", sequence.substr(3, 3), "\xFF\xE1", sequence, "\1",
                      picture);
}

// Those of the slices, with their lengths.
absl::StatusOr<std::vector<std::string>> SliceUnits(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> stream, ReadTestVideo(name));
  std::vector<std::string> slices;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    uint32_t type = unit[0] & 31U;
    if (type == 1 || type == 5) slices.push_back(UnitWithLength(unit, 4));
  }
  return slices;
}

// Encoders give the sets of each track the same ids.
TEST(VideoPackTest, FindsTheSlicesOfTwoTracks) {
  std::string file = "header";
  std::vector<std::vector<std::string>> tracks;
  for (std::string_view name : {"high", "intra"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    file += ConfigurationOf(stream);
    ASSERT_OK_AND_ASSIGN(tracks.emplace_back(), SliceUnits(name));
  }
  uint64_t slices = 0;
  for (size_t i = 0; i < 20; ++i) {
    for (const std::vector<std::string> &track : tracks) {
      if (i >= track.size()) continue;
      absl::StrAppend(&file, "sound", track[i]);
      ++slices;
    }
  }
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(slices));
}

// The sets among the units of one track must not hide those of another.
TEST(VideoPackTest, NewSetsLeaveTheOldOnes) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> high, ReadTestVideo("high"));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> other, ReadTestVideo("intra"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices, SliceUnits("high"));
  std::string file = ConfigurationOf(high) + slices[0] + "sound";
  uint64_t count = 1;
  for (std::span<const uint8_t> unit : UnitsOf(other)) {
    uint32_t type = unit[0] & 31U;
    if (type == 1 || type == 5) ++count;
    file += UnitWithLength(unit, 4);
  }
  for (size_t i = 1; i < slices.size(); ++i) {
    absl::StrAppend(&file, "sound", slices[i]);
    ++count;
  }
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(count));
}

// They begin like `slice`, with the length of a longer one.
std::string FalseStarts(std::string_view slice, int count,
                        std::mt19937 &random) {
  std::string all;
  for (int i = 0; i < count; ++i) {
    absl::StrAppend(&all, std::string_view("\0\0\x10\0", 4),
                    slice.substr(4, 100), RandomBytes(10, random));
  }
  return all;
}

// Once much was read in vain, only slices that go on from the last one are
// looked at. If one is missing, those behind it must be found again soon.
TEST(VideoPackTest, FindsWhatComesAfterAMissingSlice) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("ten_bits"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices, SliceUnits("ten_bits"));
  std::mt19937 random(1);
  // The first frame may always come again, so all of these are looked at.
  std::string file =
      ConfigurationOf(stream) + FalseStarts(slices[0], 1'000, random);
  constexpr size_t kMissing = 10;
  for (size_t i = 0; i < slices.size(); ++i) {
    if (i >= 3 && i < 3 + kMissing) continue;
    absl::StrAppend(&file, slices[i], FalseStarts(slices[0], 100, random));
  }
  ASSERT_OK_AND_ASSIGN(Found found,
                       Find(file, {.most_waste = 1000, .free_waste = 0}));
  EXPECT_THAT(found.slices, Ge(slices.size() - kMissing - 5));
}

TEST(VideoPackTest, ReadsOnlySoMuchInVain) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices, SliceUnits("high"));
  // Each seems to go on as a slice does for some time.
  std::string file = ConfigurationOf(stream);
  std::string begin = slices[0].substr(0, 400);
  std::mt19937 random(1);
  for (int i = 0; i < 500; ++i) {
    absl::StrAppend(&file, begin, RandomBytes(10, random));
  }
  ASSERT_OK_AND_ASSIGN(Found much, Find(file, {.most_waste = 1000}));
  ASSERT_OK_AND_ASSIGN(Found little,
                       Find(file, {.most_waste = 0, .free_waste = 10'000}));
  EXPECT_THAT(little.wasted, AllOf(Ge(10'000U), Lt(much.wasted / 2)));
}

TEST(VideoPackTest, ReadsLittleOfWhatIsNotNext) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("main"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices, SliceUnits("main"));
  std::mt19937 random(1);
  // One that cannot come yet.
  const std::string &later =
      *std::max_element(slices.begin() + 10, slices.end(),
                        [](const std::string &one, const std::string &other) {
                          return one.size() < other.size();
                        });
  std::string file = ConfigurationOf(stream) + FalseStarts(later, 400, random);
  ASSERT_OK_AND_ASSIGN(Found any, Find(file, {}));
  ASSERT_OK_AND_ASSIGN(Found next, Find(file, {.free_waste = 0}));
  // From about one byte for each byte of the file on, only the next will do.
  EXPECT_THAT(any.wasted, Gt(file.size() * 3 / 2));
  EXPECT_THAT(next.wasted, Lt(file.size() + 600));
}

TEST(VideoPackTest, LongUnitsAreNotLookedAt) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("high.264"));
  ASSERT_OK_AND_ASSIGN(Found found, Find(file, {.most_unit = 1000}));
  EXPECT_THAT(found.slices, AllOf(Ge(1U), Lt(kSlices)));
}

// The length of a first box in MP4 may look like a start code.
TEST(VideoPackTest, KnowsAStreamFromABox) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("high.flv"));
  file = absl::StrCat(std::string("\0\0\1\x2C"
                                  "ftyp",
                                  8),
                      std::string(292, 'a'), file);
  EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(true));
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(kSlices));
}

TEST(VideoPackTest, AStreamMayBeginWithOtherThings) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("high.264"));
  // Zeros, and a long unit of type 6.
  file = absl::StrCat(std::string(10, '\0'), "\1\6", std::string(5'000, 'a'),
                      std::string(1, '\0'), file);
  EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(true));
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(kSlices));
}

// Of the sets that two streams have, a third may have one of each. No encoder
// at hand changes them so, so these units are made here.
TEST(VideoPackTest, SetsMayBeCombinedAnew) {
  std::mt19937 random(1);
  auto unit = [](uint8_t first, std::span<const uint8_t> payload) {
    std::vector<uint8_t> bytes = EscapeNal(payload);
    bytes.insert(bytes.begin(), first);
    return bytes;
  };
  std::string file;
  // The bits of a frame's number, and whether there are 8x8 transforms.
  for (auto [bits, has_8x8] :
       {std::pair(4U, false), std::pair(16U, true), std::pair(4U, true)}) {
    H264ParameterSets::Slice slice;
    slice.sequence.width = 4;
    slice.sequence.height = 4;
    slice.sequence.frame_number_bits = bits;
    slice.parameters.has_cabac = true;
    slice.parameters.has_8x8 = has_8x8;
    std::vector<uint8_t> sequence = unit(0x67, SequencePayload(slice.sequence));
    std::vector<uint8_t> picture =
        unit(0x68, ParametersPayload(slice.parameters));
    if (file.empty()) {
      std::vector<uint8_t> stream;
      for (const std::vector<uint8_t> &set : {sequence, picture}) {
        stream.insert(stream.end(), {0, 0, 0, 1});
        stream.insert(stream.end(), set.begin(), set.end());
      }
      file = ConfigurationOf(stream);
    }
    file += UnitWithLength(sequence, 4) + UnitWithLength(picture, 4);
    std::vector<uint8_t> payload = SliceHeader(slice, {}).Aligned();
    H264RandomElements in(slice, 16, /*are_wild=*/false, random);
    H264BitsOut out_bits(payload);
    H264Syntax out(out_bits, slice.header);
    ASSERT_TRUE(H264Walk(slice, in, out).Run());
    file += UnitWithLength(unit(0x21, payload), 4);
  }
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(3));
}

// Numbers in any binary file may look like a configuration without sets.
TEST(VideoPackTest, AConfigurationHasSets) {
  std::mt19937 random(1);
  std::string file =
      std::string("\1\0\0\0\0\0\0\0\7\0\0\0", 12) + RandomBytes(1'000, random);
  EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(false));
}

// To look at headers takes time too.
TEST(VideoPackTest, ReadsOnlySoManyHeaders) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  // Everywhere a unit of 65793 bytes seems to begin, and none has a header.
  std::string file = ConfigurationOf(stream) + std::string(200'000, '\1');
  ASSERT_OK_AND_ASSIGN(Found much, Find(file, {}));
  EXPECT_THAT(much.wasted, Gt(file.size()));
  ASSERT_OK_AND_ASSIGN(Found little,
                       Find(file, {.most_waste = 0, .free_waste = 10'000}));
  EXPECT_THAT(little.wasted, Lt(10'100U));
}

TEST(VideoPackTest, OtherFilesHaveNone) {
  std::mt19937 random(1);
  std::string noise(300'000, '\0');
  for (char &byte : noise) byte = static_cast<char>(random());
  for (const std::string &file :
       {std::string(), std::string("abc"), std::string(5'000, '\0'),
        std::string(5'000, '\1'), noise, std::string("\0\0\0\1", 4) + noise}) {
    EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(false));
    EXPECT_THAT(SlicesFound(file), IsOkAndHolds(0));
  }
}

}  // namespace
}  // namespace refold

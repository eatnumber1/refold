// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/video_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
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
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_pack.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/h265_headers.h"
#include "refold/h265_pack.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/h264_random_elements.h"
#include "refold/testonly/own.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Eq;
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
template <class Writer = H264PackWriter>
absl::StatusOr<Found> Find(std::string_view file,
                           const VideoPackOptions &options) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  Writer writer({.usual_chunk = 10'000}, rest, record);
  Found found;
  ASSIGN_OR_RETURN(found.wasted, PackVideo(*InMemory(file), options, writer));
  ASSIGN_OR_RETURN(typename Writer::Written written, writer.Finish());
  std::vector<std::unique_ptr<const Bytes>> inputs;
  for (const bedrock::FileDescriptor *input : {&rest, &record}) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> borrowed, BorrowFile(*input));
    ASSIGN_OR_RETURN(std::string bytes, ReadAll(*borrowed));
    inputs.push_back(InMemory(bytes));
  }
  std::unique_ptr<const Function> function =
      std::is_same_v<Writer, H264PackWriter> ? H264FastPackFunction()
                                             : H265FastPackFunction();
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed,
                   OpenOwning(*function, "", std::move(inputs)));
  ASSIGN_OR_RETURN(std::string rebuilt, ReadAll(*packed));
  EXPECT_TRUE(rebuilt == file);
  found.slices = written.slices;
  return found;
}

absl::StatusOr<uint64_t> SlicesFound(std::string_view file) {
  ASSIGN_OR_RETURN(Found found, Find(file, {}));
  return found.slices;
}

absl::StatusOr<uint64_t> H265SlicesFound(std::string_view file) {
  ASSIGN_OR_RETURN(Found found, Find<H265PackWriter>(file, {}));
  return found.slices;
}

TEST(VideoPackTest, FindsEachSliceInEachContainer) {
  for (std::string_view name : {"high.264", "high.mkv", "high.flv"}) {
    ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo(name));
    EXPECT_THAT(SlicesFound(file), IsOkAndHolds(kSlices)) << name;
    EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(true)) << name;
    EXPECT_THAT(HasH265(*InMemory(file)), IsOkAndHolds(false)) << name;
  }
  // The header of the MP4 file is at its end.
  for (std::string_view name :
       {"h265_usual.265", "h265_usual.mkv", "h265_usual.mp4"}) {
    ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo(name));
    EXPECT_THAT(H265SlicesFound(file), IsOkAndHolds(kSlices)) << name;
    EXPECT_THAT(HasH265(*InMemory(file)), IsOkAndHolds(true)) << name;
    EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(false)) << name;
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

// With so many zeros behind it.
std::string UnitWithLength(std::span<const uint8_t> unit, size_t length_bytes,
                           size_t padding = 0) {
  std::string bytes;
  for (size_t i = length_bytes; i > 0; --i) {
    bytes += static_cast<char>((unit.size() + padding) >> (8 * (i - 1)));
  }
  bytes.append(unit.begin(), unit.end());
  bytes.append(padding, '\0');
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
std::string ConfigurationOf(std::span<const uint8_t> stream,
                            size_t padding = 0) {
  std::string sequence;
  std::string picture;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    uint32_t type = unit[0] & 31U;
    if (type == 7) sequence = UnitWithLength(unit, 2, padding);
    if (type == 8) picture = UnitWithLength(unit, 2, padding);
  }
  return absl::StrCat("\1", sequence.substr(3, 3), "\xFF\xE1", sequence, "\1",
                      picture);
}

// Where such a record names the level, behind the profile and its flags.
constexpr size_t kLevelInRecord = 3;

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

// Some encoders fill them up with zeros. nal_padding_proof.cc proves what is
// taken off; that the sets are found then hangs on the reading of a whole file,
// which is too much for crux-llvm.
TEST(VideoPackTest, TakesSetsWithZerosBehindThem) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  std::string file = ConfigurationOf(stream, /*padding=*/64);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices, SliceUnits("high"));
  for (const std::string &slice : slices) file += slice;
  EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(true));
  EXPECT_THAT(SlicesFound(file), IsOkAndHolds(slices.size()));
}

// Some programs write other flags or another level into the record than the
// sequence set has.
// No proof, and none tried: whether the slices are found then hangs on the
// reading of a whole file, as in TakesSetsWithZerosBehindThem.
TEST(VideoPackTest, ARecordMayNameAnotherProfile) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("cavlc"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices, SliceUnits("cavlc"));
  std::string usual = ConfigurationOf(stream);
  for (size_t at = 1; at <= kLevelInRecord; ++at) {
    std::string file = usual;
    file[at] = static_cast<char>(file[at] ^ '\x15');
    for (const std::string &slice : slices) file += slice;
    EXPECT_THAT(HasH264(*InMemory(file)), IsOkAndHolds(true));
    EXPECT_THAT(SlicesFound(file), IsOkAndHolds(slices.size()));
  }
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

  // A sequence set without a picture set is enough only if the record names its
  // profile and level.
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  std::string record = ConfigurationOf(stream);
  // It begins behind two bytes that say how long it is.
  constexpr size_t kSequence = 8;
  record.resize(kSequence + static_cast<uint8_t>(record[kSequence - 1]));
  record += '\0';
  EXPECT_THAT(HasH264(*InMemory(record)), IsOkAndHolds(true));
  ++record[kLevelInRecord];
  EXPECT_THAT(HasH264(*InMemory(record)), IsOkAndHolds(false));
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

// A few bits of CAVLC skip a whole picture, and it takes time to see that no
// slice ends there.
TEST(VideoPackTest, ReadsOnlySoManyLargePictures) {
  H264ParameterSets::Slice slice;
  slice.sequence.width = 256;
  slice.sequence.height = 144;
  slice.header.type = H264SliceType::kP;
  slice.header.references = {1, 0};
  auto unit = [](uint8_t first, std::span<const uint8_t> payload) {
    std::vector<uint8_t> bytes = EscapeNal(payload);
    bytes.insert(bytes.begin(), first);
    return bytes;
  };
  std::vector<uint8_t> stream;
  for (const std::vector<uint8_t> &set :
       {unit(0x67, SequencePayload(slice.sequence)),
        unit(0x68, ParametersPayload(slice.parameters))}) {
    stream.insert(stream.end(), {0, 0, 0, 1});
    stream.insert(stream.end(), set.begin(), set.end());
  }
  std::string file = ConfigurationOf(stream);
  std::vector<uint8_t> payload =
      SliceHeader(slice, {}).Unsigned(256 * 144).Bits(5, 3).Payload();
  // The first way to look at one is for those that seem to be long.
  std::string is_short = UnitWithLength(unit(0x21, payload), 4);
  std::string is_long = is_short + std::string(1'000, '\7');
  is_long.replace(0, 4, std::string_view("\0\0\4\0", 4));
  for (const std::string &one : {is_short, is_long}) {
    std::string all = file;
    for (int i = 0; i < 100; ++i) all += one;
    ASSERT_OK_AND_ASSIGN(Found found,
                         Find(all, {.most_waste = 0, .free_waste = 50'000}));
    EXPECT_THAT(found.slices, Eq(0U));
    EXPECT_THAT(found.wasted, AllOf(Ge(50'000U), Lt(75'000U)));
  }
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
    EXPECT_THAT(HasH265(*InMemory(file)), IsOkAndHolds(false));
    EXPECT_THAT(H265SlicesFound(file), IsOkAndHolds(0));
  }
}

uint32_t H265TypeOf(std::span<const uint8_t> unit) {
  return ReadH265UnitHeader(unit).value_or(H265UnitHeader()).type;
}

// A decoder configuration record with the sets of an H.265 stream (ISO/IEC
// 14496-15, 8.3.3.1), with those of the types `types` in this order.
std::string H265ConfigurationOf(std::span<const uint8_t> stream,
                                std::initializer_list<uint32_t> types,
                                size_t padding = 0) {
  std::string arrays;
  char profile = 1;
  for (uint32_t type : types) {
    std::string units;
    uint8_t count = 0;
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      if (H265TypeOf(unit) != type) continue;
      units += UnitWithLength(unit, 2, padding);
      ++count;
      if (type == kH265SequenceSet) profile = static_cast<char>(unit[3]);
    }
    absl::StrAppend(&arrays, std::string(1, static_cast<char>(0x80 | type)),
                    std::string(1, '\0'),
                    std::string(1, static_cast<char>(count)), units);
  }
  // The version, the profile, and what nobody here needs.
  return absl::StrCat("\1", std::string(1, profile), std::string(20, 'x'),
                      std::string(1, static_cast<char>(types.size())), arrays);
}

// Those of the slices of an H.265 stream, with their lengths.
absl::StatusOr<std::vector<std::string>> H265SliceUnits(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> stream, ReadTestVideo(name));
  std::vector<std::string> slices;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    if (H265TypeOf(unit) < 32) slices.push_back(UnitWithLength(unit, 4));
  }
  return slices;
}

TEST(VideoPackTest, ReadsConfigurationsOfH265) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                       ReadTestVideo("h265_usual.265"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slices,
                       H265SliceUnits("h265_usual.265"));
  auto found = [&](std::string_view configuration) {
    std::string file = absl::StrCat("header", configuration, "sound");
    for (const std::string &slice : slices) file += slice;
    absl::StatusOr<bool> has_any = HasH265(*InMemory(file));
    absl::StatusOr<uint64_t> count = H265SlicesFound(file);
    EXPECT_THAT(has_any, IsOk());
    EXPECT_THAT(count, IsOkAndHolds(*has_any ? kSlices : 0));
    return *has_any;
  };
  const std::string whole = H265ConfigurationOf(stream, {32, 33, 34});
  EXPECT_TRUE(found(whole));
  EXPECT_TRUE(found(H265ConfigurationOf(stream, {34, 33})));
  // Some encoders fill the sets up with zeros (TakesSetsWithZerosBehindThem).
  EXPECT_TRUE(found(H265ConfigurationOf(stream, {32, 33, 34}, /*padding=*/64)));
  // Without one of the sets there is nothing to read slices with.
  EXPECT_FALSE(found(H265ConfigurationOf(stream, {32, 33})));
  EXPECT_FALSE(found(H265ConfigurationOf(stream, {32, 34})));
  EXPECT_FALSE(found(H265ConfigurationOf(stream, {33, 39})));
  // More units than any file needs.
  for (size_t sets : {63U, 64U}) {
    std::string many = H265ConfigurationOf(stream, {33, 34});
    size_t picture = many.rfind(static_cast<char>(0x80 | 34));
    std::string set = many.substr(picture + 3);
    many[picture + 2] = static_cast<char>(sets);
    for (size_t i = 1; i < sets; ++i) many += set;
    EXPECT_EQ(found(many), sets == 63);
  }
  // Another profile than the set has (ARecordMayNameAnotherProfile).
  std::string other = whole;
  other[1] = 2;
  EXPECT_TRUE(found(other));
  // Another version, a profile that there is not, a unit of another type than
  // its array says, and one that is too long.
  for (auto [at, value] :
       {std::pair(0U, 2), std::pair(1U, 0x41), std::pair(23U, 39),
        std::pair(26U, 0x7F)}) {
    std::string wrong = whole;
    wrong[at] = static_cast<char>(value);
    EXPECT_FALSE(found(wrong)) << at << " " << value;
  }
  // One that is cut, at the end of the file.
  for (size_t size = 0; size < whole.size(); ++size) {
    EXPECT_THAT(HasH265(*InMemory(whole.substr(0, size))), IsOkAndHolds(false));
  }
  EXPECT_THAT(HasH265(*InMemory(whole)), IsOkAndHolds(true));
}

// One of these has segments that go on from those before them.
TEST(VideoPackTest, FindsTheH265SlicesOfTwoTracks) {
  std::string file = "header";
  std::vector<std::vector<std::string>> tracks;
  for (std::string_view name : {"h265_usual.265", "h265_tiles.265"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    file += H265ConfigurationOf(stream, {32, 33, 34});
    ASSERT_OK_AND_ASSIGN(tracks.emplace_back(), H265SliceUnits(name));
  }
  // Segments of one picture stand together.
  size_t pictures = 0;
  for (const std::string &slice : tracks[1]) {
    // Its first bit is set if it is the first of a picture.
    if ((slice[6] & '\x80') != 0) {
      absl::StrAppend(&file, "sound", tracks[0][pictures++]);
    }
    file += slice;
  }
  EXPECT_THAT(pictures, Gt(10U));
  uint64_t slices = pictures + tracks[1].size();
  EXPECT_THAT(H265SlicesFound(file), IsOkAndHolds(slices));
}

// The sets may change among the units, with those of the header only first.
TEST(VideoPackTest, TakesSetsOfH265AmongTheUnits) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadVideo("h265_usual.mkv"));
  uint64_t slices = kSlices;
  for (std::string_view name :
       {"h265_slow.265", "h265_wavefronts.265", "h265_usual.265"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    file += "sound";
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      if (H265TypeOf(unit) < 32) ++slices;
      file += UnitWithLength(unit, 4);
    }
  }
  EXPECT_THAT(H265SlicesFound(file), IsOkAndHolds(slices));
}

TEST(VideoPackTest, FindsWhatDamageLeavesOfH265) {
  std::mt19937 random(1);
  for (std::string_view name : {"h265_usual.265", "h265_usual.mkv"}) {
    ASSERT_OK_AND_ASSIGN(const std::string file, ReadVideo(name));
    for (int i = 0; i < 20; ++i) {
      std::string damaged = file;
      // Behind the sets.
      size_t at = file.size() / 4 + random() % (file.size() / 2);
      damaged.replace(at, random() % 50, std::string(random() % 50, 'x'));
      EXPECT_THAT(H265SlicesFound(damaged),
                  IsOkAndHolds(AllOf(Ge(kSlices - 3), Lt(kSlices + 1))));
    }
  }
}

}  // namespace
}  // namespace refold

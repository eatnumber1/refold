// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_find.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/real_tar.h"
#include "zlib.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The search reads the file in blocks of so many bytes.
constexpr size_t kBlock = size_t{1} << 20;
constexpr size_t kGzipHeader = 10;
constexpr size_t kGzipEnd = 8;
constexpr size_t kZlibHeader = 2;
constexpr size_t kZlibEnd = 4;
constexpr uint64_t kMostUnpacked = uint64_t{1} << 30;

// Lines that are like each other. It packs to about a fifth.
std::string Text(size_t lines, uint32_t seed = 1) {
  std::string text;
  for (size_t i = 0; i < lines; ++i) {
    seed = seed * 1'103'515'245 + 12'345;
    absl::StrAppend(&text, "line ", i, " has the number ", seed >> 8, "\n");
  }
  return text;
}

// As programs put it into their files, with the header of zlib.
std::string ZlibStream(std::string_view contents, int level = 6,
                       int window_bits = MAX_WBITS) {
  z_stream stream{};
  EXPECT_EQ(deflateInit2(&stream, level, Z_DEFLATED, window_bits, 8,
                         Z_DEFAULT_STRATEGY),
            Z_OK);
  std::string in(contents);
  std::string out(deflateBound(&stream, in.size()), '\0');
  stream.next_in = reinterpret_cast<Bytef *>(in.data());
  stream.avail_in = static_cast<uInt>(in.size());
  stream.next_out = reinterpret_cast<Bytef *>(out.data());
  stream.avail_out = static_cast<uInt>(out.size());
  EXPECT_EQ(deflate(&stream, Z_FINISH), Z_STREAM_END);
  out.resize(stream.total_out);
  EXPECT_EQ(deflateEnd(&stream), Z_OK);
  return out;
}

// The bytes of each stream that is found, all its stretches together.
absl::StatusOr<std::vector<std::string>> Find(std::string_view file) {
  ASSIGN_OR_RETURN(std::vector<FoundDeflate> found,
                   FindDeflate(*InMemory(file), kMostUnpacked));
  std::vector<std::string> streams;
  for (const FoundDeflate &one : found) {
    std::string &stream = streams.emplace_back();
    for (const DeflateStretch &stretch : one.stretches) {
      stream += file.substr(stretch.offset, stretch.size);
    }
  }
  return streams;
}

std::string InnerOf(std::string_view gzip) {
  return std::string(
      gzip.substr(kGzipHeader, gzip.size() - kGzipHeader - kGzipEnd));
}
std::string InnerOfZlib(std::string_view zlib) {
  return std::string(
      zlib.substr(kZlibHeader, zlib.size() - kZlibHeader - kZlibEnd));
}

TEST(DeflateFindTest, StreamsAreFoundWhereverTheyAre) {
  std::string gzip = Compressed(Text(300), "gzip");
  std::string zlib = ZlibStream(Text(200));
  std::string text = Text(20);
  for (size_t before :
       {size_t{0}, size_t{1}, kBlock - 11, kBlock - 1, kBlock}) {
    // These two bytes begin a stream only if one follows.
    std::string front;
    while (front.size() < before) front += "\x78\x9C";
    front.resize(before);
    EXPECT_THAT(Find(absl::StrCat(front, gzip, text, zlib, zlib, gzip)),
                IsOkAndHolds(ElementsAre(InnerOf(gzip), InnerOfZlib(zlib),
                                         InnerOfZlib(zlib), InnerOf(gzip))))
        << before;
  }
}

TEST(DeflateFindTest, SoAreThoseOfEachWindowAndLevel) {
  // zlib makes no stream with the smallest window that has its number.
  for (int window_bits = 9; window_bits <= MAX_WBITS; ++window_bits) {
    for (int level : {0, 1, 6, 9}) {
      std::string zlib = ZlibStream(Text(40), level, window_bits);
      EXPECT_THAT(Find(absl::StrCat("obj\n", zlib, "\nendobj")),
                  IsOkAndHolds(ElementsAre(InnerOfZlib(zlib))))
          << window_bits << " " << level;
    }
  }
}

TEST(DeflateFindTest, OfAGzipHeaderEachFieldIsPassed) {
  std::string gzip = Compressed(Text(300), "gzip");
  std::string rest = gzip.substr(kGzipHeader);
  // gzip itself writes only the name.
  std::string more("\x03\x00\x01\x02\x03", 5);
  std::string name("a.txt\0", 6);
  std::string comment("why\0", 4);
  std::string check = "cc";
  auto with = [&](char flags, std::string_view fields) {
    std::string header = gzip.substr(0, kGzipHeader);
    header[3] = flags;
    return absl::StrCat(header, fields, rest);
  };
  for (const std::string &file :
       {with(2, check), with(4, more), with(8, name), with(16, comment),
        with(31, absl::StrCat(more, name, comment, check))}) {
    EXPECT_THAT(Find(file), IsOkAndHolds(ElementsAre(InnerOf(gzip))));
  }
  // It isn't one, or it is cut in its header.
  EXPECT_THAT(Find(with(32, "")), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Find(with(8, std::string(5000, 'a'))), IsOkAndHolds(IsEmpty()));
  std::string whole = with(31, absl::StrCat(more, name, comment, check));
  for (size_t size = 0; size < whole.size() - rest.size() + 2; ++size) {
    EXPECT_THAT(Find(whole.substr(0, size)), IsOkAndHolds(IsEmpty())) << size;
  }
}

TEST(DeflateFindTest, APictureIsOneStreamInPieces) {
  ASSERT_OK_AND_ASSIGN(std::string png, bedrock::ReadFileToString(
                                            "refold/testonly/picture.png"));
  std::string file = absl::StrCat("icon", png, png);
  ASSERT_OK_AND_ASSIGN(std::vector<FoundDeflate> found,
                       FindDeflate(*InMemory(file), kMostUnpacked));
  ASSERT_EQ(found.size(), 2);
  EXPECT_GT(found[0].stretches.size(), 2);
  EXPECT_EQ(found[0].stretches.size(), found[1].stretches.size());
  // The pieces are one stream that zlib can read.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> streams, Find(file));
  std::string pixels(size_t{1} << 21, '\0');
  z_stream stream{};
  ASSERT_EQ(inflateInit2(&stream, -MAX_WBITS), Z_OK);
  stream.next_in = reinterpret_cast<Bytef *>(streams[0].data());
  stream.avail_in = static_cast<uInt>(streams[0].size());
  stream.next_out = reinterpret_cast<Bytef *>(pixels.data());
  stream.avail_out = static_cast<uInt>(pixels.size());
  EXPECT_EQ(inflate(&stream, Z_FINISH), Z_STREAM_END);
  EXPECT_EQ(stream.avail_in, 0);
  // Three bytes for each pixel, and one before each row.
  EXPECT_EQ(stream.total_out, (640 * 3 + 1) * 360);
  EXPECT_EQ(inflateEnd(&stream), Z_OK);
}

TEST(DeflateFindTest, ADamagedPictureIsNone) {
  ASSERT_OK_AND_ASSIGN(std::string png, bedrock::ReadFileToString(
                                            "refold/testonly/picture.png"));
  for (size_t size : {size_t{8}, size_t{20}, size_t{70}, png.size() / 2}) {
    EXPECT_THAT(Find(png.substr(0, size)), IsOkAndHolds(IsEmpty())) << size;
  }
  png[png.size() / 2] ^= 1;
  EXPECT_THAT(Find(png), IsOkAndHolds(IsEmpty()));
}

TEST(DeflateFindTest, ALongStreamThatIsCutOrDamagedIsFound) {
  std::string gzip = Compressed(Text(30'000), "gzip");
  ASSERT_GT(gzip.size(), 3 * 65'536);
  std::string cut = gzip.substr(0, 2 * 65'536);
  EXPECT_THAT(Find(cut), IsOkAndHolds(ElementsAre(cut.substr(kGzipHeader))));
  // Its checksum is wrong.
  std::string wrong = gzip;
  wrong[wrong.size() - kGzipEnd] ^= 1;
  EXPECT_THAT(Find(wrong), IsOkAndHolds(ElementsAre(InnerOf(gzip))));
}

TEST(DeflateFindTest, AShortOneNeedsItsChecksum) {
  for (std::string stream :
       {Compressed(Text(30), "gzip"), ZlibStream(Text(30))}) {
    EXPECT_THAT(Find(stream.substr(0, stream.size() - 9)),
                IsOkAndHolds(IsEmpty()));
    stream[stream.size() - 5] ^= 1;
    stream[stream.size() - 1] ^= 1;
    EXPECT_THAT(Find(stream), IsOkAndHolds(IsEmpty()));
  }
}

TEST(DeflateFindTest, OneThatUnpacksToMoreThanAllowedIsNone) {
  std::string text = Text(300);
  std::string zlib = ZlibStream(text);
  for (uint64_t most : {text.size() - 1, text.size()}) {
    ASSERT_OK_AND_ASSIGN(std::vector<FoundDeflate> found,
                         FindDeflate(*InMemory(zlib), most));
    EXPECT_EQ(found.size(), most == text.size() ? 1 : 0);
  }
}

// Many headers whose streams all go on in one that unpacks to 36 MB and then
// breaks: without a limit, hours for each MB of such a file.
TEST(DeflateFindTest, AFileMadeToBeSlowIsGivenUp) {
  constexpr size_t kUnits = 4'000;
  // NOLINTNEXTLINE(bugprone-string-constructor): it is meant to be long.
  std::string zeros = InnerOfZlib(ZlibStream(std::string(36'000'000, '\0'), 9));
  zeros.resize(zeros.size() - 100);
  zeros += std::string(100, '\xff');
  std::string file;
  for (size_t i = 0; i < kUnits; ++i) {
    size_t skipped = (kUnits - i - 1) * 7;
    auto low = static_cast<char>(skipped);
    auto high = static_cast<char>(skipped >> 8);
    file += std::string("\x78\x01\0", 3);
    file += {low, high, static_cast<char>(~low), static_cast<char>(~high)};
  }
  std::string stream = ZlibStream(Text(300));
  EXPECT_THAT(Find(absl::StrCat(stream, file, zeros)),
              IsOkAndHolds(ElementsAre(InnerOfZlib(stream))));
}

}  // namespace
}  // namespace refold

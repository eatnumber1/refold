// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_source.h"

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

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/types/span.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/test_archives.h"
#include "zlib.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// Gives the bytes in pieces of a few sizes, so that a symbol is often cut.
class PiecesSource : public ByteSource {
 public:
  explicit PiecesSource(std::string_view bytes)
      : bytes_(bedrock::BlobOf(bytes)) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    size_t count = std::min({out.size(), bytes_.size(), next_size_});
    std::ranges::copy(bytes_.first(count), out.begin());
    bytes_ = bytes_.subspan(count);
    next_size_ = next_size_ % 40 + 1;
    return count;
  }

 private:
  std::span<const uint8_t> bytes_;
  size_t next_size_ = 1;
};

// All that it makes, in reads of several lengths.
absl::StatusOr<std::string> ReadAll(ByteSource &source) {
  std::string all;
  std::vector<uint8_t> buffer(5000);
  while (true) {
    ASSIGN_OR_RETURN(
        size_t count,
        source.Read(std::span(buffer).first(1 + all.size() % buffer.size())));
    if (count == 0) return all;
    all.append(buffer.begin(), buffer.begin() + static_cast<ptrdiff_t>(count));
  }
}

absl::StatusOr<std::string> WithZlib(std::string_view packed) {
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source,
                   OpenWithZlib(std::make_unique<PiecesSource>(packed)));
  return ReadAll(*source);
}

absl::StatusOr<std::string> WithOwn(
    std::string_view packed, uint64_t size,
    std::span<CheckpointMeter> meters = {},
    DeflateFormat format = DeflateFormat::kDeflate) {
  DeflateSource source(format, size, std::make_unique<PiecesSource>(packed),
                       meters);
  return ReadAll(source);
}

// Text, code and noise, which have matches of all kinds, and none.
absl::StatusOr<std::string> TestData() {
  std::string data;
  for (std::string_view name : {"text.txt", "noise.bin", "code.bin"}) {
    ASSIGN_OR_RETURN(std::string file,
                     bedrock::ReadFileToString(TestFilePath(name)));
    data += file;
  }
  // The longest matches, at the shortest distance.
  return data + std::string(100'000, 'x');
}

struct Encoding {
  std::string_view name;
  int level;
  int strategy;
};

class DeflateSourceTest : public ::testing::TestWithParam<Encoding> {};

// Level 0 makes stored blocks, and Z_FIXED blocks with the fixed codes.
INSTANTIATE_TEST_SUITE_P(
    Encodings, DeflateSourceTest,
    ::testing::Values(Encoding{"Stored", 0, Z_DEFAULT_STRATEGY},
                      Encoding{"Fast", 1, Z_DEFAULT_STRATEGY},
                      Encoding{"Best", 9, Z_DEFAULT_STRATEGY},
                      Encoding{"Fixed", 6, Z_FIXED},
                      Encoding{"HuffmanOnly", 6, Z_HUFFMAN_ONLY},
                      Encoding{"RunLength", 6, Z_RLE}),
    [](const auto &test) { return std::string(test.param.name); });

TEST_P(DeflateSourceTest, BothDecodersMakeTheData) {
  ASSERT_OK_AND_ASSIGN(std::string data, TestData());
  std::string packed =
      ZlibDeflate(data, GetParam().level, 8, GetParam().strategy);
  // Not with IsOkAndHolds, which would print it all.
  ASSERT_OK_AND_ASSIGN(std::string made, WithZlib(packed));
  EXPECT_TRUE(made == data);
  ASSERT_OK_AND_ASSIGN(made, WithOwn(packed, data.size()));
  EXPECT_TRUE(made == data);
}

// zlib may have read all of a stream while a part of its last match is still to
// come: the reads here are of any length.
TEST(DeflateSourceReadTest, AReadMayEndInTheLastMatch) {
  for (size_t size = 100'001; size < 100'300; ++size) {
    std::string data(size, '\0');
    std::string packed = ZlibDeflate(data, 9);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<ByteSource> source,
                         OpenWithZlib(std::make_unique<PiecesSource>(packed)));
    std::vector<uint8_t> buffer(100'000);
    uint64_t made = 0;
    while (true) {
      ASSERT_OK_AND_ASSIGN(size_t count, source->Read(buffer));
      if (count == 0) break;
      made += count;
    }
    EXPECT_EQ(made, size);
  }
}

// Longer than what may always be read before any output.
TEST(DeflateSourceReadTest, ALongStreamThatHardlyShrinksIsTaken) {
  std::mt19937 random(20261227);
  std::string data(size_t{20} << 20, '\0');
  std::ranges::generate(data, [&] { return static_cast<char>(random()); });
  std::string packed = ZlibDeflate(data, 1);
  ASSERT_OK_AND_ASSIGN(std::string made, WithZlib(packed));
  EXPECT_TRUE(made == data);
  ASSERT_OK_AND_ASSIGN(made, WithOwn(packed, data.size()));
  EXPECT_TRUE(made == data);
}

TEST(DeflateSourceErrorTest, AStreamOfEmptyBlocksIsRefused) {
  std::string packed;
  for (int i = 0; i < 4'000'000; ++i)
    packed += std::string("\0\0\0\xFF\xFF", 5);
  packed += ZlibDeflate("a", 6);
  EXPECT_THAT(WithZlib(packed), StatusIs(absl::StatusCode::kDataLoss,
                                         ::testing::HasSubstr("nothing")));
  EXPECT_THAT(WithOwn(packed, 1), StatusIs(absl::StatusCode::kDataLoss,
                                           ::testing::HasSubstr("nothing")));
}

TEST(DeflateSourceErrorTest, AStreamHasItsSizeAndItsEnd) {
  std::string data = "one two one two one two";
  std::string packed = ZlibDeflate(data, 6);
  EXPECT_THAT(WithOwn(packed, data.size()), IsOkAndHolds(data));
  EXPECT_THAT(WithOwn(packed, data.size() - 1),
              StatusIs(absl::StatusCode::kDataLoss));
  // It is for the reader to see that there is too little.
  EXPECT_THAT(WithOwn(packed, data.size() + 1), IsOkAndHolds(data));
  for (size_t size = 0; size < packed.size(); ++size) {
    std::string_view cut = std::string_view(packed).substr(0, size);
    EXPECT_THAT(WithOwn(cut, data.size()),
                StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(WithZlib(cut), StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(WithOwn(ZlibDeflate("", 6), 0), IsOkAndHolds(""));
}

// What zlib takes, the other decoder makes the same of; it may take more, as
// zlib refuses codes that lack a symbol which the stream does not use.
TEST(DeflateSourceErrorTest, ADamagedStreamIsWhatZlibSays) {
  ASSERT_OK_AND_ASSIGN(std::string data, TestData());
  data = data.substr(599'000, 3000) + data.substr(710'000, 3000);
  std::mt19937 random(20261227);
  int refused = 0;
  int taken = 0;
  for (int strategy : {Z_DEFAULT_STRATEGY, Z_FIXED}) {
    std::string whole = ZlibDeflate(data, 6, 8, strategy);
    for (int i = 0; i < 1000; ++i) {
      std::string packed = whole;
      // More often at the front, where the codes are.
      size_t place = random() % (i % 2 == 0 ? 100 : packed.size());
      packed[place] = static_cast<char>(packed[place] ^ 1 << random() % 8);
      absl::StatusOr<std::string> truth = WithZlib(packed);
      absl::StatusOr<std::string> own = WithOwn(packed, uint64_t{1} << 30);
      if (truth.ok()) {
        ++taken;
        ASSERT_THAT(own, IsOk());
        EXPECT_TRUE(*own == *truth);
      } else {
        ++refused;
        EXPECT_THAT(truth, StatusIs(absl::StatusCode::kDataLoss));
        if (!own.ok()) {
          EXPECT_THAT(own, StatusIs(absl::StatusCode::kDataLoss));
        }
      }
    }
  }
  EXPECT_GT(refused, 100);
  EXPECT_GT(taken, 100);
}

using Needed = absl::btree_map<uint64_t, std::vector<ByteRange>>;

absl::StatusOr<Needed> NeededBytes(std::string_view packed, uint64_t size,
                                   uint64_t spacing) {
  Needed needed;
  std::vector<CheckpointMeter> meters;
  ASSIGN_OR_RETURN(
      CheckpointMeter meter,
      CheckpointMeter::Create(
          spacing, DeflateWindow(DeflateFormat::kDeflate), size, nullptr,
          [&](uint64_t position, std::span<const ByteRange> ranges) {
            needed[position].assign(ranges.begin(), ranges.end());
          }));
  meters.push_back(std::move(meter));
  RETURN_IF_ERROR(WithOwn(packed, size, absl::MakeSpan(meters)).status());
  meters[0].Finish();
  return needed;
}

// Has zlib decode up to `position`, gives it `window` in place of its own, and
// returns what it makes of the `count` bytes after.
std::string Resumed(std::string_view packed, uint64_t position,
                    std::span<const uint8_t> window, uint64_t count) {
  z_stream stream{};
  EXPECT_EQ(inflateInit2(&stream, -MAX_WBITS), Z_OK);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): zlib only reads it.
  stream.next_in = const_cast<Bytef *>(bedrock::BlobOf(packed).data());
  stream.avail_in = static_cast<uInt>(packed.size());
  std::vector<uint8_t> before(position);
  stream.next_out = before.data();
  stream.avail_out = static_cast<uInt>(before.size());
  EXPECT_EQ(inflate(&stream, Z_NO_FLUSH), Z_OK);
  EXPECT_EQ(stream.avail_out, 0);
  EXPECT_EQ(inflateSetDictionary(&stream, window.data(),
                                 static_cast<uInt>(window.size())),
            Z_OK);
  std::vector<uint8_t> after(count);
  stream.next_out = after.data();
  stream.avail_out = static_cast<uInt>(after.size());
  EXPECT_GE(inflate(&stream, Z_NO_FLUSH), Z_OK);
  EXPECT_EQ(stream.avail_out, 0);
  inflateEnd(&stream);
  return std::string(after.begin(), after.end());
}

// What the numbers claim: the needed bytes of a checkpoint are enough to go on
// from it, with each other byte of the window wrong, and each is needed.
TEST(DeflateCheckpointTest, TheNeededBytesAreThoseThatDecodingNeeds) {
  constexpr uint64_t kSpacing = 50'000;
  ASSERT_OK_AND_ASSIGN(std::string data, TestData());
  std::string packed = ZlibDeflate(data, 9);
  ASSERT_OK_AND_ASSIGN(Needed needed,
                       NeededBytes(packed, data.size(), kSpacing));
  ASSERT_EQ(needed.size(), (data.size() - 1) / kSpacing);
  uint64_t window_size = DeflateWindow(DeflateFormat::kDeflate);
  uint64_t bytes = 0;
  for (const auto &[position, ranges] : needed) {
    uint64_t begin = position - window_size;
    std::vector<uint8_t> window;
    for (char byte : std::string_view(data).substr(begin, window_size)) {
      window.push_back(static_cast<uint8_t>(~byte));
    }
    auto flip = [&](uint64_t at) {
      window[at - begin] = static_cast<uint8_t>(~window[at - begin]);
    };
    for (const ByteRange &range : ranges) {
      for (uint64_t at = range.begin; at < range.end; ++at) flip(at);
      bytes += range.end - range.begin;
    }
    uint64_t count = std::min(kSpacing, data.size() - position);
    std::string_view truth = std::string_view(data).substr(position, count);
    EXPECT_TRUE(Resumed(packed, position, window, count) == truth)
        << "from the checkpoint at " << position;
    if (ranges.empty()) continue;
    for (uint64_t at : {ranges.front().begin, ranges.back().end - 1}) {
      flip(at);
      EXPECT_FALSE(Resumed(packed, position, window, count) == truth)
          << "without " << at << " from the checkpoint at " << position;
      flip(at);
    }
  }
  EXPECT_GT(bytes, 50'000);
}

}  // namespace
}  // namespace refold

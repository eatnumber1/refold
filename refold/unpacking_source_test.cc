// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/unpacking_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/hash.h"
#include "refold/testonly/real_tar.h"
#include "zlib.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::StartsWith;

// Hands out at most `step` bytes at a time.
class StringSource final : public ByteSource {
 public:
  explicit StringSource(std::string bytes, size_t step = 1'000'000)
      : bytes_(std::move(bytes)), step_(step) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    std::span<const uint8_t> left = bedrock::BlobOf(bytes_).subspan(done_);
    size_t count = std::min({out.size(), left.size(), step_});
    std::ranges::copy(left.first(count), out.begin());
    done_ += count;
    return count;
  }

 private:
  std::string bytes_;
  size_t step_;
  size_t done_ = 0;
};

struct Unpacked {
  std::string bytes;
  // What came after them.
  absl::Status status;
  std::string packed_hash;
  uint64_t bytes_after_end = 0;
};

absl::StatusOr<Unpacked> Unpack(std::string_view program,
                                const std::string &packed,
                                size_t step = 1'000'000,
                                size_t out_step = 70'000) {
  bedrock::TerminationFlag stop;
  ASSIGN_OR_RETURN(
      std::unique_ptr<UnpackingSource> source,
      UnpackingSource::Create(
          program, std::make_unique<StringSource>(packed, step), stop));
  Unpacked unpacked;
  std::vector<uint8_t> buffer(out_step);
  while (true) {
    absl::StatusOr<size_t> count = source->Read(buffer);
    unpacked.status = count.status();
    if (!count.ok() || *count == 0) break;
    unpacked.bytes.append(buffer.begin(),
                          buffer.begin() + static_cast<ptrdiff_t>(*count));
  }
  ASSIGN_OR_RETURN(unpacked.packed_hash, source->HashPacked());
  unpacked.bytes_after_end = source->bytes_after_end();
  return unpacked;
}

std::string Blake3Of(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return hash.Hex();
}

std::string Text() {
  std::string text;
  for (int i = 0; i < 20'000; ++i) text += std::to_string(i * i);
  return text;
}

class UnpackingSourceTest : public ::testing::TestWithParam<std::string> {};
INSTANTIATE_TEST_SUITE_P(Programs, UnpackingSourceTest,
                         ::testing::Values("gzip", "bzip2", "xz", "zstd"));

TEST_P(UnpackingSourceTest, UnpacksAllStreams) {
  std::string text = Text();
  std::string one = Compressed(text, GetParam());
  std::string packed = one + Compressed("more", GetParam());
  for (size_t step : {size_t{7}, size_t{1'000'000}}) {
    ASSERT_OK_AND_ASSIGN(Unpacked unpacked, Unpack(GetParam(), packed, step));
    EXPECT_THAT(unpacked.status, IsOk());
    EXPECT_TRUE(unpacked.bytes == text + "more") << unpacked.bytes.size();
    EXPECT_EQ(unpacked.packed_hash, Blake3Of(packed));
    EXPECT_EQ(unpacked.bytes_after_end, 0);
  }
  ASSERT_OK_AND_ASSIGN(Unpacked bytewise,
                       Unpack(GetParam(), packed, 1'000'000, 1));
  EXPECT_TRUE(bytewise.bytes == text + "more") << bytewise.bytes.size();
}

TEST_P(UnpackingSourceTest, CountsWhatIsBehindTheLastStream) {
  std::string packed = Compressed("text", GetParam());
  std::string zeros(12, '\0');
  ASSERT_OK_AND_ASSIGN(Unpacked padded, Unpack(GetParam(), packed + zeros));
  EXPECT_THAT(padded.status, IsOk());
  EXPECT_EQ(padded.bytes_after_end, 0);
  std::string all = packed + zeros + "garbage" + std::string(3'000'000, 'x');
  ASSERT_OK_AND_ASSIGN(Unpacked more, Unpack(GetParam(), all));
  EXPECT_THAT(more.status, IsOk());
  EXPECT_EQ(more.bytes, "text");
  EXPECT_EQ(more.bytes_after_end, 3'000'007);
  EXPECT_EQ(more.packed_hash, Blake3Of(all));
  // xz pads with zeros between streams.
  ASSERT_OK_AND_ASSIGN(Unpacked two,
                       Unpack(GetParam(), packed + zeros + packed));
  EXPECT_EQ(two.bytes, "texttext");
}

TEST_P(UnpackingSourceTest, SaysThatAFileIsCutWhereverThatIs) {
  std::string packed = Compressed("text", GetParam());
  for (size_t size = 0; size < packed.size(); ++size) {
    ASSERT_OK_AND_ASSIGN(Unpacked cut,
                         Unpack(GetParam(), packed.substr(0, size)));
    EXPECT_THAT(cut.status, StatusIs(absl::StatusCode::kDataLoss)) << size;
    EXPECT_THAT("text", StartsWith(cut.bytes));
  }
}

TEST_P(UnpackingSourceTest, UnpacksWhatIsBeforeTheDamage) {
  // bzip2 unpacks only whole blocks, of 900 kB.
  std::string text;
  while (text.size() < 2'500'000) text += Text();
  std::string packed = Compressed(text, GetParam());
  ASSERT_OK_AND_ASSIGN(
      Unpacked cut, Unpack(GetParam(), packed.substr(0, packed.size() - 40)));
  EXPECT_THAT(cut.status, StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_GT(cut.bytes.size(), 800'000);
  EXPECT_TRUE(text.starts_with(cut.bytes));
}

TEST_P(UnpackingSourceTest, FindsEachWrongByte) {
  std::string text = "a text that is packed";
  std::string packed = Compressed(text, GetParam());
  for (size_t i = 0; i < packed.size(); ++i) {
    std::string damaged = packed;
    damaged[i] = static_cast<char>(damaged[i] ^ 1);
    ASSERT_OK_AND_ASSIGN(Unpacked unpacked, Unpack(GetParam(), damaged));
    // Some bits mean nothing, such as those of the time in gzip's header.
    if (unpacked.bytes == text) continue;
    // One bit in the header of zstd asks for a dictionary.
    if (GetParam() == "zstd" && i == 4) {
      EXPECT_THAT(unpacked.status, StatusIs(absl::StatusCode::kUnimplemented));
      continue;
    }
    EXPECT_THAT(unpacked.status, StatusIs(absl::StatusCode::kDataLoss)) << i;
  }
}

TEST(UnpackingSourceTest, PassesOverAFrameOfZstd) {
  // Made here, because the program writes no such frame.
  std::string skipped("\x5A\x2A\x4D\x18\3\0\0\0abc", 11);
  std::string packed = Compressed("text", "zstd");
  ASSERT_OK_AND_ASSIGN(Unpacked unpacked,
                       Unpack("zstd", skipped + packed + skipped + packed));
  EXPECT_THAT(unpacked.status, IsOk());
  EXPECT_EQ(unpacked.bytes, "texttext");
}

TEST(UnpackingSourceTest, RefusesADictionaryOfOver1GiB) {
  // A window of 2 GiB, for a last block of 1 byte as it is. Made here, because
  // the program would take gigabytes of memory to write one.
  std::string zstd("\x28\xB5\x2F\xFD\0\xA8\x09\0\0x", 10);
  ASSERT_OK_AND_ASSIGN(Unpacked big, Unpack("zstd", zstd));
  EXPECT_THAT(big.status, StatusIs(absl::StatusCode::kUnimplemented));
  zstd[5] = '\0';
  ASSERT_OK_AND_ASSIGN(Unpacked small, Unpack("zstd", zstd));
  EXPECT_THAT(small.status, IsOk());
  EXPECT_EQ(small.bytes, "x");

  // The header of the first block: sizes and flags, then the filter, of which
  // the last byte is the dictionary's size, zeros and a checksum.
  constexpr size_t kHeader = 12;
  constexpr size_t kDictionary = kHeader + 4;
  constexpr size_t kChecksum = kHeader + 8;
  std::string xz = Compressed("text", "xz");
  ASSERT_EQ(xz.substr(kHeader, 4), std::string("\x02\0\x21\x01", 4));
  auto with_dictionary = [&](char dictionary) {
    std::string changed = xz;
    changed[kDictionary] = dictionary;
    auto checksum = static_cast<uint32_t>(
        crc32(0, bedrock::BlobOf(changed).subspan(kHeader).data(), 8));
    for (size_t i = 0; i < 4; ++i) {
      changed[kChecksum + i] = static_cast<char>(checksum >> (8 * i));
    }
    return changed;
  };
  // They stand for 1 GiB and for 1.5 GiB.
  ASSERT_OK_AND_ASSIGN(Unpacked small_xz, Unpack("xz", with_dictionary(36)));
  EXPECT_THAT(small_xz.status, IsOk());
  EXPECT_EQ(small_xz.bytes, "text");
  ASSERT_OK_AND_ASSIGN(Unpacked big_xz, Unpack("xz", with_dictionary(37)));
  EXPECT_THAT(big_xz.status, StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(UnpackingSourceTest, Stops) {
  bedrock::TerminationFlag stop;
  std::string packed = Compressed("text", "gzip");
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<UnpackingSource> source,
      UnpackingSource::Create(
          "gzip", std::make_unique<StringSource>(packed + packed, 20), stop));
  std::vector<uint8_t> buffer(100);
  EXPECT_THAT(source->Read(buffer), IsOkAndHolds(4));
  stop.Set();
  EXPECT_THAT(source->Read(buffer), StatusIs(absl::StatusCode::kCancelled));
  EXPECT_THAT(source->HashPacked(), StatusIs(absl::StatusCode::kCancelled));
}

TEST(UnpackingSourceTest, KnowsFourPrograms) {
  bedrock::TerminationFlag stop;
  EXPECT_THAT(
      UnpackingSource::Create("lzop", std::make_unique<StringSource>(""), stop),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

absl::StatusOr<bool> IsTarOf(std::string bytes) {
  StringSource source(std::move(bytes));
  return IsTar(source);
}

TEST(IsTarTest, ChecksTheFirstHeader) {
  std::vector<TarMember> members = {{.name = "a", .contents = "text"}};
  std::string tar = Tar(members);
  EXPECT_THAT(IsTarOf(tar), IsOkAndHolds(true));
  EXPECT_THAT(IsTarOf(tar.substr(0, 511)), IsOkAndHolds(false));
  tar[0] = 'b';
  EXPECT_THAT(IsTarOf(tar), IsOkAndHolds(false));
  EXPECT_THAT(IsTarOf(std::string(512, ' ')), IsOkAndHolds(false));
  EXPECT_THAT(IsTarOf(""), IsOkAndHolds(false));
}

TEST(IsTarTest, TakesTheSumsOfOldPrograms) {
  // An old header has neither "ustar" nor bytes that count as unsigned.
  std::string header(512, '\0');
  header[0] = '\xE4';
  int sum = -28 + 8 * ' ';
  std::string digits = {static_cast<char>('0' + sum / 64),
                        static_cast<char>('0' + sum / 8 % 8),
                        static_cast<char>('0' + sum % 8)};
  header.replace(148, 8, "   " + digits + std::string(" \0", 2));
  EXPECT_THAT(IsTarOf(header), IsOkAndHolds(true));
}

TEST(IsTarTest, TakesOnlyZerosForAnEmptyOne) {
  EXPECT_THAT(IsTarOf(std::string(10'240, '\0')), IsOkAndHolds(true));
  EXPECT_THAT(IsTarOf(std::string(10'241, '\0')), IsOkAndHolds(false));
  EXPECT_THAT(IsTarOf(std::string(1 << 20, '\0')), IsOkAndHolds(true));
  EXPECT_THAT(IsTarOf(std::string((1 << 20) + 512, '\0')), IsOkAndHolds(false));
  // As in the image of a CD, whose first 32 KiB are often zeros. A tar archive
  // behind them would not be one that tar reads.
  std::vector<TarMember> members = {{.name = "a", .contents = "text"}};
  EXPECT_THAT(IsTarOf(std::string(32'768, '\0') + Tar(members)),
              IsOkAndHolds(false));
}

}  // namespace
}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/block_decoder.h"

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
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

struct OpenArchive {
  bedrock::FileDescriptor file;
  Block block;
};

absl::StatusOr<OpenArchive> OpenFirstBlock(std::string_view name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(file));
  ASSIGN_OR_RETURN(Block block, archive.blocks[0]);
  return OpenArchive{.file = std::move(file), .block = std::move(block)};
}

absl::StatusOr<std::string> Unpack(
    absl::StatusOr<std::unique_ptr<ByteSource>> opened) {
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source, std::move(opened));
  std::string bytes;
  // An odd size, so that the pieces do not end where the decoders' do.
  std::vector<uint8_t> buffer(10'007);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, source->Read(buffer));
    if (count == 0) return bytes;
    bytes.append(buffer.begin(),
                 buffer.begin() + static_cast<ptrdiff_t>(count));
  }
}

absl::StatusOr<std::string> Unpack(const OpenArchive &archive) {
  return Unpack(OpenBlock(archive.file, archive.block));
}

struct MethodCase {
  std::string_view archive;
  std::string_view methods;
  std::string_view member;
};

class BlockDecoderTest : public ::testing::TestWithParam<MethodCase> {};

INSTANTIATE_TEST_SUITE_P(
    Methods, BlockDecoderTest,
    ::testing::Values(MethodCase{"arm", "LZMA2 ARM", "code.bin"},
                      MethodCase{"arm64", "LZMA2 ARM64", "code.bin"},
                      MethodCase{"armt", "LZMA2 ARMT", "code.bin"},
                      MethodCase{"bcj", "LZMA BCJ", "code.bin"},
                      MethodCase{"bcj2", "LZMA LZMA LZMA2 BCJ2", "code.bin"},
                      MethodCase{"copy", "Copy", "noise.bin"},
                      MethodCase{"delta", "LZMA2 Delta", "code.bin"},
                      MethodCase{"ia64", "LZMA2 IA64", "code.bin"},
                      MethodCase{"ppc", "LZMA2 PPC", "code.bin"},
                      MethodCase{"ppmd", "PPMD", "text.txt"},
                      MethodCase{"riscv", "LZMA2 RISCV", "code.bin"},
                      MethodCase{"sparc", "LZMA2 SPARC", "code.bin"}),
    [](const auto &test) { return std::string(test.param.archive); });

TEST_P(BlockDecoderTest, MakesTheMemberThatWasPacked) {
  ASSERT_OK_AND_ASSIGN(OpenArchive archive,
                       OpenFirstBlock(absl::StrCat(GetParam().archive, ".7z")));
  EXPECT_EQ(MethodNames(archive.block), GetParam().methods);
  ASSERT_OK_AND_ASSIGN(std::string unpacked, Unpack(archive));
  ASSERT_OK_AND_ASSIGN(
      std::string member,
      bedrock::ReadFileToString(TestFilePath(GetParam().member)));
  EXPECT_TRUE(unpacked == member);
}

TEST_P(BlockDecoderTest, AStreamThatIsCutIsAnError) {
  ASSERT_OK_AND_ASSIGN(OpenArchive archive,
                       OpenFirstBlock(absl::StrCat(GetParam().archive, ".7z")));
  for (CoderInput &input : archive.block.inputs) {
    archive.block.packed_size -= input.size / 2;
    input.size /= 2;
  }
  absl::StatusOr<std::string> unpacked = Unpack(archive);
  // Copy has no end of its own to miss: its size is the caller's to check.
  if (GetParam().archive == "copy") {
    ASSERT_THAT(unpacked, ::absl_testing::IsOk());
    EXPECT_EQ(unpacked->size(), archive.block.unpacked_size() / 2);
    return;
  }
  EXPECT_THAT(unpacked, StatusIs(absl::StatusCode::kDataLoss));
}

// Gives these bytes, and then fails.
class FailingSource : public ByteSource {
 public:
  explicit FailingSource(std::span<const uint8_t> bytes) : left_(bytes) {}
  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (left_.empty())
      return absl::UnavailableError("The disk does not answer");
    size_t count = std::min(out.size(), left_.size());
    std::ranges::copy(left_.first(count), out.begin());
    left_ = left_.subspan(count);
    return count;
  }

 private:
  std::span<const uint8_t> left_;
};

// Damage would stay, and whoever is told of it stores the archive as it is.
// There is no proof, as crux-llvm does not follow the decoders of the SDK.
TEST_P(BlockDecoderTest, AReadThatFailsIsNotCalledDamage) {
  std::string name = absl::StrCat(GetParam().archive, ".7z");
  ASSERT_OK_AND_ASSIGN(OpenArchive archive, OpenFirstBlock(name));
  ASSERT_OK_AND_ASSIGN(std::string file,
                       bedrock::ReadFileToString(TestFilePath(name)));
  constexpr size_t kPlaces = 100;
  for (size_t place = 0; place < kPlaces; ++place) {
    auto open = [&](size_t index) -> std::unique_ptr<ByteSource> {
      const CoderInput &input = archive.block.inputs[index];
      return std::make_unique<FailingSource>(bedrock::BlobOf(file).subspan(
          static_cast<size_t>(input.offset),
          static_cast<size_t>(input.size * place / kPlaces)));
    };
    EXPECT_THAT(Unpack(OpenBlock(archive.block, open)),
                StatusIs(absl::StatusCode::kUnavailable))
        << place;
  }
}

TEST(OpenBlockTest, NamesAMethodThatItDoesNotDecode) {
  ASSERT_OK_AND_ASSIGN(OpenArchive bzip2, OpenFirstBlock("bzip2.7z"));
  EXPECT_THAT(OpenBlock(bzip2.file, bzip2.block),
              StatusIs(absl::StatusCode::kUnimplemented,
                       ::testing::HasSubstr("BZip2")));
  ASSERT_OK_AND_ASSIGN(OpenArchive encrypted, OpenFirstBlock("encrypted.7z"));
  EXPECT_THAT(OpenBlock(encrypted.file, encrypted.block),
              StatusIs(absl::StatusCode::kUnimplemented,
                       ::testing::HasSubstr("7zAES")));
}

// A block of one coder that reads the noise.
Block OneCoder(Method method, std::vector<uint8_t> props) {
  return {.coders = {{.method = method,
                      .props = std::move(props),
                      .unpacked_size = 1000,
                      .inputs = {0}}},
          .inputs = {{.coder = {}, .offset = 0, .size = 1000}},
          .members = {}};
}

TEST(OpenBlockTest, RefusesPropertiesThatItDoesNotKnow) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("noise.bin"));
  for (const Block &block :
       {OneCoder(Method::kDelta, {}), OneCoder(Method::kX86, {1}),
        OneCoder(Method::kArm64, {1, 2}), OneCoder(Method::kLzma2, {41}),
        OneCoder(Method::kLzma, {}), OneCoder(Method::kPpmd, {}),
        // An order of 1, then a model of 1 byte.
        OneCoder(Method::kPpmd, {1, 0, 0, 1, 0}),
        OneCoder(Method::kPpmd, {6, 1, 0, 0, 0}),
        // BCJ2 has four inputs, and this is one.
        OneCoder(Method::kBcj2, {})}) {
    EXPECT_THAT(OpenBlock(file, block),
                StatusIs(absl::StatusCode::kUnimplemented))
        << MethodNames(block);
  }
}

// The start address changes what a branch is relative to, so the noise, which
// has some, comes out otherwise. The start of a program that is loaded there
// is what Arm64's encoder gives in the properties.
TEST(OpenBlockTest, AFilterStartsAtTheAddressInItsProperties) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("code.bin"));
  auto unpack = [&](std::vector<uint8_t> props) -> absl::StatusOr<std::string> {
    Block block = OneCoder(Method::kArm64, std::move(props));
    block.inputs[0].size = 200'000;
    ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source,
                     OpenBlock(file, block));
    std::vector<uint8_t> bytes(200'000);
    ASSIGN_OR_RETURN(size_t count, ReadUpTo(*source, bytes));
    return std::string(bytes.begin(),
                       bytes.begin() + static_cast<ptrdiff_t>(count));
  };
  ASSERT_OK_AND_ASSIGN(std::string at_zero, unpack({}));
  EXPECT_THAT(unpack({0, 0, 0, 0}), IsOkAndHolds(at_zero));
  EXPECT_THAT(unpack({0, 0x10, 0, 0}), IsOkAndHolds(::testing::Ne(at_zero)));
}

TEST(OpenBlockTest, APpmdStreamMustBeginWithAZero) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("text.txt"));
  // Order 6 and a model of 1 MiB.
  Block block = OneCoder(Method::kPpmd, {6, 0, 0, 0x10, 0});
  EXPECT_THAT(OpenBlock(file, block), StatusIs(absl::StatusCode::kDataLoss));
  block.inputs[0].size = 0;
  EXPECT_THAT(OpenBlock(file, block), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(OpenBlockTest, ABcj2StreamThatEndsTooEarlyIsAnError) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("code.bin"));
  Block block = OneCoder(Method::kBcj2, {});
  // The code, the targets of its calls and jumps, and the range coder's bytes,
  // of which there are none.
  block.inputs.resize(4);
  block.coders[0].inputs = {0, 1, 2, 3};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<ByteSource> source,
                       OpenBlock(file, block));
  std::vector<uint8_t> bytes(1000);
  EXPECT_THAT(ReadUpTo(*source, bytes), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(DecoderMemoryTest, IsTheDictionariesNoLongerThanTheirStreams) {
  // A dictionary of 64 KiB, in a longer stream.
  ASSERT_OK_AND_ASSIGN(OpenArchive lzma, OpenFirstBlock("lzma.7z"));
  EXPECT_THAT(DecoderMemory(lzma.block), IsOkAndHolds(65'536));
  // One of 1 MiB, in a stream of 200,000 bytes.
  ASSERT_OK_AND_ASSIGN(OpenArchive repeated, OpenFirstBlock("repeated.7z"));
  EXPECT_THAT(DecoderMemory(repeated.block), IsOkAndHolds(200'000));
  // 7-Zip's default model.
  ASSERT_OK_AND_ASSIGN(OpenArchive ppmd, OpenFirstBlock("ppmd.7z"));
  EXPECT_THAT(DecoderMemory(ppmd.block), IsOkAndHolds(uint64_t{16} << 20));
  ASSERT_OK_AND_ASSIGN(OpenArchive deflate, OpenFirstBlock("deflate64.7z"));
  EXPECT_THAT(DecoderMemory(deflate.block), IsOkAndHolds(65'536));
}

TEST(MethodNameTest, AnUnknownMethodIsItsNumber) {
  EXPECT_EQ(MethodName(static_cast<Method>(0x4F71101)), "0x4f71101");
  EXPECT_EQ(MethodName(Method::kDeflate), "Deflate");
  EXPECT_EQ(MethodName(Method::kDeflate64), "Deflate64");
}

}  // namespace
}  // namespace refold

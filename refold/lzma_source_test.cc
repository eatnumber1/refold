// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lzma_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Lzma2Dec.h"
#include "lzma_sdk/LzmaDec.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/sdk.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// An LZMA or LZMA2 stream out of a test archive, still packed.
struct PackedStream {
  LzmaFormat format = LzmaFormat::kLzma;
  std::vector<uint8_t> props;
  std::vector<uint8_t> packed;
  uint64_t size = 0;
};

absl::StatusOr<PackedStream> ReadStream(std::string_view archive_name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(archive_name));
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(file));
  RETURN_IF_ERROR(archive.blocks[0].status());
  const Block &block = *archive.blocks[0];
  const Coder &coder = block.coders[0];
  const CoderInput &input = block.inputs[0];
  PackedStream stream = {.format = coder.method == Method::kLzma2
                                       ? LzmaFormat::kLzma2
                                       : LzmaFormat::kLzma,
                         .props = coder.props,
                         .packed = std::vector<uint8_t>(input.size),
                         .size = coder.unpacked_size};
  FileSource source(file, input.offset, input.size);
  RETURN_IF_ERROR(ReadUpTo(source, stream.packed).status());
  return stream;
}

// Gives the bytes in pieces of a few sizes, so that a symbol is often cut.
class PiecesSource : public ByteSource {
 public:
  explicit PiecesSource(std::span<const uint8_t> bytes) : bytes_(bytes) {}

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

absl::StatusOr<std::unique_ptr<LzmaSource>> Decode(
    const PackedStream &stream, std::span<CheckpointMeter> meters = {}) {
  return LzmaSource::Create(stream.format, stream.props, stream.size,
                            std::make_unique<PiecesSource>(stream.packed),
                            meters);
}

absl::StatusOr<std::vector<uint8_t>> ReadWhole(ByteSource &source,
                                               uint64_t size) {
  std::vector<uint8_t> bytes(size);
  ASSIGN_OR_RETURN(size_t count, ReadUpTo(source, bytes));
  bytes.resize(count);
  return bytes;
}

absl::StatusOr<std::string> ReadMembers(
    std::initializer_list<std::string_view> names) {
  std::string members;
  for (std::string_view name : names) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
    FileSource source(file, 0, uint64_t{1} << 40);
    std::vector<uint8_t> buffer(4096);
    while (true) {
      // The end of the file is a read that finds fewer bytes than it was told.
      absl::StatusOr<size_t> count = source.Read(buffer);
      if (!count.ok()) break;
      members.append(buffer.begin(),
                     buffer.begin() + static_cast<ptrdiff_t>(*count));
    }
  }
  return members;
}

class LzmaSourceTest : public ::testing::TestWithParam<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(Formats, LzmaSourceTest,
                         ::testing::Values("lzma.7z", "lzma2.7z"),
                         [](const auto &test) {
                           return std::string(
                               test.param.substr(0, test.param.find('.')));
                         });

TEST_P(LzmaSourceTest, MakesTheMembersWithAndWithoutMeters) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream(GetParam()));
  ASSERT_OK_AND_ASSIGN(std::string members,
                       ReadMembers({"noise.bin", "text.txt"}));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> plain, Decode(stream));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> plain_bytes,
                       ReadWhole(*plain, stream.size));
  EXPECT_TRUE(std::ranges::equal(plain_bytes, bedrock::BlobOf(members)));

  std::vector<CheckpointMeter> meters;
  meters.emplace_back(100'000, 65'536, stream.size);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> measured,
                       Decode(stream, absl::MakeSpan(meters)));
  EXPECT_THAT(ReadWhole(*measured, stream.size), IsOkAndHolds(plain_bytes));
}

// The SDK's decoder, with a window as long as the stream, so that a position
// in it is one in the stream.
class DirectDecoder {
 public:
  explicit DirectDecoder(const PackedStream &stream)
      : stream_(stream), window(stream.size) {
    Lzma2Dec_CONSTRUCT(&decoder_) if (stream.format == LzmaFormat::kLzma) {
      EXPECT_EQ(LzmaDec_AllocateProbs(
                    &decoder_.decoder, stream.props.data(),
                    static_cast<unsigned>(stream.props.size()), SdkAllocator()),
                SZ_OK);
    }
    else {
      EXPECT_EQ(
          Lzma2Dec_AllocateProbs(&decoder_, stream.props[0], SdkAllocator()),
          SZ_OK);
    }
    UseWindow();
    Lzma2Dec_Init(&decoder_);
  }
  ~DirectDecoder() { Lzma2Dec_FreeProbs(&decoder_, SdkAllocator()); }
  DirectDecoder(const DirectDecoder &) = delete;
  DirectDecoder &operator=(const DirectDecoder &) = delete;

  // Takes over the state of `other`, but none of its window.
  void Restore(const DirectDecoder &other) {
    std::ranges::copy(other.Probabilities(), Probabilities().begin());
    CLzmaProb *probs = decoder_.decoder.probs;
    CLzmaProb *probs_1664 = decoder_.decoder.probs_1664;
    decoder_ = other.decoder_;
    decoder_.decoder.probs = probs;
    decoder_.decoder.probs_1664 = probs_1664;
    UseWindow();
    consumed_ = other.consumed_;
  }

  void DecodeTo(uint64_t position) {
    while (decoder_.decoder.dicPos < position) {
      std::span<const uint8_t> rest =
          std::span(stream_.packed).subspan(consumed_);
      SizeT used = rest.size();
      ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
      SRes result =
          stream_.format == LzmaFormat::kLzma
              ? LzmaDec_DecodeToDic(&decoder_.decoder, position, rest.data(),
                                    &used, LZMA_FINISH_ANY, &status)
              : Lzma2Dec_DecodeToDic(&decoder_, position, rest.data(), &used,
                                     LZMA_FINISH_ANY, &status);
      consumed_ += used;
      if (result != SZ_OK || used == 0) break;
    }
  }

 private:
  const PackedStream &stream_;
  CLzma2Dec decoder_{};
  size_t consumed_ = 0;

  std::span<CLzmaProb> Probabilities() const {
    return bedrock::SpanOf(decoder_.decoder.probs, decoder_.decoder.numProbs);
  }
  void UseWindow() {
    decoder_.decoder.dic = window.data();
    decoder_.decoder.dicBufSize = window.size();
  }

 public:
  std::vector<uint8_t> window;
};

// What the numbers claim: a decoder that is given its state at a checkpoint
// and the needed bytes, and wrong ones everywhere else, makes the same output
// as one that began at the start.
TEST_P(LzmaSourceTest, TheNeededBytesAreEnoughToDecodeFromEachCheckpoint) {
  constexpr uint64_t kSpacing = 50'000;
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream(GetParam()));
  absl::btree_map<uint64_t, std::vector<ByteRange>> needed;
  std::vector<CheckpointMeter> meters;
  meters.emplace_back(
      kSpacing, 65'536, stream.size,
      [&](uint64_t position, std::span<const ByteRange> ranges) {
        needed[position].assign(ranges.begin(), ranges.end());
      });
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source,
                       Decode(stream, absl::MakeSpan(meters)));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> truth,
                       ReadWhole(*source, stream.size));
  meters[0].Finish(source->state_bytes());
  ASSERT_EQ(needed.size(), (stream.size - 1) / kSpacing);

  DirectDecoder from_start(stream);
  for (const auto &[position, ranges] : needed) {
    from_start.DecodeTo(position);
    DirectDecoder resumed(stream);
    resumed.Restore(from_start);
    std::ranges::transform(truth, resumed.window.begin(), [](uint8_t byte) {
      return static_cast<uint8_t>(~byte);
    });
    for (const ByteRange &range : ranges) {
      std::ranges::copy(
          std::span(truth).subspan(range.begin, range.end - range.begin),
          std::span(resumed.window).subspan(range.begin).begin());
    }
    // The previous byte is part of the decoder's state.
    resumed.window[position - 1] = truth[position - 1];

    uint64_t end = std::min(position + kSpacing, stream.size);
    resumed.DecodeTo(end);
    EXPECT_TRUE(std::ranges::equal(
        std::span(resumed.window).subspan(position, end - position),
        std::span(truth).subspan(position, end - position)))
        << "from the checkpoint at " << position;
  }
}

// The block is 100,000 random bytes twice.
TEST(LzmaSourceRepeatTest, NoMoreThanTheBytesThatAreReadIsNeeded) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream("repeated.7z"));
  std::vector<CheckpointMeter> meters;
  meters.emplace_back(100'000, stream.size, stream.size);
  meters.emplace_back(150'000, stream.size, stream.size);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source,
                       Decode(stream, absl::MakeSpan(meters)));
  ASSERT_THAT(ReadWhole(*source, stream.size), ::absl_testing::IsOk());
  for (CheckpointMeter &meter : meters) meter.Finish(source->state_bytes());
  EXPECT_EQ(meters[0].index_size().needed_bytes, 100'000);
  EXPECT_EQ(meters[0].index_size().ranges, 1);
  EXPECT_EQ(meters[1].index_size().needed_bytes, 50'000);
  EXPECT_EQ(meters[1].index_size().ranges, 1);
}

TEST(LzmaSourceResetTest, CountsWhereAnLzma2StreamStartsAfresh) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream("lzma2.7z"));
  std::vector<CheckpointMeter> meters;
  constexpr uint64_t kResetEvery = 256 * 1024;
  meters.emplace_back(kResetEvery, kResetEvery, stream.size);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source,
                       Decode(stream, absl::MakeSpan(meters)));
  ASSERT_THAT(ReadWhole(*source, stream.size), ::absl_testing::IsOk());
  meters[0].Finish(source->state_bytes());
  // 700,000 bytes: the stream begins a dictionary at 0 and twice more.
  EXPECT_EQ(source->resets().dictionary, 2);
  EXPECT_EQ(source->resets().longest_run, kResetEvery);
  // The stream begins with the noise, in stored chunks, so the first
  // compressed one brings the probabilities.
  EXPECT_EQ(source->resets().state, 1);
  // Each checkpoint is at a reset.
  EXPECT_EQ(meters[0].index_size().checkpoints, 2);
  EXPECT_EQ(meters[0].index_size().needed_bytes, 0);
}

TEST(LzmaSourceResetTest, AnLzmaStreamIsOneRun) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream("lzma.7z"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source, Decode(stream));
  ASSERT_THAT(ReadWhole(*source, stream.size), ::absl_testing::IsOk());
  EXPECT_EQ(source->resets().dictionary, 0);
  EXPECT_EQ(source->resets().state, 0);
  EXPECT_EQ(source->resets().longest_run, stream.size);
  // 7-Zip's default literal settings: 1984 + 0x300 * 2^3 probabilities of two
  // bytes, and 48 bytes of registers.
  EXPECT_EQ(source->state_bytes(), 2 * (1984 + 768 * 8) + 48);
}

TEST_P(LzmaSourceTest, AStreamThatIsCutIsAnError) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream(GetParam()));
  stream.packed.resize(stream.packed.size() / 2);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source, Decode(stream));
  EXPECT_THAT(ReadWhole(*source, stream.size),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(LzmaSourceTest, AStreamThatIsDamagedIsAnError) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream(GetParam()));
  // The first byte of an LZMA stream is 0, and no LZMA2 chunk is a 3.
  stream.packed[0] = 3;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source, Decode(stream));
  EXPECT_THAT(ReadWhole(*source, stream.size),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(LzmaSourceTest, AStreamShorterThanItsHeaderSaysIsAnError) {
  ASSERT_OK_AND_ASSIGN(PackedStream stream, ReadStream(GetParam()));
  stream.size += 1000;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<LzmaSource> source, Decode(stream));
  EXPECT_THAT(ReadWhole(*source, stream.size),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(LzmaDictionarySizeTest, ReadsBothFormsOfProperties) {
  EXPECT_THAT(LzmaDictionarySize(LzmaFormat::kLzma,
                                 std::vector<uint8_t>{0x5D, 0, 0, 4, 0}),
              IsOkAndHolds(uint64_t{1} << 18));
  EXPECT_THAT(LzmaDictionarySize(LzmaFormat::kLzma2, std::vector<uint8_t>{28}),
              IsOkAndHolds(uint64_t{1} << 26));
  EXPECT_THAT(LzmaDictionarySize(LzmaFormat::kLzma2, std::vector<uint8_t>{29}),
              IsOkAndHolds(uint64_t{3} << 25));
  EXPECT_THAT(LzmaDictionarySize(LzmaFormat::kLzma2, std::vector<uint8_t>{40}),
              IsOkAndHolds(0xFFFFFFFF));
  EXPECT_THAT(LzmaDictionarySize(LzmaFormat::kLzma2, std::vector<uint8_t>{41}),
              StatusIs(absl::StatusCode::kUnimplemented));
  EXPECT_THAT(LzmaDictionarySize(LzmaFormat::kLzma, std::vector<uint8_t>{}),
              StatusIs(absl::StatusCode::kUnimplemented));
}

}  // namespace
}  // namespace refold

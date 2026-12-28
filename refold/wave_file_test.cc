// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/wave_file.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Optional;

absl::StatusOr<std::optional<WaveSamples>> Find(std::string_view content) {
  return FindCdSamples(*InMemory(content));
}

std::string Number(uint32_t number, size_t bytes) {
  std::string out;
  for (size_t i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>(number >> (8 * i) & 0xFF));
  }
  return out;
}

std::string Chunk(std::string_view tag, std::string_view content) {
  return absl::StrCat(tag, Number(static_cast<uint32_t>(content.size()), 4),
                      content);
}

std::string Format(uint32_t encoding, uint32_t channels, uint32_t rate,
                   uint32_t bits) {
  return Chunk("fmt ",
               absl::StrCat(Number(encoding, 2), Number(channels, 2),
                            Number(rate, 4), "bytes ", Number(bits, 2)));
}

constexpr std::string_view kRiff = "RIFFsizeWAVE";

std::string CdFormat() { return Format(1, 2, 44'100, 16); }

// The 8 bytes of samples from there on.
WaveSamples OfCd(uint64_t offset) {
  return {
      .offset = offset, .size = 8, .channels = 2, .rate = 44'100, .bits = 16};
}

TEST(WaveFileTest, FindsTheSamples) {
  EXPECT_THAT(
      Find(absl::StrCat(kRiff, CdFormat(), Chunk("data", "samples!"), "LIST")),
      IsOkAndHolds(Optional(OfCd(44))));
  // A chunk before them, with an odd length and so a byte more.
  EXPECT_THAT(Find(absl::StrCat(kRiff, Chunk("note", "odd"), "\1", CdFormat(),
                                Chunk("data", "samples!"))),
              IsOkAndHolds(Optional(OfCd(56))));
  EXPECT_THAT(Find(absl::StrCat(kRiff, Format(0xFFFE, 2, 44'100, 16),
                                Chunk("data", "samples!"))),
              IsOkAndHolds(Optional(OfCd(44))));
  // A program that did not know the length when it began.
  EXPECT_THAT(Find(absl::StrCat(kRiff, CdFormat(), "data",
                                Number(0xFFFFFFFF, 4), "samples!")),
              IsOkAndHolds(Optional(OfCd(44))));
}

TEST(WaveFileTest, OtherFilesHaveNone) {
  const std::string kData = Chunk("data", "samples!");
  std::string many(kRiff);
  for (int i = 0; i < 2000; ++i) many += Chunk("note", "");
  for (const std::string &content :
       {std::string(), std::string("RIFF"), std::string(kRiff),
        absl::StrCat(kRiff, CdFormat()),
        absl::StrCat("fLaCsizeWAVE", CdFormat(), kData),
        absl::StrCat("RIFFsizeAVI ", CdFormat(), kData),
        absl::StrCat(kRiff, kData),
        absl::StrCat(kRiff, "fmt ", Number(4, 4), "shor", kData),
        absl::StrCat(kRiff, "fmt ", Number(16, 4), "short"),
        absl::StrCat(kRiff, Chunk("note", ""), "tail"),
        absl::StrCat(kRiff, "note", Number(0xFFFFFFFF, 4), "short"),
        absl::StrCat(kRiff, Format(3, 2, 44'100, 16), kData),
        absl::StrCat(kRiff, Format(1, 1, 44'100, 16), kData),
        absl::StrCat(kRiff, Format(1, 2, 48'000, 16), kData),
        absl::StrCat(kRiff, Format(1, 2, 44'100, 24), kData),
        absl::StrCat(many, CdFormat(), kData)}) {
    EXPECT_THAT(Find(content), IsOkAndHolds(std::nullopt))
        << content.substr(0, 60);
  }
}

TEST(WaveFileTest, FindsSamplesThatAreOfNoCd) {
  EXPECT_THAT(
      FindWaveSamples(*InMemory(absl::StrCat(kRiff, Format(1, 1, 22'050, 8),
                                             Chunk("data", "samples!")))),
      IsOkAndHolds(Optional(WaveSamples{
          .offset = 44, .size = 8, .channels = 1, .rate = 22'050, .bits = 8})));
  // Of 32 bits they may be fractions.
  EXPECT_THAT(
      FindWaveSamples(*InMemory(absl::StrCat(
          kRiff, Format(0xFFFE, 2, 44'100, 32), Chunk("data", "samples!")))),
      IsOkAndHolds(std::nullopt));
}

TEST(WaveFileTest, AFileThatCannotBeReadIsAnError) {
  EXPECT_THAT(FindCdSamples(MemoryBytes(std::string(100, 'a'), /*bad=*/5)),
              StatusIs(absl::StatusCode::kUnavailable));
}

}  // namespace
}  // namespace refold

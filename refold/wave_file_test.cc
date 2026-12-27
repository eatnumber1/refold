// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/wave_file.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Optional;

absl::StatusOr<bedrock::FileDescriptor> FileOf(std::string_view content) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  RETURN_IF_ERROR(
      bedrock::syscalls::pwrite(file, content.data(), content.size(), 0)
          .status());
  return file;
}

absl::StatusOr<std::optional<WaveSamples>> Find(std::string_view content) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, FileOf(content));
  return FindCdSamples(file, content.size());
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

TEST(WaveFileTest, FindsTheSamples) {
  EXPECT_THAT(
      Find(absl::StrCat(kRiff, CdFormat(), Chunk("data", "samples!"), "LIST")),
      IsOkAndHolds(Optional(WaveSamples{.offset = 44, .size = 8})));
  // A chunk before them, with an odd length and so a byte more.
  EXPECT_THAT(Find(absl::StrCat(kRiff, Chunk("note", "odd"), "\1", CdFormat(),
                                Chunk("data", "samples!"))),
              IsOkAndHolds(Optional(WaveSamples{.offset = 56, .size = 8})));
  EXPECT_THAT(Find(absl::StrCat(kRiff, Format(0xFFFE, 2, 44'100, 16),
                                Chunk("data", "samples!"))),
              IsOkAndHolds(Optional(WaveSamples{.offset = 44, .size = 8})));
  // A program that did not know the length when it began.
  EXPECT_THAT(Find(absl::StrCat(kRiff, CdFormat(), "data",
                                Number(0xFFFFFFFF, 4), "samples!")),
              IsOkAndHolds(Optional(WaveSamples{.offset = 44, .size = 8})));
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

TEST(WaveFileTest, AFileThatCannotBeReadIsAnError) {
  absl::StatusOr<bedrock::FileDescriptor> file = FileOf("RIFF");
  ASSERT_TRUE(file.ok());
  // It got shorter since.
  EXPECT_THAT(FindCdSamples(*file, 100), StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold

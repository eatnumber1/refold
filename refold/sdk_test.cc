// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sdk.h"

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "gtest/gtest.h"
#include "lzma_sdk/7zTypes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

TEST(SdkStatusTest, TellsUnsupportedFromDamaged) {
  EXPECT_THAT(SdkStatus(SZ_OK, "x"), IsOk());
  EXPECT_THAT(SdkStatus(SZ_ERROR_UNSUPPORTED, "x"),
              StatusIs(absl::StatusCode::kUnimplemented));
  EXPECT_THAT(SdkStatus(SZ_ERROR_NO_ARCHIVE, "x"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(SdkStatus(SZ_ERROR_MEM, "x"),
              StatusIs(absl::StatusCode::kResourceExhausted));
  for (SRes damaged : {SZ_ERROR_DATA, SZ_ERROR_CRC, SZ_ERROR_INPUT_EOF}) {
    EXPECT_THAT(SdkStatus(damaged, "x"), StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(Crc32Test, OfPiecesIsThatOfTheWhole) {
  // The check value of CRC-32, whose input is the nine digits.
  Crc32 crc;
  crc.Update(bedrock::BlobOf("1234"));
  crc.Update(bedrock::BlobOf("56789"));
  EXPECT_EQ(crc.value(), 0xCBF43926);
}

}  // namespace
}  // namespace refold

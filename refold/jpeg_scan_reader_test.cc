// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That it reads what a picture has is seen in jpeg_pack_test.cc.
#include "refold/jpeg_scan_reader.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_scan.h"
#include "refold/testonly/fake_jpeg.h"

namespace refold {
namespace {

using ::testing::Gt;

// The marker is asked for once more than there are bytes. What was read before
// is still in memory then, and must not be taken for more of the scan.
TEST(JpegScanReaderTest, NothingIsReadBehindTheEnd) {
  // 20 rows of one block between two markers.
  std::string file = MakeJpeg({.width = 8,
                               .height = 32'000,
                               .components = 1,
                               .quality = 97,
                               .noise = 20,
                               .restart_interval = 20});
  size_t headers_begin = file.find("\xFF\xDB");
  std::span<const uint8_t> headers =
      bedrock::BlobOf(file).subspan(headers_begin);
  ASSERT_OK_AND_ASSIGN(size_t size, Present(JpegHeadersSize(headers)));
  ASSERT_OK_AND_ASSIGN(JpegScan scan,
                       Present(ReadJpegHeaders(headers.first(size))));
  size_t begin = headers_begin + size;
  size_t cuts = 0;
  uint32_t rows = 0;
  for (size_t i = begin; i + 1 < file.size(); ++i) {
    if (file[i] != '\xFF' || file[i + 1] == '\0') continue;
    rows += 20;
    // It reads 64 KiB at once. What is behind the end is of the first of them.
    if (i < begin + (size_t{64} << 10) || cuts == 30) continue;
    ++cuts;
    MemoryBytes cut(file.substr(0, i));
    JpegScanReader reader(scan, cut, begin);
    JpegMcuRow row(scan.layout);
    for (uint32_t j = 0; j < rows; ++j) {
      ASSERT_OK_AND_ASSIGN(bool is_read, reader.ReadRow(row));
      ASSERT_TRUE(is_read) << j;
    }
    ASSERT_OK_AND_ASSIGN(bool is_read, reader.ReadRow(row));
    EXPECT_FALSE(is_read) << rows;
  }
  EXPECT_THAT(cuts, Gt(20U));
}

}  // namespace
}  // namespace refold

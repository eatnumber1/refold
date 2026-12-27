// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/content_type.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "bedrock/span_of.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

std::string_view NameOf(std::string_view front) {
  return ContentTypeOf(bedrock::BlobOf(front)).name;
}

TEST(ContentTypeTest, KnowsATypeByItsFirstBytes) {
  EXPECT_EQ(NameOf("7z\xBC\xAF\x27\x1C and more"), "7z");
  EXPECT_EQ(NameOf("fLa\x01"), "unknown");
  EXPECT_EQ(NameOf("PK\x03\x04"), "zip");
  EXPECT_EQ(NameOf("fLaC"), "flac");
}

TEST(ContentTypeTest, KnowsATypeByBytesFurtherIn) {
  std::vector<uint8_t> front(kContentTypeBytes);
  std::string_view signature = "CD001";
  absl::c_copy(signature, front.begin() + 32769);
  EXPECT_EQ(ContentTypeOf(front).name, "iso9660");
  EXPECT_EQ(ContentTypeOf(front).kind, "disc image");
  // One byte short of the signature's end.
  EXPECT_EQ(ContentTypeOf(std::span(front).first(32773)).name, "unknown");
}

// In packed data the sum of signed bytes is often close to 0, and then one or
// two digits where tar has its checksum are easily right.
TEST(ContentTypeTest, AChecksumOfTwoDigitsMakesNoTar) {
  std::vector<uint8_t> front(kTarHeaderBytes);
  absl::c_copy(bedrock::BlobOf("PK\x03\x04"), front.begin());
  front[148] = '0';
  front[149] = 0x80;
  // These make the sum 0, with 8 spaces for the checksum itself.
  front[200] = front[201] = front[202] = 0x80;
  front[203] = 256 - 34;
  EXPECT_EQ(ContentTypeOf(front).name, "zip");
  front[149] = '0';
  front[150] = 0x80;
  EXPECT_EQ(ContentTypeOf(front).name, "zip");
}

TEST(ContentTypeTest, TextHasNoControlCharactersButBlanks) {
  EXPECT_EQ(NameOf("a line\r\n\tof text, \xC3\xA9"), "text");
  EXPECT_EQ(NameOf("a \x01"), "unknown");
  EXPECT_EQ(NameOf(""), "unknown");
}

}  // namespace
}  // namespace refold

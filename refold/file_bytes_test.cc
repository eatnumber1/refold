// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_bytes.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

class FileBytesTest : public testing::TestWithParam<ReadFrom> {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "file_bytes"));
    path_ = root_ + "/file";
    for (int i = 0; text_.size() < 300'001; ++i) absl::StrAppend(&text_, i);
    ASSERT_THAT(bedrock::WriteStringToFile(path_, text_), IsOk());
  }

  std::string root_;
  std::string path_;
  std::string text_;
};

TEST_P(FileBytesTest, ReadsFromAnyOffset) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> file,
                       OpenFile(bedrock::DirFd::kCwd, path_, GetParam()));
  ASSERT_EQ(file->size(), text_.size());
  // Around a page, and around what one direct read takes.
  for (uint64_t offset : std::initializer_list<uint64_t>{0, 1, 4095, 4096, 4097,
                                                         262'143, 262'145}) {
    for (uint64_t size :
         std::initializer_list<uint64_t>{0, 1, 4096, 4097, 30'000}) {
      EXPECT_THAT(ReadText(*file, offset, size),
                  IsOkAndHolds(text_.substr(offset, size)))
          << offset << " " << size;
    }
  }
  EXPECT_THAT(ReadText(*file, 5, text_.size() - 5),
              IsOkAndHolds(text_.substr(5)));
}

TEST_P(FileBytesTest, FailsWhereTheFileBecameShorter) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> file,
                       OpenFile(bedrock::DirFd::kCwd, path_, GetParam()));
  ASSERT_THAT(bedrock::syscalls::truncate(path_, 5000), IsOk());
  EXPECT_THAT(ReadText(*file, 4990, 10), IsOkAndHolds(text_.substr(4990, 10)));
  // Within the last page, across the end, and past it.
  EXPECT_THAT(ReadText(*file, 5001, 10), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReadText(*file, 4990, 11), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReadText(*file, 9000, 1), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(FileBytesTest, OpensOnlyARegularFile) {
  EXPECT_THAT(OpenFile(bedrock::DirFd::kCwd, root_, GetParam()),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(OpenFile(bedrock::DirFd::kCwd, root_ + "/none", GetParam()),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_P(FileBytesTest, OpensAFileOfAFileSystemWithoutDirectReads) {
  EXPECT_THAT(OpenFile(bedrock::DirFd::kCwd, "/proc/version", GetParam()),
              IsOk());
}

INSTANTIATE_TEST_SUITE_P(FromBoth, FileBytesTest,
                         testing::Values(ReadFrom::kAnywhere, ReadFrom::kDisk));

}  // namespace
}  // namespace refold

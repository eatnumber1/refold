// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_pool.h"

#include <fcntl.h>

#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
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
#include "refold/file_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::SizeIs;

class FilePoolTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "file_pool"));
    for (int i = 0; i < 9; ++i) {
      ASSERT_THAT(bedrock::WriteStringToFile(absl::StrCat(root_, "/", i),
                                             absl::StrCat("file ", i)),
                  IsOk());
    }
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor directory,
                         bedrock::syscalls::openat(bedrock::DirFd::kCwd, root_,
                                                   O_RDONLY | O_DIRECTORY));
    pool_ = std::make_unique<FilePool>(std::move(directory), /*open_files=*/2);
    ASSERT_OK_AND_ASSIGN(before_, bedrock::ListDirectory("/proc/self/fd"));
  }
  void OpenAll() {
    for (int i = 0; i < 9; ++i) {
      ASSERT_OK_AND_ASSIGN(
          std::unique_ptr<const Bytes> file,
          pool_->Open(absl::StrCat(i),
                      i % 2 == 0 ? ReadFrom::kAnywhere : ReadFrom::kDisk));
      files_.push_back(std::move(file));
    }
  }

  std::string root_;
  absl_nullable std::unique_ptr<FilePool> pool_;
  std::vector<std::string> before_;
  std::vector<std::unique_ptr<const Bytes>> files_;
};

TEST_F(FilePoolTest, ReadsMoreFilesThanItKeepsOpen) {
  ASSERT_NO_FATAL_FAILURE(OpenAll());
  for (size_t round = 0; round < 2; ++round) {
    for (size_t i = 0; i < files_.size(); ++i) {
      EXPECT_THAT(ReadAll(*files_[i]), IsOkAndHolds(absl::StrCat("file ", i)));
      EXPECT_THAT(bedrock::ListDirectory("/proc/self/fd"),
                  IsOkAndHolds(SizeIs(before_.size() + 2)));
    }
  }
  files_.clear();
  EXPECT_THAT(bedrock::ListDirectory("/proc/self/fd"),
              IsOkAndHolds(SizeIs(before_.size())));
}

TEST_F(FilePoolTest, KeepsTheFileThatIsUsed) {
  ASSERT_NO_FATAL_FAILURE(OpenAll());
  ASSERT_THAT(ReadAll(*files_[0]), IsOk());
  ASSERT_THAT(ReadAll(*files_[1]), IsOk());
  ASSERT_THAT(ReadAll(*files_[0]), IsOk());
  // It takes the place of file 1.
  ASSERT_THAT(ReadAll(*files_[2]), IsOk());
  for (int i : {0, 1}) {
    ASSERT_THAT(bedrock::syscalls::unlink(absl::StrCat(root_, "/", i)), IsOk());
  }
  EXPECT_THAT(ReadAll(*files_[0]), IsOkAndHolds("file 0"));
  EXPECT_THAT(ReadAll(*files_[1]), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(FilePoolTest, FindsAFileThatChangedItsSize) {
  ASSERT_NO_FATAL_FAILURE(OpenAll());
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/0", "another file"), IsOk());
  EXPECT_THAT(ReadAll(*files_[0]), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(FilePoolTest, ChecksAFileEachTimeThatItIsOpened) {
  absl::Status status = absl::OkStatus();
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> file,
      pool_->Open("0", ReadFrom::kAnywhere, [&] { return status; }));
  EXPECT_THAT(ReadAll(*file), IsOk());
  status = absl::NotFoundError("Another file");
  EXPECT_THAT(pool_->Open("0", ReadFrom::kAnywhere, [&] { return status; }),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_NO_FATAL_FAILURE(OpenAll());
  EXPECT_THAT(ReadAll(*file), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(FilePoolTest, SeveralThreadsReadOneFile) {
  ASSERT_NO_FATAL_FAILURE(OpenAll());
  std::vector<std::thread> threads;
  for (size_t thread = 0; thread < 4; ++thread) {
    threads.emplace_back([&] {
      for (size_t i = 0; i < 500; ++i) {
        EXPECT_THAT(ReadAll(*files_[0]), IsOkAndHolds("file 0"));
      }
    });
  }
  for (std::thread &thread : threads) thread.join();
  // It is there once, however many opened it.
  EXPECT_THAT(bedrock::ListDirectory("/proc/self/fd"),
              IsOkAndHolds(SizeIs(before_.size() + 2)));
}

TEST_F(FilePoolTest, IsUsedByManyThreads) {
  ASSERT_NO_FATAL_FAILURE(OpenAll());
  std::vector<std::thread> threads;
  for (size_t thread = 0; thread < 4; ++thread) {
    threads.emplace_back([&, thread] {
      for (size_t i = 0; i < 500; ++i) {
        size_t file = (i * (thread + 1)) % files_.size();
        EXPECT_THAT(ReadAll(*files_[file]),
                    IsOkAndHolds(absl::StrCat("file ", file)));
      }
    });
  }
  for (std::thread &thread : threads) thread.join();
}

}  // namespace
}  // namespace refold

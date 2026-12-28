// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a tree can have that takes root to make: other owners, devices,
// trusted.* and security.* attributes, flags that lock a file, project ids, and
// fs-verity. It runs in guests (testonly/guest.bzl).
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fsverity.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/functions.h"
#include "refold/ingest.h"
#include "refold/materialize.h"
#include "refold/store.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::bedrock::DirFd;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr int kLocks = FS_IMMUTABLE_FL | FS_APPEND_FL;

absl::StatusOr<bedrock::FileDescriptor> OpenToRead(const std::string &path) {
  return bedrock::syscalls::openat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC);
}

absl::StatusOr<int> FlagsOf(const std::string &path) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenToRead(path));
  int flags = 0;
  RETURN_IF_ERROR(
      bedrock::syscalls::ioctl<FS_IOC_GETFLAGS>(file, &flags).status());
  return flags;
}

absl::Status SetFlagsOf(const std::string &path, int flags) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenToRead(path));
  return bedrock::syscalls::ioctl<FS_IOC_SETFLAGS>(file, &flags).status();
}

absl::Status Unlock(const std::string &path) {
  ASSIGN_OR_RETURN(int flags, FlagsOf(path));
  return SetFlagsOf(path, flags & ~kLocks);
}

// Of the file itself, also of a symbolic link.
absl::StatusOr<bedrock::FileDescriptor> OpenPath(const std::string &path) {
  return bedrock::syscalls::openat(DirFd::kCwd, path,
                                   O_PATH | O_NOFOLLOW | O_CLOEXEC);
}

absl::Status SetAttribute(const std::string &path, std::string_view name,
                          std::string_view value) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenPath(path));
  return bedrock::syscalls::setxattr(bedrock::ProcFdPath(file), name,
                                     bedrock::BlobOf(value), 0);
}

absl::StatusOr<std::string> AttributeOf(const std::string &path,
                                        std::string_view name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenPath(path));
  std::string value(256, '\0');
  ASSIGN_OR_RETURN(size_t size,
                   bedrock::syscalls::getxattr(bedrock::ProcFdPath(file), name,
                                               value.data(), value.size()));
  value.resize(size);
  return value;
}

class MaterializeRootTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_EQ(::geteuid(), 0) << "this test needs root";
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "root"));
    ASSERT_THAT(bedrock::MakeDirectory(At("")), IsOk());
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  // Else nobody can remove them.
  void TearDown() override {
    for (const std::string &name : locked_) {
      EXPECT_THAT(Unlock(At(name)), IsOk());
      // It is not there if the test failed before.
      EXPECT_THAT(bedrock::OkIfErrno(Unlock(Copy(name)), ENOENT), IsOk());
    }
    bedrock::RemoveAll(root_);
  }

  std::string At(std::string_view name) const {
    return absl::StrCat(root_, "/tree/", name);
  }
  std::string Copy(std::string_view name) const {
    return absl::StrCat(root_, "/copy/", name);
  }
  void Write(std::string_view name) {
    ASSERT_THAT(bedrock::WriteStringToFile(At(name), "some bytes"), IsOk());
  }
  void Own(std::string_view name, uid_t owner, gid_t group) {
    ASSERT_THAT(bedrock::syscalls::fchownat(DirFd::kCwd, At(name), owner, group,
                                            AT_SYMLINK_NOFOLLOW),
                IsOk());
  }
  void Lock(std::string_view name, int flag) {
    ASSERT_OK_AND_ASSIGN(int flags, FlagsOf(At(name)));
    ASSERT_THAT(SetFlagsOf(At(name), flags | flag), IsOk());
    locked_.emplace_back(name);
  }
  absl::StatusOr<MaterializedTree> IngestAndMaterialize() {
    ASSIGN_OR_RETURN(
        IngestedTree tree,
        IngestTree(*store_, root_ + "/tree", {.store_path = root_ + "/store"}));
    return MaterializeTree(*store_, tree.manifest, root_ + "/copy",
                           /*dry_run=*/false);
  }
  // Makes the copy, which must have all that `CompareTrees` looks at.
  void MakeCopy() {
    ASSERT_OK_AND_ASSIGN(MaterializedTree made, IngestAndMaterialize());
    EXPECT_THAT(made.differences, IsEmpty());
  }
  // Asks the kernel, and not the code that recorded both.
  void ExpectSameStat(std::string_view name) {
    ASSERT_OK_AND_ASSIGN(
        struct stat a,
        bedrock::syscalls::fstatat(DirFd::kCwd, At(name), AT_SYMLINK_NOFOLLOW));
    ASSERT_OK_AND_ASSIGN(struct stat b,
                         bedrock::syscalls::fstatat(DirFd::kCwd, Copy(name),
                                                    AT_SYMLINK_NOFOLLOW));
    EXPECT_EQ(a.st_mode, b.st_mode) << name;
    EXPECT_EQ(a.st_uid, b.st_uid) << name;
    EXPECT_EQ(a.st_gid, b.st_gid) << name;
    EXPECT_EQ(a.st_rdev, b.st_rdev) << name;
    EXPECT_EQ(a.st_mtim.tv_sec, b.st_mtim.tv_sec) << name;
    EXPECT_EQ(a.st_mtim.tv_nsec, b.st_mtim.tv_nsec) << name;
  }

  std::string root_;
  std::unique_ptr<Store> store_;
  std::vector<std::string> locked_;
};

TEST_F(MaterializeRootTest, GivesOwnersAndDevicesBack) {
  ASSERT_NO_FATAL_FAILURE(Write("setuid"));
  ASSERT_NO_FATAL_FAILURE(Own("setuid", 1234, 5678));
  ASSERT_THAT(bedrock::syscalls::fchmodat(DirFd::kCwd, At("setuid"), 06755, 0),
              IsOk());
  // The largest ids: the one above says "as it is" to chown.
  ASSERT_NO_FATAL_FAILURE(Write("large"));
  ASSERT_NO_FATAL_FAILURE(Own("large", 0xFFFFFFFE, 0xFFFFFFFE));
  ASSERT_THAT(bedrock::MakeDirectory(At("sticky")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Own("sticky", 7, 8));
  ASSERT_THAT(bedrock::syscalls::fchmodat(DirFd::kCwd, At("sticky"), 03777, 0),
              IsOk());
  ASSERT_THAT(bedrock::syscalls::symlinkat("nowhere", DirFd::kCwd, At("link")),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(Own("link", 9, 10));
  struct Device {
    std::string_view name;
    mode_t type;
    dev_t number;
  };
  // Overlayfs marks a removed file with the last one.
  const std::array kDevices = {
      Device{.name = "character", .type = S_IFCHR, .number = makedev(1, 3)},
      Device{.name = "block", .type = S_IFBLK, .number = makedev(259, 70'000)},
      Device{.name = "whiteout", .type = S_IFCHR, .number = 0}};
  for (const Device &device : kDevices) {
    ASSERT_THAT(bedrock::syscalls::mknodat(DirFd::kCwd, At(device.name),
                                           device.type | 0640, device.number),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(Own(device.name, 0, 6));
  }

  ASSERT_NO_FATAL_FAILURE(MakeCopy());
  for (std::string_view name : {"setuid", "large", "sticky", "link",
                                "character", "block", "whiteout"}) {
    ExpectSameStat(name);
  }
}

TEST_F(MaterializeRootTest, GivesTheAttributesOfRootBack) {
  // As linux/capability.h has the second version: CAP_NET_BIND_SERVICE, which
  // the program has at once.
  const std::array<uint32_t, 5> kCapability = {0x02000001, 1 << 10, 0, 0, 0};
  struct One {
    std::string_view file;
    std::string_view name;
    std::string value;
  };
  std::string capability(sizeof(kCapability), '\0');
  bedrock::Store(capability, kCapability);
  const std::array kAttributes = {
      One{.file = "file", .name = "trusted.any", .value = {"\0\xff\n", 3}},
      One{.file = "directory", .name = "trusted.overlay.opaque", .value = "y"},
      One{.file = "link", .name = "trusted.of_a_link", .value = "l"},
      // Which a change of the owner takes away.
      One{.file = "file", .name = "security.capability", .value = capability},
      // Samba keeps the access control list of Windows there.
      One{.file = "file", .name = "security.NTACL", .value = "\x04 any bytes"},
  };
  ASSERT_NO_FATAL_FAILURE(Write("file"));
  ASSERT_NO_FATAL_FAILURE(Own("file", 1234, 5678));
  ASSERT_THAT(bedrock::MakeDirectory(At("directory")), IsOk());
  ASSERT_THAT(bedrock::syscalls::symlinkat("nowhere", DirFd::kCwd, At("link")),
              IsOk());
  for (const One &one : kAttributes) {
    ASSERT_THAT(SetAttribute(At(one.file), one.name, one.value), IsOk())
        << one.name;
  }

  ASSERT_NO_FATAL_FAILURE(MakeCopy());
  for (const One &one : kAttributes) {
    ASSERT_OK_AND_ASSIGN(std::string value,
                         AttributeOf(Copy(one.file), one.name));
    EXPECT_EQ(value, one.value) << one.name;
  }
}

TEST_F(MaterializeRootTest, GivesLockedFilesBack) {
  ASSERT_NO_FATAL_FAILURE(Write("immutable"));
  ASSERT_NO_FATAL_FAILURE(Own("immutable", 1234, 5678));
  ASSERT_NO_FATAL_FAILURE(Write("append"));
  // Once one is locked, nothing can be made in it, and a locked file gets no
  // other name.
  ASSERT_THAT(bedrock::MakeDirectory(At("directory")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("directory/file"));
  ASSERT_THAT(bedrock::MakeDirectory(At("log")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("log/file"));
  ASSERT_THAT(bedrock::syscalls::linkat(DirFd::kCwd, At("immutable"),
                                        DirFd::kCwd, At("log/immutable"), 0),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(Lock("immutable", FS_IMMUTABLE_FL));
  ASSERT_NO_FATAL_FAILURE(Lock("append", FS_APPEND_FL));
  ASSERT_NO_FATAL_FAILURE(Lock("directory", FS_IMMUTABLE_FL));
  ASSERT_NO_FATAL_FAILURE(Lock("log", FS_APPEND_FL));

  ASSERT_NO_FATAL_FAILURE(MakeCopy());
  for (std::string_view name :
       {"immutable", "append", "directory", "directory/file", "log", "log/file",
        "log/immutable"}) {
    ASSERT_OK_AND_ASSIGN(int flags, FlagsOf(At(name)));
    ASSERT_OK_AND_ASSIGN(int copied, FlagsOf(Copy(name)));
    EXPECT_EQ(flags & kLocks, copied & kLocks) << name;
    ExpectSameStat(name);
  }
}

TEST_F(MaterializeRootTest, GivesTheProjectBack) {
  constexpr uint32_t kProject = 4242;
  ASSERT_NO_FATAL_FAILURE(Write("file"));
  {
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenToRead(At("file")));
    struct fsxattr extended = {};
    ASSERT_THAT(
        bedrock::syscalls::ioctl<FS_IOC_FSGETXATTR>(file, &extended).status(),
        IsOk());
    extended.fsx_projid = kProject;
    absl::Status status =
        bedrock::syscalls::ioctl<FS_IOC_FSSETXATTR>(file, &extended).status();
    if (!status.ok()) GTEST_SKIP() << status;
  }

  ASSERT_NO_FATAL_FAILURE(MakeCopy());
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenToRead(Copy("file")));
  struct fsxattr extended = {};
  ASSERT_THAT(
      bedrock::syscalls::ioctl<FS_IOC_FSGETXATTR>(file, &extended).status(),
      IsOk());
  EXPECT_EQ(extended.fsx_projid, kProject);
}

// A sealed file comes back with its bytes, and the difference is told.
TEST_F(MaterializeRootTest, SaysThatACopyIsNotSealed) {
  constexpr uint32_t kBlockSize = 4096;
  ASSERT_NO_FATAL_FAILURE(Write("sealed"));
  {
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                         OpenToRead(At("sealed")));
    struct fsverity_enable_arg verity = {};
    verity.version = 1;
    verity.hash_algorithm = FS_VERITY_HASH_ALG_SHA256;
    verity.block_size = kBlockSize;
    absl::Status status =
        bedrock::syscalls::ioctl_named(file, "FS_IOC_ENABLE_VERITY",
                                       FS_IOC_ENABLE_VERITY, &verity)
            .status();
    if (!status.ok()) GTEST_SKIP() << status;
  }

  ASSERT_OK_AND_ASSIGN(MaterializedTree made, IngestAndMaterialize());
  ASSERT_THAT(made.differences, SizeIs(1));
  EXPECT_EQ(made.differences[0].path, "./sealed");
  EXPECT_EQ(made.differences[0].what, "fs-verity digest");
  EXPECT_THAT(bedrock::ReadFileToString(Copy("sealed")),
              IsOkAndHolds("some bytes"));
}

}  // namespace
}  // namespace refold

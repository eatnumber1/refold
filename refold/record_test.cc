// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Not here, because they take root or a file system of their own: reflinks,
// fs-verity, trusted.* attributes, device nodes and several file systems.
#include "refold/record.h"

#include <fcntl.h>
#include <grp.h>
#include <linux/fs.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <ctime>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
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
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/directory.h"
#include "refold/store.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::bedrock::DirFd;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

class RecordTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        std::string directory,
        bedrock::MakeTempDirectory(testing::TempDir(), "record"));
    root_ = directory + "/tree";
    beside_ = directory + "/beside";
    ASSERT_THAT(bedrock::MakeDirectory(root_), IsOk());
  }

  std::string At(std::string_view name) const {
    return absl::StrCat(root_, "/", name);
  }
  void Write(std::string_view name, std::string_view text) {
    ASSERT_THAT(bedrock::WriteStringToFile(At(name), text), IsOk());
  }
  // So that any change moves its time, also where the clock is a slow one.
  void MakeOld(std::string_view name) {
    const std::array kTimes = {timespec{.tv_sec = 1, .tv_nsec = 0},
                               timespec{.tv_sec = 1, .tv_nsec = 0}};
    ASSERT_THAT(
        bedrock::syscalls::utimensat(DirFd::kCwd, At(name), kTimes.data(), 0),
        IsOk());
  }
  absl::StatusOr<Tree> Record(std::string outside = "") {
    auto keep = [&](const Bytes &bytes) -> absl::StatusOr<ObjectId> {
      ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
      kept_.push_back(text);
      RETURN_IF_ERROR(while_kept_(text));
      return IdOf(bytes);
    };
    return RecordTree(root_, keep,
                      {.written_by = "a test", .outside = std::move(outside)});
  }
  // The node of a name in the root.
  static const Tree::Node &NodeOf(const Tree &tree, std::string_view name) {
    const std::vector<Entry> &entries = tree.nodes[0].entries;
    auto entry = absl::c_find_if(
        entries, [&](const Entry &one) { return one.name == name; });
    EXPECT_NE(entry, entries.end()) << name;
    return tree.nodes[entry == entries.end() ? 0 : entry->inode - 1];
  }
  static const Inode &InodeAt(const Tree &tree, std::string_view name) {
    return NodeOf(tree, name).inode;
  }

  std::string root_;
  std::string beside_;
  std::vector<std::string> kept_;
  // Called with the contents of each file while it is kept.
  std::function<absl::Status(std::string_view)> while_kept_ =
      [](std::string_view) { return absl::OkStatus(); };
};

TEST_F(RecordTest, HasEveryNameInTheOrderOfAManifest) {
  ASSERT_THAT(bedrock::MakeDirectory(At("b")), IsOk());
  ASSERT_THAT(bedrock::MakeDirectory(At("a")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("a/z", "in a"));
  ASSERT_NO_FATAL_FAILURE(Write("b/\xff not UTF-8\n", "in b"));
  ASSERT_NO_FATAL_FAILURE(Write("c", "in the root"));
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  ASSERT_THAT(tree.nodes, SizeIs(6));
  auto is = [](std::string_view name, uint64_t inode) {
    return AllOf(Field(&Entry::name, name), Field(&Entry::inode, inode));
  };
  EXPECT_THAT(tree.nodes[0].entries,
              ElementsAre(is("a", 2), is("b", 3), is("c", 4)));
  EXPECT_THAT(tree.nodes[1].entries, ElementsAre(is("z", 5)));
  EXPECT_THAT(tree.nodes[2].entries, ElementsAre(is("\xff not UTF-8\n", 6)));
  EXPECT_THAT(kept_, ElementsAre("in the root", "in a", "in b"));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("in b")));
  EXPECT_EQ(tree.nodes[5].inode.content, id);

  // The order in which the directory is listed.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> listed,
                       NamesIn(DirFd::kCwd, root_));
  for (const Entry &entry : tree.nodes[0].entries) {
    ASSERT_LT(entry.place, listed.size());
    EXPECT_EQ(listed[entry.place], entry.name);
  }
  EXPECT_EQ(tree.info.written_by, "a test");
  ASSERT_THAT(tree.info.file_systems, SizeIs(1));
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor root,
      bedrock::syscalls::openat(DirFd::kCwd, root_, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs statfs, bedrock::syscalls::fstatfs(root));
  EXPECT_EQ(tree.info.file_systems[0].type, statfs.f_type);
  EXPECT_NE(tree.info.file_systems[0].name, "");
  EXPECT_THAT(tree.info.file_systems[0].options, testing::StartsWith("rw"));
  EXPECT_THAT(EncodeManifest(tree), IsOk());
}

TEST_F(RecordTest, TheSameTreeGivesTheSameManifest) {
  ASSERT_THAT(bedrock::MakeDirectory(At("a")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("a/file", "some bytes"));
  ASSERT_OK_AND_ASSIGN(Tree first, Record());
  ASSERT_OK_AND_ASSIGN(std::string manifest, EncodeManifest(first));
  ASSERT_OK_AND_ASSIGN(Tree second, Record());
  EXPECT_THAT(EncodeManifest(second), IsOkAndHolds(manifest));
}

TEST_F(RecordTest, HasWhatStatSays) {
  constexpr mode_t kMode = 07421;
  ASSERT_NO_FATAL_FAILURE(Write("file", "12345"));
  // Before 1970.
  const std::array kTimes = {timespec{.tv_sec = 1'000'000'000, .tv_nsec = 1},
                             timespec{.tv_sec = -5, .tv_nsec = 999'999'999}};
  ASSERT_THAT(
      bedrock::syscalls::utimensat(DirFd::kCwd, At("file"), kTimes.data(), 0),
      IsOk());
  ASSERT_THAT(bedrock::syscalls::fchmodat(DirFd::kCwd, At("file"), kMode, 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx stat, bedrock::syscalls::statx(
                                              DirFd::kCwd, At("file"), 0,
                                              STATX_BASIC_STATS | STATX_BTIME));
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  const Inode &inode = InodeAt(tree, "file");
  EXPECT_EQ(inode.mode, S_IFREG | kMode);
  EXPECT_EQ(inode.owner, ::geteuid());
  EXPECT_EQ(inode.group, stat.stx_gid);
  EXPECT_EQ(inode.size, 5);
  EXPECT_EQ(inode.links, 1);
  EXPECT_EQ(inode.accessed,
            (TimeStamp{.seconds = 1'000'000'000, .nanoseconds = 1}));
  EXPECT_EQ(inode.modified,
            (TimeStamp{.seconds = -5, .nanoseconds = 999'999'999}));
  EXPECT_EQ(inode.changed, (TimeStamp{.seconds = stat.stx_ctime.tv_sec,
                                      .nanoseconds = stat.stx_ctime.tv_nsec}));
  if ((stat.stx_mask & STATX_BTIME) != 0) {
    EXPECT_EQ(inode.born, (TimeStamp{.seconds = stat.stx_btime.tv_sec,
                                     .nanoseconds = stat.stx_btime.tv_nsec}));
  } else {
    EXPECT_EQ(inode.born, std::nullopt);
  }
  const passwd *owner = ::getpwuid(::geteuid());
  EXPECT_EQ(inode.owner_name, owner == nullptr ? "" : owner->pw_name);
  const group *group = ::getgrgid(stat.stx_gid);
  EXPECT_EQ(inode.group_name, group == nullptr ? "" : group->gr_name);
  EXPECT_EQ(inode.number, stat.stx_ino);
  EXPECT_FALSE(inode.data.has_value());

  // Reading it was no access. Its blocks may be allocated only then.
  ASSERT_OK_AND_ASSIGN(stat, bedrock::syscalls::statx(DirFd::kCwd, At("file"),
                                                      0, STATX_BASIC_STATS));
  EXPECT_EQ(stat.stx_atime.tv_sec, 1'000'000'000);
  EXPECT_EQ(inode.blocks, stat.stx_blocks);
}

TEST_F(RecordTest, HasEveryTypeThatTakesNoRoot) {
  ASSERT_THAT(
      bedrock::syscalls::symlinkat("no \xfe target", DirFd::kCwd, At("link")),
      IsOk());
  ASSERT_THAT(
      bedrock::syscalls::mknodat(DirFd::kCwd, At("fifo"), S_IFIFO | 0600, 0),
      IsOk());
  ASSERT_THAT(
      bedrock::syscalls::mknodat(DirFd::kCwd, At("socket"), S_IFSOCK | 0600, 0),
      IsOk());
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  EXPECT_TRUE(S_ISLNK(InodeAt(tree, "link").mode));
  EXPECT_EQ(InodeAt(tree, "link").target, "no \xfe target");
  EXPECT_TRUE(S_ISFIFO(InodeAt(tree, "fifo").mode));
  EXPECT_TRUE(S_ISSOCK(InodeAt(tree, "socket").mode));
  EXPECT_THAT(tree.info.not_looked_for, Contains(HasSubstr("inode flags")));
  EXPECT_THAT(EncodeManifest(tree), IsOk());
}

TEST_F(RecordTest, AFileWithSeveralNamesIsKeptOnce) {
  ASSERT_NO_FATAL_FAILURE(Write("a", "once"));
  ASSERT_THAT(
      bedrock::syscalls::linkat(DirFd::kCwd, At("a"), DirFd::kCwd, At("b"), 0),
      IsOk());
  ASSERT_THAT(
      bedrock::syscalls::linkat(DirFd::kCwd, At("a"), DirFd::kCwd, beside_, 0),
      IsOk());
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  EXPECT_THAT(tree.nodes, SizeIs(2));
  EXPECT_EQ(&NodeOf(tree, "a"), &NodeOf(tree, "b"));
  // One of them is outside the tree.
  EXPECT_EQ(InodeAt(tree, "a").links, 3);
  EXPECT_THAT(kept_, ElementsAre("once"));
}

TEST_F(RecordTest, HasTheAttributesOfFilesAndDirectories) {
  ASSERT_NO_FATAL_FAILURE(Write("file", ""));
  ASSERT_THAT(bedrock::MakeDirectory(At("directory")), IsOk());
  const std::string kValue("\0\xff\n", 3);
  for (std::string_view name : {"file", "directory"}) {
    ASSERT_THAT(bedrock::syscalls::setxattr(At(name), "user.b",
                                            bedrock::BlobOf(kValue), 0),
                IsOk());
    ASSERT_THAT(bedrock::syscalls::setxattr(At(name), "user.a", {}, 0), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  for (std::string_view name : {"file", "directory"}) {
    std::vector<Attribute> attributes = InodeAt(tree, name).attributes;
    // A machine may give every file a label.
    std::erase_if(attributes, [](const Attribute &attribute) {
      return !attribute.name.starts_with("user.");
    });
    EXPECT_THAT(attributes,
                ElementsAre(Attribute{.name = "user.a", .value = ""},
                            Attribute{.name = "user.b", .value = kValue}))
        << name;
  }
}

TEST_F(RecordTest, HasTheFlagsOfFilesAndDirectories) {
  ASSERT_NO_FATAL_FAILURE(Write("file", ""));
  ASSERT_THAT(bedrock::MakeDirectory(At("directory")), IsOk());
  for (std::string_view name : {"file", "directory"}) {
    ASSERT_OK_AND_ASSIGN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(DirFd::kCwd, At(name), O_RDONLY));
    int flags = 0;
    if (!bedrock::syscalls::ioctl<FS_IOC_GETFLAGS>(file, &flags).ok()) {
      GTEST_SKIP() << "The file system of the test has no flags";
    }
    flags |= FS_NODUMP_FL;
    ASSERT_THAT(bedrock::syscalls::ioctl<FS_IOC_SETFLAGS>(file, &flags),
                IsOk());
    ASSERT_THAT(bedrock::syscalls::ioctl<FS_IOC_GETFLAGS>(file, &flags),
                IsOk());
    struct fsxattr extended = {};
    bool has_extended =
        bedrock::syscalls::ioctl<FS_IOC_FSGETXATTR>(file, &extended).ok();
    ASSERT_OK_AND_ASSIGN(Tree tree, Record());
    EXPECT_EQ(InodeAt(tree, name).flags, static_cast<uint32_t>(flags)) << name;
    EXPECT_NE(flags & FS_NODUMP_FL, 0);
    ASSERT_EQ(InodeAt(tree, name).extended_flags.has_value(), has_extended);
    if (has_extended) {
      ASSERT_OK_AND_ASSIGN(auto recorded,
                           Present(InodeAt(tree, name).extended_flags));
      EXPECT_EQ(recorded.flags, extended.fsx_xflags);
      EXPECT_NE(extended.fsx_xflags & FS_XFLAG_NODUMP, 0U);
    }
  }
}

TEST_F(RecordTest, SaysWhetherItCouldSeeTrustedAttributes) {
  ASSERT_NO_FATAL_FAILURE(Write("file", ""));
  bool may_see =
      bedrock::syscalls::setxattr(At("file"), "trusted.t", {}, 0).ok();
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  auto note = Contains(HasSubstr("trusted.*"));
  if (may_see) {
    EXPECT_THAT(tree.info.not_looked_for, testing::Not(note));
    EXPECT_THAT(InodeAt(tree, "file").attributes,
                Contains(Field(&Attribute::name, "trusted.t")));
  } else {
    EXPECT_THAT(tree.info.not_looked_for, note);
  }
}

// What was allocated and never written looks like data once it was read.
TEST_F(RecordTest, AllocatedSpaceIsAHoleEachTime) {
  constexpr off_t kMiB = off_t{1} << 20;
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       bedrock::syscalls::openat(DirFd::kCwd, At("file"),
                                                 O_WRONLY | O_CREAT, 0600));
  absl::Status status = bedrock::syscalls::fallocate(file, 0, 0, 4 * kMiB);
  if (!status.ok()) GTEST_SKIP() << status;
  ASSERT_THAT(bedrock::syscalls::pwrite(file, "x", 1, kMiB), IsOk());
  ASSERT_OK_AND_ASSIGN(Tree first, Record());
  ASSERT_OK_AND_ASSIGN(Tree second, Record());
  EXPECT_EQ(InodeAt(first, "file"), InodeAt(second, "file"));
  ASSERT_OK_AND_ASSIGN(std::vector<Stretch> data,
                       Present(InodeAt(first, "file").data));
  ASSERT_THAT(data, SizeIs(1));
  EXPECT_EQ(data.front().offset, kMiB);
}

TEST_F(RecordTest, HasTheHoles) {
  constexpr off_t kMiB = off_t{1} << 20;
  constexpr uint64_t kSize = 3 * kMiB;
  for (std::string_view name : {"middle", "empty"}) {
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                         bedrock::syscalls::openat(DirFd::kCwd, At(name),
                                                   O_WRONLY | O_CREAT, 0600));
    ASSERT_THAT(bedrock::syscalls::ftruncate(file, kSize), IsOk());
    if (name == "middle") {
      ASSERT_THAT(bedrock::syscalls::pwrite(file, "x", 1, kMiB), IsOk());
    }
  }
  ASSERT_OK_AND_ASSIGN(Tree tree, Record());
  EXPECT_THAT(InodeAt(tree, "empty").data, testing::Optional(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(std::vector<Stretch> stretches,
                       Present(InodeAt(tree, "middle").data));
  ASSERT_THAT(stretches, SizeIs(1));
  Stretch data = stretches.front();
  EXPECT_EQ(data.offset, kMiB);
  EXPECT_LT(data.size, kMiB);
  // The contents have them as zeros.
  EXPECT_THAT(kept_, testing::Each(SizeIs(kSize)));
  EXPECT_THAT(EncodeManifest(tree), IsOk());
}

TEST_F(RecordTest, APathMayBeLongerThanTheKernelTakes) {
  constexpr int kDepth = 20;
  const std::string kName(250, 'n');
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor directory,
      bedrock::syscalls::openat(DirFd::kCwd, root_, O_RDONLY | O_DIRECTORY));
  std::vector<bedrock::FileDescriptor> directories;
  directories.push_back(std::move(directory));
  for (int i = 0; i < kDepth; ++i) {
    ASSERT_THAT(bedrock::syscalls::mkdirat(directories.back(), kName, 0700),
                IsOk());
    ASSERT_OK_AND_ASSIGN(directory,
                         bedrock::syscalls::openat(directories.back(), kName,
                                                   O_RDONLY | O_DIRECTORY));
    directories.push_back(std::move(directory));
  }
  EXPECT_THAT(Record(), IsOkAndHolds(Field(&Tree::nodes, SizeIs(kDepth + 1))));
  // Whoever removes the test's directory may not take such a path either.
  for (; directories.size() > 1; directories.pop_back()) {
    ASSERT_THAT(bedrock::syscalls::unlinkat(directories[directories.size() - 2],
                                            kName, AT_REMOVEDIR),
                IsOk());
  }
}

TEST_F(RecordTest, FailsIfAFileChangesWhileItIsRead) {
  ASSERT_THAT(bedrock::MakeDirectory(At("in")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("in/file", "before"));
  while_kept_ = [&](std::string_view) {
    return bedrock::WriteStringToFile(At("in/file"), "changed");
  };
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted,
                                 testing::StartsWith("./in/file: ")));
}

// Neither is damage, nor a name that was never there.
TEST_F(RecordTest, AFileThatIsCutOrRemovedHasChanged) {
  ASSERT_NO_FATAL_FAILURE(Write("a", "a"));
  ASSERT_NO_FATAL_FAILURE(Write("b", "b"));
  while_kept_ = [&](std::string_view) {
    return bedrock::syscalls::unlinkat(DirFd::kCwd, At("b"), 0);
  };
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted,
                                 testing::StartsWith("./b: ")));
  while_kept_ = [&](std::string_view) -> absl::Status {
    RETURN_IF_ERROR(bedrock::syscalls::truncate(At("a"), 0));
    return absl::DataLossError("A file became shorter");
  };
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted,
                                 testing::StartsWith("./a: ")));
}

TEST_F(RecordTest, FailsIfAFileChangesBeforeItsNextName) {
  ASSERT_NO_FATAL_FAILURE(Write("a", "a"));
  ASSERT_NO_FATAL_FAILURE(Write("b", "b"));
  ASSERT_THAT(
      bedrock::syscalls::linkat(DirFd::kCwd, At("a"), DirFd::kCwd, At("c"), 0),
      IsOk());
  while_kept_ = [&](std::string_view text) {
    return text == "b" ? bedrock::WriteStringToFile(At("a"), "changed")
                       : absl::OkStatus();
  };
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted,
                                 testing::StartsWith("./c: ")));
}

TEST_F(RecordTest, FailsIfAFileChangesAfterItWasRead) {
  ASSERT_NO_FATAL_FAILURE(Write("a", "a"));
  ASSERT_NO_FATAL_FAILURE(Write("b", "b"));
  while_kept_ = [&](std::string_view text) {
    return text == "b" ? bedrock::WriteStringToFile(At("a"), "changed")
                       : absl::OkStatus();
  };
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted,
                                 testing::StartsWith("./a: ")));
}

TEST_F(RecordTest, FailsIfAFileMovesToADirectoryThatWasRead) {
  ASSERT_THAT(bedrock::MakeDirectory(At("a")), IsOk());
  ASSERT_THAT(bedrock::MakeDirectory(At("b")), IsOk());
  ASSERT_THAT(bedrock::MakeDirectory(At("b/in")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("b/file", "in b"));
  ASSERT_NO_FATAL_FAILURE(Write("b/in/moves", "moves"));
  ASSERT_NO_FATAL_FAILURE(MakeOld("a"));
  while_kept_ = [&](std::string_view text) {
    return text == "in b"
               ? bedrock::syscalls::renameat2(DirFd::kCwd, At("b/in/moves"),
                                              DirFd::kCwd, At("a/moves"), 0)
               : absl::OkStatus();
  };
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted));
}

TEST_F(RecordTest, FailsIfADirectoryChanges) {
  // While it is read, and between when it is found and when it is read.
  for (std::string_view name : {"new", "in/new"}) {
    ASSERT_NO_FATAL_FAILURE(SetUp());
    ASSERT_THAT(bedrock::MakeDirectory(At("in")), IsOk());
    ASSERT_NO_FATAL_FAILURE(Write("last", ""));
    ASSERT_NO_FATAL_FAILURE(MakeOld("in"));
    ASSERT_NO_FATAL_FAILURE(MakeOld("."));
    while_kept_ = [this, name](std::string_view) {
      return bedrock::WriteStringToFile(At(name), "");
    };
    EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kAborted)) << name;
  }
}

TEST_F(RecordTest, FailsIfAFileCannotBeKept) {
  ASSERT_NO_FATAL_FAILURE(Write("a", "a"));
  while_kept_ = [&](std::string_view) {
    return absl::ResourceExhaustedError("full");
  };
  EXPECT_THAT(Record(),
              StatusIs(absl::StatusCode::kResourceExhausted, "./a: full"));
}

// Its files say that they have no bytes.
TEST_F(RecordTest, FailsForAFileWithMoreBytesThanItSays) {
  root_ = "/proc/sys/kernel/random";
  EXPECT_THAT(Record(), StatusIs(absl::StatusCode::kDataLoss,
                                 HasSubstr("more bytes than its size")));
}

TEST_F(RecordTest, RefusesATreeWithTheStoreInIt) {
  ASSERT_THAT(bedrock::MakeDirectory(At("in")), IsOk());
  ASSERT_THAT(bedrock::MakeDirectory(At("in/store")), IsOk());
  EXPECT_THAT(Record(At("in/store")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::StartsWith("./in/store: ")));
  EXPECT_THAT(Record(root_), StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold

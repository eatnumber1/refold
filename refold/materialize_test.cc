// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Not here, because they take root: other owners, trusted.* attributes and the
// flags that lock a file.
#include "refold/materialize.h"

#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd_raw.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/compare_trees.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/ingest.h"
#include "refold/store.h"

namespace refold {
namespace {

// Of the calls of utimensat, the one that does not set the times that it was
// given, and fails. 1 is the next one, and 0 is none.
int bad_utimensat = 0;

}  // namespace
}  // namespace refold

// In place of that of the C library, for the whole program.
extern "C" int utimensat(int directory, const char *path,
                         const struct timespec times[2], int flags) noexcept {
  bool is_bad = refold::bad_utimensat == 1;
  if (refold::bad_utimensat > 0) --refold::bad_utimensat;
  const std::array kOther = {timespec{.tv_sec = 1, .tv_nsec = 0},
                             timespec{.tv_sec = 1, .tv_nsec = 0}};
  auto result = static_cast<int>(::syscall(
      SYS_utimensat, directory, path, is_bad ? kOther.data() : times, flags));
  if (!is_bad) return result;
  errno = EIO;
  return -1;
}

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::bedrock::DirFd;
using ::testing::AnyOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Lt;

// Whether there was a file at `path` whenever a Watcher's object was read.
struct Seen {
  std::string path;
  std::set<bool> was_there;
};

// Makes its parameters.
class Watcher : public Function {
 public:
  explicit Watcher(Seen &seen) : seen_(seen) {}
  std::string_view name() const override { return "watcher"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs /*inputs*/) const override {
    return std::make_unique<Watched>(seen_, parameters);
  }

 private:
  class Watched : public Bytes {
   public:
    Watched(Seen &seen, std::string_view text)
        : seen_(seen), bytes_(InMemory(text)) {}
    uint64_t size() const override { return bytes_->size(); }
    absl::Status ReadAt(uint64_t offset,
                        std::span<uint8_t> out) const override {
      seen_.was_there.insert(
          bedrock::syscalls::fstatat(DirFd::kCwd, seen_.path).ok());
      return bytes_->ReadAt(offset, out);
    }

   private:
    Seen &seen_;
    std::unique_ptr<const Bytes> bytes_;
  };

  Seen &seen_;
};

class MaterializeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "materialize"));
    ASSERT_THAT(bedrock::MakeDirectory(At("")), IsOk());
    Functions functions = AllFunctions(root_);
    functions.Add(std::make_unique<Watcher>(seen_));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", std::move(functions)));
  }

  std::string At(std::string_view name) const {
    return absl::StrCat(root_, "/tree/", name);
  }
  std::string Copy(std::string_view name) const {
    return absl::StrCat(root_, "/copy/", name);
  }
  void Write(std::string_view name, std::string_view text) {
    ASSERT_THAT(bedrock::WriteStringToFile(At(name), text), IsOk());
  }
  void SetTimes(std::string_view name, time_t seconds) {
    const std::array kTimes = {timespec{.tv_sec = seconds, .tv_nsec = 1},
                               timespec{.tv_sec = -seconds, .tv_nsec = 2}};
    ASSERT_THAT(bedrock::syscalls::utimensat(
                    DirFd::kCwd, At(name), kTimes.data(), AT_SYMLINK_NOFOLLOW),
                IsOk());
  }
  absl::StatusOr<ObjectId> Ingest() {
    ASSIGN_OR_RETURN(
        IngestedTree tree,
        IngestTree(*store_, root_ + "/tree", {.store_path = root_ + "/store"}));
    return tree.manifest;
  }
  absl::StatusOr<MaterializedTree> Materialize(const ObjectId &manifest,
                                               bool dry_run = false) {
    return MaterializeTree(*store_, manifest, root_ + "/copy", dry_run);
  }

  static Difference Is(std::string path, std::string what) {
    return {.path = std::move(path), .what = std::move(what)};
  }
  // One of ours, whose bytes the store has.
  Inode FileWith(std::string_view text) {
    Inode file;
    file.mode = S_IFREG | 0644;
    file.owner = ::geteuid();
    file.group = ::getegid();
    file.links = 1;
    file.size = text.size();
    file.content = ValueOrFailure(store_->Put(*InMemory(text)));
    return file;
  }
  // A tree that has only `file`, as "file" and, for two names, "file2".
  absl::StatusOr<MaterializedTree> MaterializeOne(const Inode &file,
                                                  int names = 1) {
    Tree tree;
    tree.info.file_systems.resize(1);
    tree.info.not_looked_for = {"something"};
    Inode directory = FileWith("");
    directory.mode = S_IFDIR | 0755;
    directory.content.reset();
    tree.nodes = {{.inode = directory,
                   .entries = {{.name = "file", .inode = 2, .place = 0}}},
                  {.inode = file, .entries = {}}};
    if (names == 2) {
      tree.nodes[0].entries.push_back(
          {.name = "file2", .inode = 2, .place = 1});
    }
    ASSIGN_OR_RETURN(std::string text, EncodeManifest(tree));
    ASSIGN_OR_RETURN(ObjectId manifest, store_->Put(*InMemory(text)));
    ASSIGN_OR_RETURN(MaterializedTree made, Materialize(manifest));
    // A machine with SELinux gives every file a label, which is not recorded
    // here.
    std::erase_if(made.differences, [](const Difference &one) {
      return one.what == "attribute security.selinux";
    });
    return made;
  }

  std::string root_;
  Seen seen_;
  std::unique_ptr<Store> store_;
};

TEST_F(MaterializeTest, GivesTheWholeTreeBack) {
  ASSERT_THAT(bedrock::MakeDirectory(At("a")), IsOk());
  ASSERT_THAT(bedrock::MakeDirectory(At("a/in")), IsOk());
  ASSERT_THAT(bedrock::MakeDirectory(At("empty")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("a/in/\xff\n", "some bytes"));
  ASSERT_NO_FATAL_FAILURE(Write("a/nothing", ""));
  ASSERT_THAT(bedrock::syscalls::linkat(DirFd::kCwd, At("a/in/\xff\n"),
                                        DirFd::kCwd, At("a/twice"), 0),
              IsOk());
  ASSERT_THAT(
      bedrock::syscalls::symlinkat("no \xfe target", DirFd::kCwd, At("link")),
      IsOk());
  ASSERT_THAT(
      bedrock::syscalls::mknodat(DirFd::kCwd, At("fifo"), S_IFIFO | 0600, 0),
      IsOk());
  ASSERT_THAT(
      bedrock::syscalls::mknodat(DirFd::kCwd, At("socket"), S_IFSOCK | 0600, 0),
      IsOk());
  for (std::string_view name : {"a", "a/nothing"}) {
    ASSERT_THAT(bedrock::syscalls::setxattr(At(name), "user.x",
                                            bedrock::BlobOf("value"), 0),
                IsOk());
  }
  // Read-only to us too, and a program of ours that anyone runs as us.
  ASSERT_THAT(bedrock::syscalls::fchmodat(DirFd::kCwd, At("a/nothing"),
                                          S_ISUID | 0555, 0),
              IsOk());
  ASSERT_THAT(bedrock::syscalls::fchmodat(DirFd::kCwd, At("a/in"), 0555, 0),
              IsOk());
  // The directories last: what is made in them changes their times.
  time_t seconds = 1'000;
  for (std::string_view name : {"a/in/\xff\n", "a/nothing", "a/in", "a", "link",
                                "fifo", "socket", "empty", ""}) {
    ASSERT_NO_FATAL_FAILURE(SetTimes(name, ++seconds));
  }

  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
  EXPECT_EQ(made.inodes, 9);
  EXPECT_EQ(made.bytes, 10);

  // Not by our own comparison.
  EXPECT_THAT(bedrock::ReadFileToString(Copy("a/twice")),
              IsOkAndHolds("some bytes"));
  ASSERT_OK_AND_ASSIGN(struct stat stat,
                       bedrock::syscalls::fstatat(DirFd::kCwd, Copy("a")));
  EXPECT_EQ(stat.st_mtim.tv_sec, -1'004);
  EXPECT_EQ(stat.st_mtim.tv_nsec, 2);
  ASSERT_OK_AND_ASSIGN(
      stat, bedrock::syscalls::fstatat(DirFd::kCwd, Copy("a/nothing")));
  EXPECT_EQ(stat.st_mode, S_IFREG | S_ISUID | 0555);
  ASSERT_OK_AND_ASSIGN(
      stat, bedrock::syscalls::fstatat(DirFd::kCwd, Copy("a/twice")));
  EXPECT_EQ(stat.st_nlink, 2);
  // Reading it back was no access either, of a link too.
  ASSERT_OK_AND_ASSIGN(stat,
                       bedrock::syscalls::fstatat(DirFd::kCwd, Copy("link"),
                                                  AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(stat.st_atim.tv_sec, 1'005);
  EXPECT_EQ(stat.st_mtim.tv_sec, -1'005);

  // Whoever removes the test's directory may not write there.
  for (const std::string &path : {At("a/in"), Copy("a/in")}) {
    ASSERT_THAT(bedrock::syscalls::fchmodat(DirFd::kCwd, path, 0755, 0),
                IsOk());
  }
}

TEST_F(MaterializeTest, KeepsTheHoles) {
  constexpr off_t kMiB = off_t{1} << 20;
  // Data in the middle of a block of the copy, across two of them, and none.
  constexpr std::array kData = {3 * kMiB, 5 * kMiB - 1, 5 * kMiB};
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       bedrock::syscalls::openat(DirFd::kCwd, At("file"),
                                                 O_WRONLY | O_CREAT, 0600));
  ASSERT_THAT(bedrock::syscalls::ftruncate(file, 9 * kMiB), IsOk());
  for (off_t offset : kData) {
    ASSERT_THAT(bedrock::syscalls::pwrite(file, "x", 1, offset), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
  ASSERT_OK_AND_ASSIGN(struct stat stat,
                       bedrock::syscalls::fstatat(DirFd::kCwd, Copy("file")));
  EXPECT_EQ(stat.st_size, 9 * kMiB);
  EXPECT_LT(stat.st_blocks * 512, kMiB);
}

TEST_F(MaterializeTest, GivesTheFlagsBack) {
  ASSERT_THAT(bedrock::MakeDirectory(At("directory")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("directory/file", "x"));
  for (std::string_view name : {"directory", "directory/file"}) {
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
  }
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
  for (std::string_view name : {"directory", "directory/file"}) {
    ASSERT_OK_AND_ASSIGN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(DirFd::kCwd, Copy(name), O_RDONLY));
    int flags = 0;
    ASSERT_THAT(bedrock::syscalls::ioctl<FS_IOC_GETFLAGS>(file, &flags),
                IsOk());
    EXPECT_NE(flags & FS_NODUMP_FL, 0) << name;
  }
}

// What a file gets from the directory that the tree is made in is no part of
// the tree.
TEST_F(MaterializeTest, GivesTheAccessControlListsBack) {
  // As Linux has them: a version, and for each entry a tag, rights and an id.
  auto list_for = [](uint32_t user) {
    struct Item {
      uint16_t tag;
      uint16_t rights;
      uint32_t id;
    };
    const std::array kItems = {
        Item{.tag = 0x01, .rights = 7, .id = 0xFFFFFFFF},
        Item{.tag = 0x02, .rights = 4, .id = user},
        Item{.tag = 0x04, .rights = 0, .id = 0xFFFFFFFF},
        Item{.tag = 0x10, .rights = 4, .id = 0xFFFFFFFF},
        Item{.tag = 0x20, .rights = 0, .id = 0xFFFFFFFF}};
    std::array<char, sizeof(uint32_t) + sizeof(kItems)> bytes{};
    bedrock::Store(bytes, uint32_t{2});
    bedrock::Store(std::span<char>(bytes).subspan(sizeof(uint32_t)), kItems);
    return std::string(bytes.begin(), bytes.end());
  };
  constexpr std::string_view kDefault = "system.posix_acl_default";
  absl::Status status = bedrock::syscalls::setxattr(
      At(""), kDefault, bedrock::BlobOf(list_for(77)), 0);
  if (!status.ok()) GTEST_SKIP() << status;
  // They get a list of their own from the root.
  ASSERT_THAT(bedrock::MakeDirectory(At("directory")), IsOk());
  ASSERT_NO_FATAL_FAILURE(Write("directory/file", "x"));
  ASSERT_THAT(bedrock::MakeDirectory(root_ + "/copy"), IsOk());
  ASSERT_THAT(bedrock::syscalls::setxattr(root_ + "/copy", kDefault,
                                          bedrock::BlobOf(list_for(88)), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());

  // And a tree without any gets none.
  ASSERT_NO_FATAL_FAILURE(SetUp());
  ASSERT_NO_FATAL_FAILURE(Write("file", "x"));
  ASSERT_THAT(bedrock::MakeDirectory(root_ + "/copy"), IsOk());
  ASSERT_THAT(bedrock::syscalls::setxattr(root_ + "/copy", kDefault,
                                          bedrock::BlobOf(list_for(88)), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
}

// Bytes count for more than the map of holes.
// Has `size` bytes of `name` at `offset` share those of `from` at
// `from_offset`.
absl::Status Clone(const std::string &from, uint64_t from_offset, uint64_t size,
                   const std::string &to, uint64_t offset) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor source,
      bedrock::syscalls::openat(DirFd::kCwd, from, O_RDONLY | O_CLOEXEC));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::openat(
                       DirFd::kCwd, to, O_WRONLY | O_CREAT | O_CLOEXEC, 0600));
  struct file_clone_range range = {};
  range.src_fd = bedrock::FdAccess::Get(source);
  range.src_offset = from_offset;
  range.src_length = size;
  range.dest_offset = offset;
  return bedrock::syscalls::ioctl_named(file, "FICLONERANGE", FICLONERANGE,
                                        &range)
      .status();
}

TEST_F(MaterializeTest, SharesTheExtentsThatWereShared) {
  constexpr uint64_t kMiB = uint64_t{1} << 20;
  auto numbers = [](int from) {
    std::string text;
    for (int i = from; text.size() < 3 * kMiB + 1000; ++i) {
      absl::StrAppend(&text, i, " ");
    }
    return text;
  };
  Write("a", numbers(0));
  Write("b", numbers(1'000'000));
  // All of a file, also with its end.
  absl::Status status = Clone(At("a"), 0, 0, At("c"), 0);
  if (!status.ok()) GTEST_SKIP() << status;
  // Its own beginning since, and a hole behind it.
  ASSERT_THAT(Clone(At("a"), 0, 0, At("d"), 0), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(DirFd::kCwd, At("d"), O_WRONLY | O_CLOEXEC));
    ASSERT_THAT(bedrock::syscalls::pwrite(file, "other", 5, 0),
                IsOkAndHolds(5));
    ASSERT_THAT(bedrock::syscalls::ftruncate(file, 5 * kMiB), IsOk());
  }
  // Some of two others, not where they have it. Only this one shares with "b".
  ASSERT_THAT(Clone(At("a"), kMiB, kMiB, At("e"), 0), IsOk());
  ASSERT_THAT(Clone(At("b"), 0, kMiB, At("e"), kMiB), IsOk());

  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
}

absl::StatusOr<uint32_t> CountExtents(const std::string &path) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC));
  std::array<char, sizeof(struct fiemap)> request{};
  auto head = bedrock::Load<struct fiemap>(request);
  head.fm_length = std::numeric_limits<uint64_t>::max();
  head.fm_flags = FIEMAP_FLAG_SYNC;
  bedrock::Store(request, head);
  RETURN_IF_ERROR(bedrock::syscalls::ioctl_named(file, "FS_IOC_FIEMAP",
                                                 FS_IOC_FIEMAP, request.data())
                      .status());
  return bedrock::Load<struct fiemap>(request).fm_mapped_extents;
}

TEST_F(MaterializeTest, RepeatedContentsStayInLargeExtents) {
  constexpr size_t kBlock = size_t{64} << 10;
  constexpr size_t kZeros = 128;
  Write("a", absl::StrCat(std::string(kBlock, 'a'), std::string(kBlock, '\0'),
                          std::string(kBlock, 'b')));
  absl::Status status = Clone(At("a"), 0, 0, At("b"), 0);
  if (!status.ok()) GTEST_SKIP() << status;
  // One that has far more of the block that "a" has once, and a clone of it.
  {
    ASSERT_OK_AND_ASSIGN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(DirFd::kCwd, At("b"), O_WRONLY | O_CLOEXEC));
    std::string zeros(kZeros * kBlock, '\0');
    ASSERT_THAT(
        bedrock::syscalls::pwrite(file, zeros.data(), zeros.size(), 3 * kBlock),
        IsOkAndHolds(zeros.size()));
  }
  ASSERT_THAT(Clone(At("b"), 0, 0, At("c"), 0), IsOk());

  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
  // Not one for each block. How many there are is the file system's choice.
  EXPECT_THAT(CountExtents(Copy("b")), IsOkAndHolds(Lt(kZeros / 4)));
  EXPECT_THAT(CountExtents(Copy("c")), IsOkAndHolds(Lt(kZeros / 4)));
}

// Most file systems of tests are such, and then say so.
TEST_F(MaterializeTest, MakesFilesThatCannotShareExtents) {
  std::string text(200'000, 'x');
  Inode file = FileWith(text);
  file.shares = 1;
  Inode directory = FileWith("");
  directory.mode = S_IFDIR | 0755;
  directory.content.reset();
  Tree tree;
  tree.info.file_systems.resize(1);
  tree.nodes = {{.inode = directory,
                 .entries = {{.name = "file", .inode = 2, .place = 0},
                             {.name = "file2", .inode = 3, .place = 1}}},
                {.inode = file, .entries = {}},
                {.inode = file, .entries = {}}};
  ASSERT_OK_AND_ASSIGN(std::string encoded, EncodeManifest(tree));
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, store_->Put(*InMemory(encoded)));
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(bedrock::ReadFileToString(Copy("file")), IsOkAndHolds(text));
  EXPECT_THAT(bedrock::ReadFileToString(Copy("file2")), IsOkAndHolds(text));
  std::erase_if(made.differences, [](const Difference &one) {
    return one.what == "attribute security.selinux";
  });
  EXPECT_THAT(made.differences,
              AnyOf(IsEmpty(), ElementsAre(Is("./file", "shared extents"),
                                           Is("./file2", "shared extents"))));
}

TEST_F(MaterializeTest, WritesDataThatTheMapCallsAHole) {
  Inode file = FileWith("data");
  file.data.emplace();
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, MaterializeOne(file));
  EXPECT_THAT(made.differences, ElementsAre(Is("./file", "holes")));
  EXPECT_THAT(made.not_looked_for, ElementsAre("something"));
  EXPECT_THAT(bedrock::ReadFileToString(Copy("file")), IsOkAndHolds("data"));
}

// Else a program of another user would run as us.
TEST_F(MaterializeTest, AFileOfAnotherOwnerIsNotSetuid) {
  // No one can be this one, not even for root.
  constexpr uint32_t kNobody = 0xFFFFFFFF;
  Inode file = FileWith("data");
  file.mode = S_IFREG | S_ISUID | 0755;
  file.owner = kNobody;
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, MaterializeOne(file));
  EXPECT_THAT(made.differences,
              ElementsAre(Is("./file", "mode"), Is("./file", "owner")));
  ASSERT_OK_AND_ASSIGN(struct stat stat,
                       bedrock::syscalls::fstatat(DirFd::kCwd, Copy("file")));
  EXPECT_EQ(stat.st_mode, S_IFREG | 0755);

  ASSERT_NO_FATAL_FAILURE(SetUp());
  file = FileWith("data");
  file.mode = S_IFREG | S_ISGID | 0755;
  file.group = kNobody;
  ASSERT_OK_AND_ASSIGN(made, MaterializeOne(file));
  EXPECT_THAT(made.differences,
              ElementsAre(Is("./file", "mode"), Is("./file", "group")));
}

TEST_F(MaterializeTest, AFileThatWeCannotReadHasItsModeBack) {
  Inode file = FileWith("data");
  file.mode = S_IFREG;
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, MaterializeOne(file));
  EXPECT_THAT(made.differences, IsEmpty());
  ASSERT_OK_AND_ASSIGN(struct stat stat,
                       bedrock::syscalls::fstatat(DirFd::kCwd, Copy("file")));
  EXPECT_EQ(stat.st_mode, S_IFREG);
}

TEST_F(MaterializeTest, ADeviceThatWeMayNotMakeIsLeftOut) {
  Inode device = FileWith("");
  device.mode = S_IFCHR | 0600;
  device.content.reset();
  device.major = 1;
  device.minor = 3;
  device.links = 2;
  ASSERT_OK_AND_ASSIGN(MaterializedTree made,
                       MaterializeOne(device, /*names=*/2));
  // Root may make it.
  if (bedrock::syscalls::fstatat(DirFd::kCwd, Copy("file")).ok()) {
    EXPECT_THAT(made.differences, IsEmpty());
  } else {
    EXPECT_THAT(made.differences, ElementsAre(Is("./file", "not there"),
                                              Is("./file2", "not there")));
  }
}

TEST_F(MaterializeTest, AFileWithoutItsBytesIsLeftOut) {
  Inode not_kept = FileWith("data");
  not_kept.not_kept = "it is large";
  Inode wrong_size = FileWith("data");
  // More than any file system takes.
  wrong_size.size = uint64_t{1} << 62;
  Inode not_there = FileWith("data");
  ASSERT_OK_AND_ASSIGN(ObjectId another, Present(not_there.content));
  another.hash[0] ^= 1;
  not_there.content = another;
  for (const Inode &file : {not_kept, wrong_size, not_there}) {
    ASSERT_OK_AND_ASSIGN(MaterializedTree made, MaterializeOne(file));
    ASSERT_THAT(made.differences, testing::SizeIs(2));
    EXPECT_THAT(made.differences[0].what, HasSubstr("cannot be had"));
    EXPECT_EQ(made.differences[1], Is("./file", "not there"));
    ASSERT_THAT(
        bedrock::syscalls::unlinkat(DirFd::kCwd, root_ + "/copy", AT_REMOVEDIR),
        IsOk());
  }
}

TEST_F(MaterializeTest, SaysWhatIsNotAsItWas) {
  ASSERT_NO_FATAL_FAILURE(Write("file", ""));
  ASSERT_THAT(bedrock::syscalls::linkat(DirFd::kCwd, At("file"), DirFd::kCwd,
                                        root_ + "/outside", 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, ElementsAre(Is("./file", "number of links")));
}

// The comparison reads where a link leads, so its times are set once more after
// it. There is no proof, as crux-llvm does not follow system calls.
TEST_F(MaterializeTest, SaysThatALinkDidNotGetItsTimesBack) {
  Inode link = FileWith("");
  link.mode = S_IFLNK | 0777;
  link.content.reset();
  link.target = "there";
  link.size = link.target.size();
  // The link, the directory, and the link again.
  bad_utimensat = 3;
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, MaterializeOne(link));
  EXPECT_EQ(bad_utimensat, 0);
  EXPECT_THAT(made.differences,
              ElementsAre(Is("./file", "time of the last modification"),
                          Is("./file", "time of the last access")));
}

TEST_F(MaterializeTest, ADamagedObjectCostsItsFilesAlone) {
  ASSERT_NO_FATAL_FAILURE(Write("a", "whole"));
  ASSERT_NO_FATAL_FAILURE(Write("file", "some bytes"));
  ASSERT_NO_FATAL_FAILURE(Write("z", "whole too"));
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("some bytes")));
  std::string hex = id.Hex();
  std::string path = absl::StrCat(root_, "/store/objects/", hex.substr(0, 2),
                                  "/", hex.substr(2));
  ASSERT_THAT(bedrock::syscalls::unlinkat(DirFd::kCwd, path, 0), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(path, "same bytes"), IsOk());
  auto lost =
      testing::AllOf(testing::Field(&Difference::path, "./file"),
                     testing::Field(&Difference::what, HasSubstr("DATA_LOSS")));
  ASSERT_OK_AND_ASSIGN(MaterializedTree made,
                       Materialize(manifest, /*dry_run=*/true));
  EXPECT_THAT(made.differences, ElementsAre(lost));
  ASSERT_OK_AND_ASSIGN(made, Materialize(manifest));
  EXPECT_THAT(made.differences, ElementsAre(lost, Is("./file", "not there")));
  EXPECT_THAT(bedrock::ReadFileToString(Copy("a")), IsOkAndHolds("whole"));
  EXPECT_THAT(bedrock::ReadFileToString(Copy("z")), IsOkAndHolds("whole too"));
  EXPECT_THAT(bedrock::syscalls::fstatat(DirFd::kCwd, Copy("file")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Materialize(id), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(MaterializeTest, AFileHasItsNameOnlyOnceItsBytesWereChecked) {
  Inode file = FileWith("some bytes");
  ASSERT_OK_AND_ASSIGN(ObjectId content, Present(file.content));
  Conversion conversion = {.recipe = {.object = content,
                                      .size = file.size,
                                      .function = "watcher",
                                      .version = 1,
                                      .parameters = "some bytes",
                                      .inputs = {}},
                           .original = nullptr};
  ASSERT_THAT(store_->Commit(std::span(&conversion, 1)), IsOk());
  ASSERT_THAT(store_->RemoveStored(content), IsOk());
  seen_.path = Copy("file");
  seen_.was_there.clear();
  ASSERT_THAT(MaterializeOne(file), IsOk());
  EXPECT_THAT(seen_.was_there, ElementsAre(false));
  EXPECT_THAT(bedrock::ReadFileToString(Copy("file")),
              IsOkAndHolds("some bytes"));
}

// The name that a file has before that may be one of the tree.
TEST_F(MaterializeTest, TakesNoNameOfTheTreeForANewFile) {
  for (std::string_view name : {"refold-new", "refold-new_", "z"}) {
    ASSERT_NO_FATAL_FAILURE(Write(name, name));
  }
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_OK_AND_ASSIGN(MaterializedTree made, Materialize(manifest));
  EXPECT_THAT(made.differences, IsEmpty());
  EXPECT_THAT(bedrock::ReadFileToString(Copy("refold-new_")),
              IsOkAndHolds("refold-new_"));
}

TEST_F(MaterializeTest, TakesOnlyAnEmptyDirectory) {
  ASSERT_NO_FATAL_FAILURE(Write("file", "x"));
  ASSERT_OK_AND_ASSIGN(ObjectId manifest, Ingest());
  ASSERT_THAT(Materialize(manifest, /*dry_run=*/true), IsOk());
  EXPECT_THAT(bedrock::syscalls::fstatat(DirFd::kCwd, root_ + "/copy"),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(bedrock::MakeDirectory(root_ + "/copy"), IsOk());
  EXPECT_THAT(Materialize(manifest), IsOk());
  EXPECT_THAT(
      Materialize(manifest),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("not empty")));
}

}  // namespace
}  // namespace refold

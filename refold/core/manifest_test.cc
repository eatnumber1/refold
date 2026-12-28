// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/manifest.h"

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/hash.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Not;

Inode File(uint64_t links = 1) {
  Inode inode;
  inode.mode = S_IFREG | 0644;
  inode.links = links;
  inode.content = ObjectId();
  return inode;
}
Inode Directory() {
  Inode inode;
  inode.mode = S_IFDIR | 0755;
  inode.links = 2;
  return inode;
}

// Every field has a value of its own.
Inode FullFile() {
  Inode inode;
  inode.mode = S_IFREG | 07751;
  inode.owner = 1000;
  inode.group = 4'000'000'000;
  inode.owner_name = "owner";
  inode.group_name = "group\xFF";
  inode.size = uint64_t{1} << 40;
  inode.blocks = 24;
  inode.links = 3;
  inode.modified = {.seconds = -5, .nanoseconds = 999'999'999};
  inode.accessed = {.seconds = 6, .nanoseconds = 1};
  inode.changed = {.seconds = 7, .nanoseconds = 2};
  inode.born = {.seconds = 8, .nanoseconds = 3};
  inode.number = UINT64_MAX;
  inode.flags = 0x80000;
  inode.extended_flags = ExtendedFlags{
      .flags = 1, .extent_size = 2, .project = 3, .copy_extent_size = 4};
  inode.attributes = {{.name = "security.x", .value = std::string("\0\1", 2)},
                      {.name = "user.empty", .value = ""}};
  inode.content = ObjectId{.hash = {1, 2, 3}};
  inode.data = {{.offset = 0, .size = 4096}, {.offset = 8192, .size = 1}};
  inode.shares = 1;
  inode.verity = "1:00ff";
  return inode;
}

// a, a file; b, a directory with a second name of a, a device and a link.
// Then one of each other type, of which the socket is on another file system.
Tree SomeTree() {
  auto of_type = [](uint32_t type) {
    Inode inode;
    inode.mode = type | 0600;
    inode.links = 1;
    return inode;
  };
  Inode disk = of_type(S_IFBLK);
  disk.major = 8;
  Inode socket = of_type(S_IFSOCK);
  socket.file_system = 1;
  Inode device;
  device.mode = S_IFCHR | 0600;
  device.links = 1;
  device.major = 1;
  device.minor = 3;
  Inode link;
  link.mode = S_IFLNK | 0777;
  link.links = 1;
  link.target = "../\xFF";
  Inode loose = File();
  loose.shares = 1;
  loose.not_kept = "it is to stay";
  return {.info = {.written_by = "test",
                   .file_systems = {{.major = 8,
                                     .minor = 1,
                                     .type = 0xEF53,
                                     .name = "ext4",
                                     .options = "rw"},
                                    {.major = 0,
                                     .minor = 40,
                                     .type = 2,
                                     .name = "",
                                     .options = ""}},
                   .not_looked_for = {"trusted attributes"}},
          .nodes = {{.inode = Directory(),
                     .entries = {{.name = "a", .inode = 2, .place = 1},
                                 {.name = "b", .inode = 3, .place = 0}}},
                    {.inode = FullFile(), .entries = {}},
                    {.inode = Directory(),
                     .entries = {{.name = "\x01", .inode = 4, .place = 6},
                                 {.name = "a again", .inode = 2, .place = 5},
                                 {.name = "disk", .inode = 5, .place = 4},
                                 {.name = "fifo", .inode = 6, .place = 3},
                                 {.name = "loose", .inode = 7, .place = 2},
                                 {.name = "socket", .inode = 8, .place = 1},
                                 {.name = "\xFE\xFF", .inode = 9}}},
                    {.inode = device, .entries = {}},
                    {.inode = disk, .entries = {}},
                    {.inode = of_type(S_IFIFO), .entries = {}},
                    {.inode = loose, .entries = {}},
                    {.inode = socket, .entries = {}},
                    {.inode = link, .entries = {}}}};
}

TEST(ManifestTest, GivesBackEveryFieldOfEveryInode) {
  Tree tree = SomeTree();
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(tree));
  EXPECT_THAT(EncodeManifest(tree), IsOkAndHolds(bytes));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Manifest> manifest,
                       Manifest::Open(InMemory(bytes)));
  EXPECT_THAT(manifest->CheckWhole(), IsOk());
  EXPECT_EQ(manifest->info(), tree.info);
  ASSERT_EQ(manifest->inodes(), tree.nodes.size());
  uint64_t number = 0;
  for (const Tree::Node &node : tree.nodes) {
    ++number;
    ASSERT_OK_AND_ASSIGN(Manifest::Found found, manifest->Get(number));
    EXPECT_EQ(found.inode, node.inode) << number;
    ASSERT_EQ(found.entries, node.entries.size());
    for (uint64_t i = 0; i < found.entries; ++i) {
      const Entry &entry = node.entries[static_cast<size_t>(i)];
      EXPECT_THAT(manifest->GetEntry(found, i), IsOkAndHolds(entry));
      EXPECT_THAT(manifest->Find(found, entry.name), IsOkAndHolds(entry.inode));
    }
    EXPECT_THAT(manifest->GetEntry(found, found.entries),
                StatusIs(absl::StatusCode::kOutOfRange));
    for (std::string_view name : {"", "0", "a a", "zz", "\xFF"}) {
      EXPECT_THAT(manifest->Find(found, name), IsOkAndHolds(std::nullopt));
    }
  }
  EXPECT_THAT(manifest->Get(0), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(manifest->Get(10), StatusIs(absl::StatusCode::kNotFound));
}

// How many bytes are read.
class Metered : public Bytes {
 public:
  Metered(std::string text, uint64_t &read)
      : bytes_(std::move(text)), read_(read) {}
  uint64_t size() const override { return bytes_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    read_ += out.size();
    return bytes_.ReadAt(offset, out);
  }

 private:
  MemoryBytes bytes_;
  uint64_t &read_;
};

TEST(ManifestTest, FindsANameInALargeDirectoryWithFewReads) {
  Tree tree = {.info = {.written_by = "test",
                        .file_systems = {FileSystem()},
                        .not_looked_for = {}},
               .nodes = {{.inode = Directory(), .entries = {}}}};
  for (uint64_t i = 0; i < 20'000; ++i) {
    tree.nodes.front().entries.push_back(
        {.name = absl::StrCat("file ", 100'000 + i),
         .inode = i + 2,
         .place = i});
    tree.nodes.push_back({.inode = File(), .entries = {}});
  }
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(tree));
  uint64_t read = 0;
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<Manifest> manifest,
      Manifest::Open(std::make_shared<Metered>(std::move(bytes), read)));
  ASSERT_OK_AND_ASSIGN(Manifest::Found root, manifest->Get(Manifest::kRoot));
  EXPECT_THAT(manifest->Find(root, "file 112345"), IsOkAndHolds(12'347));
  EXPECT_LT(read, 2'000);
}

TEST(ManifestTest, TakesMoreNamesThanLinks) {
  // As a directory that is mounted at two places gives.
  Tree tree = SomeTree();
  tree.nodes[1].inode.links = 0;
  EXPECT_THAT(EncodeManifest(tree), IsOk());
}

TEST(ManifestTest, DoesNotWriteWhatItWouldNotRead) {
  Tree tree = SomeTree();
  tree.nodes[1].inode.attributes[1].value.resize(size_t{1} << 28);
  EXPECT_THAT(EncodeManifest(tree), StatusIs(absl::StatusCode::kInvalidArgument,
                                             testing::HasSubstr("too large")));
  tree = SomeTree();
  tree.info.written_by.resize(size_t{1} << 28);
  EXPECT_THAT(EncodeManifest(tree), StatusIs(absl::StatusCode::kInvalidArgument,
                                             testing::HasSubstr("too large")));
}

std::string HashOf(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return ObjectId{.hash = hash.Digest()}.Hex();
}

TEST(ManifestTest, ItsFormStaysAsItIs) {
  // If this fails, the change needs a new number in the magic, and the code has
  // to read the old form too.
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  EXPECT_EQ(HashOf(bytes),
            "5bd19415be842037a409f1b60b2e86a44985169e5584e50ec96a6301785601bc");
}

// The same bytes with a right hash.
std::string Rehashed(std::string bytes) {
  bytes.resize(bytes.size() - 32);
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  for (uint8_t byte : hash.Digest()) bytes.push_back(static_cast<char>(byte));
  return bytes;
}

struct Break {
  std::string_view what;
  // So that one check does not hide that another is gone.
  std::string_view message;
  std::function<void(Tree &)> change;
};

TEST(ManifestTest, DoesNotWriteATreeThatIsNone) {
  const std::vector<Break> kBreaks = {
      {"no root", "no root", [](Tree &tree) { tree.nodes.clear(); }},
      {"the root is a file", "no directory",
       [](Tree &tree) { tree.nodes = {{.inode = File(), .entries = {}}}; }},
      {"names not in order", "not in its place",
       [](Tree &tree) {
         std::swap(tree.nodes[0].entries[0].name,
                   tree.nodes[0].entries[1].name);
       }},
      {"a name twice", "not in its place",
       [](Tree &tree) { tree.nodes[0].entries[1].name = "a"; }},
      {"a way out", "a name in it is wrong",
       [](Tree &tree) { tree.nodes[0].entries[0].name = ".."; }},
      {"a path", "a name in it is wrong",
       [](Tree &tree) { tree.nodes[0].entries[1].name = "b/c"; }},
      {"a NUL", "a name in it is wrong",
       [](Tree &tree) {
         tree.nodes[0].entries[1].name = std::string("b\0c", 3);
       }},
      {"an entry of nothing", "not of the next inode",
       [](Tree &tree) { tree.nodes[2].entries[0].inode = 10; }},
      {"the root in itself", "not of the next inode",
       [](Tree &tree) { tree.nodes[2].entries[0].inode = 1; }},
      {"an inode without a name", "it has no name before it",
       [](Tree &tree) { tree.nodes.push_back(tree.nodes[8]); }},
      {"a directory named twice before it comes", "a directory with two names",
       [](Tree &tree) {
         tree.nodes[0].entries.push_back({.name = "c", .inode = 3, .place = 2});
       }},
      {"a directory that names itself", "a directory in it has another name",
       [](Tree &tree) { tree.nodes[2].entries[1].inode = 3; }},
      {"a directory that names one above it",
       "a directory in it has another name",
       [](Tree &tree) {
         tree.nodes[8].inode = Directory();
         tree.nodes[8].entries = {{.name = "up", .inode = 3}};
       }},
      {"entries without an order", "have no order",
       [](Tree &tree) { tree.nodes[0].entries[0].place = 0; }},
      {"entries with a gap in their order", "have no order",
       [](Tree &tree) { tree.nodes[2].entries[0].place = 7; }},
      {"a NUL in a target", "contradicts itself",
       [](Tree &tree) { tree.nodes[8].inode.target.push_back('\0'); }},
      {"a NUL in an attribute's name", "contradicts itself",
       [](Tree &tree) {
         tree.nodes[1].inode.attributes[0].name.push_back('\0');
       }},
      {"a directory that shares extents", "contradicts itself",
       [](Tree &tree) { tree.nodes[2].inode.shares = 1; }},
      {"a FIFO with fs-verity", "contradicts itself",
       [](Tree &tree) { tree.nodes[5].inode.verity = "1:00"; }},
      {"inodes not in the order of their names", "not of the next inode",
       [](Tree &tree) {
         std::swap(tree.nodes[2].entries[2].inode,
                   tree.nodes[2].entries[3].inode);
       }},
      {"a long name", "a name in it is wrong",
       [](Tree &tree) {
         tree.nodes[0].entries[1].name = std::string(4097, 'b');
       }},
      {"an empty name", "a name in it is wrong",
       [](Tree &tree) { tree.nodes[0].entries[0].name = ""; }},
      {"a mode of more bits", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.mode |= 0x10000; }},
      {"a map on what is no file", "contradicts itself",
       [](Tree &tree) {
         tree.nodes[5].inode.data = std::vector<Stretch>();
         tree.nodes[5].inode.size = 1;
       }},
      {"a target of what is no link", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.target = "a"; }},
      {"the number of what is no device", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.minor = 1; }},
      {"a file that shares with none", "shares extents with none",
       [](Tree &tree) { tree.nodes[6].inode.shares = 0; }},
      {"a group that is not the next", "is not the next one",
       [](Tree &tree) {
         tree.nodes[1].inode.shares = 2;
         tree.nodes[6].inode.shares = 2;
       }},
      {"a file system of nothing", "has no inodes",
       [](Tree &tree) { tree.nodes[7].inode.file_system = 0; }},
      {"file systems in another order", "file system is not the next one",
       [](Tree &tree) { tree.nodes[0].inode.file_system = 1; }},
      {"a wrong time of birth", "contradicts itself",
       [](Tree &tree) {
         tree.nodes[1].inode.born->nanoseconds = 1'000'000'000;
       }},
      {"an attribute twice", "contradicts itself",
       [](Tree &tree) {
         tree.nodes[1].inode.attributes[1].name = "security.x";
       }},
      {"an attribute without a name", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.attributes[0].name = ""; }},
      {"a map without holes", "contradicts itself",
       [](Tree &tree) {
         tree.nodes[1].inode.data = {
             {.offset = 0, .size = tree.nodes[1].inode.size}};
       }},
      {"a map of an empty file", "contradicts itself",
       [](Tree &tree) { tree.nodes[6].inode.data = std::vector<Stretch>(); }},
      {"entries of a file", "it has entries",
       [](Tree &tree) { tree.nodes[1].entries = {{.name = "x", .inode = 3}}; }},
      {"no type", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.mode = 0644; }},
      {"no content", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.content = std::nullopt; }},
      {"content of a directory", "contradicts itself",
       [](Tree &tree) { tree.nodes[2].inode.content = ObjectId(); }},
      {"a directory that is not kept", "contradicts itself",
       [](Tree &tree) { tree.nodes[2].inode.not_kept = "x"; }},
      {"a link to nowhere", "contradicts itself",
       [](Tree &tree) { tree.nodes[8].inode.target = ""; }},
      {"another file system", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.file_system = 2; }},
      {"data beyond the end", "contradicts itself",
       [](Tree &tree) { tree.nodes[1].inode.size = 8192; }},
      {"data twice", "contradicts itself",
       [](Tree &tree) { (*tree.nodes[1].inode.data)[1].offset = 4095; }},
      {"data without a hole between", "contradicts itself",
       [](Tree &tree) { (*tree.nodes[1].inode.data)[1].offset = 4096; }},
      {"a second of more than its nanoseconds", "contradicts itself",
       [](Tree &tree) {
         tree.nodes[1].inode.modified.nanoseconds = 1'000'000'000;
       }},
      {"attributes not in order", "contradicts itself",
       [](Tree &tree) {
         std::swap(tree.nodes[1].inode.attributes[0],
                   tree.nodes[1].inode.attributes[1]);
       }},
  };
  for (const auto &[what, message, change] : kBreaks) {
    Tree tree = SomeTree();
    change(tree);
    EXPECT_THAT(EncodeManifest(tree),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         testing::HasSubstr(message)))
        << what;
  }
}

// Reads all that there is to read. Damage is right, a crash is not.
void ReadEverything(const std::string &bytes) {
  absl::StatusOr<std::unique_ptr<Manifest>> manifest =
      Manifest::Open(InMemory(bytes));
  if (!manifest.ok()) {
    EXPECT_THAT(manifest.status(), IsOkOrDamage());
    return;
  }
  for (uint64_t number = 1; number <= (*manifest)->inodes(); ++number) {
    absl::StatusOr<Manifest::Found> found = (*manifest)->Get(number);
    if (!found.ok()) {
      EXPECT_THAT(found.status(), IsOkOrDamage());
      continue;
    }
    for (uint64_t i = 0; i < found->entries; ++i) {
      absl::StatusOr<Entry> entry = (*manifest)->GetEntry(*found, i);
      EXPECT_THAT(entry.status(), IsOkOrDamage());
      if (entry.ok()) {
        EXPECT_THAT(entry->name, Not(testing::AnyOf("", ".", "..")));
        EXPECT_THAT(entry->name, Not(testing::HasSubstr("/")));
      }
    }
    EXPECT_THAT((*manifest)->Find(*found, "nothing"),
                Not(IsOkAndHolds(testing::Optional(0))));
  }
}

TEST(ManifestTest, FindsAnyChangedByteAndSurvivesIt) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  for (size_t i = 0; i < bytes.size(); ++i) {
    for (uint8_t change : std::vector<uint8_t>{0x01, 0x80, 0xFF}) {
      std::string damaged = bytes;
      damaged[i] = static_cast<char>(static_cast<uint8_t>(damaged[i]) ^ change);
      absl::StatusOr<std::unique_ptr<Manifest>> manifest =
          Manifest::Open(InMemory(damaged));
      if (manifest.ok()) {
        EXPECT_THAT((*manifest)->CheckWhole(),
                    StatusIs(absl::StatusCode::kDataLoss))
            << i;
      }
      ReadEverything(damaged);
    }
  }
}

TEST(ManifestTest, ReadsNoMoreThanANameForAName) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Manifest> manifest,
                       Manifest::Open(InMemory(bytes)));
  ASSERT_OK_AND_ASSIGN(Manifest::Found root, manifest->Get(Manifest::kRoot));
  // The names are made far longer, and the first one is to have all of that.
  constexpr uint64_t kMore = 1 << 20;
  constexpr size_t kNamesSizeAt = 18 + 2 * 8;
  constexpr size_t kEntries = 9 * 24;
  size_t names = bytes.find("ab\x01");
  ASSERT_NE(names, std::string::npos);
  auto add = [&](size_t at) {
    Decoder decoder = {.left = std::string_view(bytes).substr(at)};
    std::string number;
    AppendNumber(number, decoder.Number() + kMore);
    bytes.replace(at, number.size(), number);
  };
  bytes.insert(bytes.size() - 32, std::string(kMore, 'x'));
  add(kNamesSizeAt);
  add(names - kEntries);
  uint64_t read = 0;
  ASSERT_OK_AND_ASSIGN(manifest, Manifest::Open(std::make_shared<Metered>(
                                     Rehashed(bytes), read)));
  EXPECT_THAT(manifest->GetEntry(root, 0),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_LT(read, 1'000);
}

TEST(ManifestTest, FindsBytesOfNothing) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  bytes.insert(bytes.size() - 32, "x");
  ++bytes[18 + 2 * 8];
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Manifest> manifest,
                       Manifest::Open(InMemory(Rehashed(bytes))));
  EXPECT_THAT(manifest->CheckWhole(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("bytes of nothing")));
}

TEST(ManifestTest, FindsAMissingEnd) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  for (size_t size = 0; size < bytes.size(); ++size) {
    EXPECT_THAT(Manifest::Open(InMemory(bytes.substr(0, size))),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(Manifest::Open(InMemory(bytes + "x")),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ManifestTest, ATreeThatIsNoneIsRefusedWithARightHashToo) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  // The name "loose" as one that is not in its place.
  size_t name = bytes.find("loose");
  ASSERT_NE(name, std::string::npos);
  bytes[name] = 'Z';
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Manifest> manifest,
                       Manifest::Open(InMemory(Rehashed(bytes))));
  EXPECT_THAT(manifest->CheckWhole(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("not in its place")));
}

}  // namespace
}  // namespace refold

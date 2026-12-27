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
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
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
  inode.file_system = 1;
  inode.number = UINT64_MAX;
  inode.flags = 0x80000;
  inode.extended_flags = ExtendedFlags{
      .flags = 1, .extent_size = 2, .project = 3, .copy_extent_size = 4};
  inode.attributes = {{.name = "security.x", .value = std::string("\0\1", 2)},
                      {.name = "user.empty", .value = ""}};
  inode.content = ObjectId{.hash = {1, 2, 3}};
  inode.data = {{.offset = 0, .size = 4096}, {.offset = 8192, .size = 1}};
  inode.shares = 9;
  return inode;
}

// a, a file; b, a directory with a second name of a, a device and a link.
Tree SomeTree() {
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
  loose.content = std::nullopt;
  loose.not_kept = "it is to stay";
  return {.info = {.written_by = "test",
                   .file_systems = {{.major = 8, .minor = 1, .type = 0xEF53},
                                    {.major = 0, .minor = 40, .type = 2}},
                   .not_looked_for = {"trusted attributes"}},
          .nodes = {{.inode = Directory(),
                     .entries = {{.name = "a", .inode = 2},
                                 {.name = "b", .inode = 3}}},
                    {.inode = FullFile(), .entries = {}},
                    {.inode = Directory(),
                     .entries = {{.name = "\x01", .inode = 4},
                                 {.name = "a again", .inode = 2},
                                 {.name = "loose", .inode = 6},
                                 {.name = "\xFE\xFF", .inode = 5}}},
                    {.inode = device, .entries = {}},
                    {.inode = link, .entries = {}},
                    {.inode = loose, .entries = {}}}};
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
  EXPECT_THAT(manifest->Get(7), StatusIs(absl::StatusCode::kNotFound));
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
        {.name = absl::StrCat("file ", 100'000 + i), .inode = i + 2});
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

TEST(ManifestTest, DoesNotWriteATreeThatIsNone) {
  const std::vector<std::pair<std::string_view, std::function<void(Tree &)>>>
      kBreaks = {
          {"no root", [](Tree &tree) { tree.nodes.clear(); }},
          {"the root is a file",
           [](Tree &tree) { tree.nodes = {{.inode = File(), .entries = {}}}; }},
          {"names not in order",
           [](Tree &tree) {
             std::swap(tree.nodes[0].entries[0], tree.nodes[0].entries[1]);
           }},
          {"a name twice",
           [](Tree &tree) { tree.nodes[0].entries[1].name = "a"; }},
          {"a way out",
           [](Tree &tree) { tree.nodes[0].entries[0].name = ".."; }},
          {"a path", [](Tree &tree) { tree.nodes[0].entries[1].name = "b/c"; }},
          {"a NUL",
           [](Tree &tree) {
             tree.nodes[0].entries[1].name = std::string("b\0c", 3);
           }},
          {"an entry of nothing",
           [](Tree &tree) { tree.nodes[2].entries[0].inode = 7; }},
          {"the root in itself",
           [](Tree &tree) { tree.nodes[2].entries[0].inode = 1; }},
          {"an inode without a name",
           [](Tree &tree) { tree.nodes[2].entries.pop_back(); }},
          {"a directory with two names",
           [](Tree &tree) { tree.nodes[0].entries[0].inode = 3; }},
          {"a directory in itself",
           [](Tree &tree) {
             tree.nodes[0].entries.pop_back();
             tree.nodes[2].entries[0].inode = 3;
           }},
          {"more names than links",
           [](Tree &tree) { tree.nodes[1].inode.links = 1; }},
          {"entries of a file",
           [](Tree &tree) {
             tree.nodes[1].entries = {{.name = "x", .inode = 2}};
           }},
          {"no type", [](Tree &tree) { tree.nodes[1].inode.mode = 0644; }},
          {"neither content nor a reason",
           [](Tree &tree) { tree.nodes[1].inode.content = std::nullopt; }},
          {"content of a directory",
           [](Tree &tree) { tree.nodes[2].inode.content = ObjectId(); }},
          {"a link to nowhere",
           [](Tree &tree) { tree.nodes[4].inode.target = ""; }},
          {"another file system",
           [](Tree &tree) { tree.nodes[1].inode.file_system = 2; }},
          {"data beyond the end",
           [](Tree &tree) { tree.nodes[1].inode.size = 8192; }},
          {"data twice",
           [](Tree &tree) { (*tree.nodes[1].inode.data)[1].offset = 4095; }},
          {"data without a hole between",
           [](Tree &tree) { (*tree.nodes[1].inode.data)[1].offset = 4096; }},
          {"a second of more than its nanoseconds",
           [](Tree &tree) {
             tree.nodes[1].inode.modified.nanoseconds = 1'000'000'000;
           }},
          {"attributes not in order",
           [](Tree &tree) {
             std::swap(tree.nodes[1].inode.attributes[0],
                       tree.nodes[1].inode.attributes[1]);
           }},
      };
  for (const auto &[what, change] : kBreaks) {
    Tree tree = SomeTree();
    change(tree);
    EXPECT_THAT(EncodeManifest(tree),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << what;
  }
}

// Reads all that there is to read. Any error is right, a crash is not.
void ReadEverything(const std::string &bytes) {
  absl::StatusOr<std::unique_ptr<Manifest>> manifest =
      Manifest::Open(InMemory(bytes));
  if (!manifest.ok()) return;
  for (uint64_t number = 1; number <= (*manifest)->inodes(); ++number) {
    absl::StatusOr<Manifest::Found> found = (*manifest)->Get(number);
    if (!found.ok()) continue;
    for (uint64_t i = 0; i < found->entries; ++i) {
      absl::StatusOr<Entry> entry = (*manifest)->GetEntry(*found, i);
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

TEST(ManifestTest, FindsAMissingEnd) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, EncodeManifest(SomeTree()));
  for (size_t size = 0; size < bytes.size(); ++size) {
    EXPECT_THAT(Manifest::Open(InMemory(bytes.substr(0, size))), Not(IsOk()));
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
  bytes.resize(bytes.size() - 32);
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  for (uint8_t byte : hash.Digest()) bytes.push_back(static_cast<char>(byte));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Manifest> manifest,
                       Manifest::Open(InMemory(bytes)));
  EXPECT_THAT(manifest->CheckWhole(),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::HasSubstr("not in its place")));
}

}  // namespace
}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/compare_trees.h"

#include <linux/fs.h>
#include <sys/stat.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

Inode InodeOfType(uint32_t type) {
  Inode inode;
  inode.mode = type | 0644;
  inode.links = 1;
  if (type == S_IFREG) {
    inode.content = ObjectId();
    inode.size = 100;
  }
  return inode;
}
Tree::Node Directory(std::vector<Entry> entries) {
  return {.inode = InodeOfType(S_IFDIR), .entries = std::move(entries)};
}
Tree::Node File() { return {.inode = InodeOfType(S_IFREG), .entries = {}}; }

Difference Is(std::string path, std::string what) {
  return {.path = std::move(path), .what = std::move(what)};
}

// "file" in the root.
Tree OneFile() {
  Tree tree;
  tree.nodes = {Directory({{.name = "file", .inode = 2, .place = 0}}), File()};
  return tree;
}

TEST(CompareTreesTest, FindsEachChangeOfAnInode) {
  struct Case {
    std::string what;
    std::function<void(Inode &)> change;
  };
  const std::vector<Case> kCases = {
      {"type", [](Inode &i) { i.mode = S_IFIFO | 0644; }},
      {"size", [](Inode &i) { i.size = 1; }},
      {"contents", [](Inode &i) { i.content->hash[0] = 1; }},
      {"target", [](Inode &i) { i.target = "x"; }},
      {"device", [](Inode &i) { i.major = 1; }},
      {"device", [](Inode &i) { i.minor = 1; }},
      {"mode", [](Inode &i) { i.mode |= S_ISUID; }},
      {"owner", [](Inode &i) { i.owner = 1; }},
      {"group", [](Inode &i) { i.group = 1; }},
      {"time of the last modification",
       [](Inode &i) { i.modified.nanoseconds = 1; }},
      {"time of the last access", [](Inode &i) { i.accessed.seconds = 1; }},
      {"number of links", [](Inode &i) { i.links = 2; }},
      {"attribute a",
       [](Inode &i) { i.attributes = {{.name = "a", .value = ""}}; }},
      {"inode flag: immutable", [](Inode &i) { i.flags = FS_IMMUTABLE_FL; }},

      {"inode flag: extent size",
       [](Inode &i) {
         i.extended_flags = ExtendedFlags{.flags = FS_XFLAG_EXTSIZE};
       }},
      {"project",
       [](Inode &i) { i.extended_flags = ExtendedFlags{.project = 1}; }},
      {"extent size",
       [](Inode &i) { i.extended_flags = ExtendedFlags{.extent_size = 1}; }},
      {"copy extent size",
       [](Inode &i) {
         i.extended_flags = ExtendedFlags{.copy_extent_size = 1};
       }},
      {"holes", [](Inode &i) { i.data = std::vector<Stretch>(); }},
      {"shared extents", [](Inode &i) { i.shares = 1; }},
      {"fs-verity digest", [](Inode &i) { i.verity = "1:ab"; }},
  };
  EXPECT_THAT(CompareTrees(OneFile(), OneFile()), IsEmpty());
  for (const Case &one : kCases) {
    Tree changed = OneFile();
    one.change(changed.nodes[1].inode);
    EXPECT_THAT(CompareTrees(OneFile(), changed),
                ElementsAre(Is("./file", one.what)));
    EXPECT_THAT(CompareTrees(changed, OneFile()),
                ElementsAre(Is("./file", one.what)));
  }
}

TEST(CompareTreesTest, LeavesOutWhatNoProgramCanSet) {
  Tree changed = OneFile();
  for (Tree::Node &node : changed.nodes) {
    node.inode.changed.seconds = 1;
    node.inode.born = TimeStamp();
    node.inode.number = 5;
    node.inode.file_system = 1;
    node.inode.blocks = 8;
    node.inode.flags = FS_EXTENT_FL;
    node.inode.extended_flags = ExtendedFlags{.flags = FS_XFLAG_HASATTR};
  }
  changed.nodes[0].inode.size = 4096;
  changed.nodes[0].inode.links = 2;
  EXPECT_THAT(CompareTrees(OneFile(), changed), IsEmpty());
}

// btrfs sets it on a file that did not become smaller.
TEST(CompareTreesTest, DontCompressMayBeNewButNotLost) {
  Tree marked = OneFile();
  marked.nodes[1].inode.flags = FS_NOCOMP_FL;
  EXPECT_THAT(CompareTrees(OneFile(), marked), IsEmpty());
  EXPECT_THAT(CompareTrees(marked, OneFile()),
              ElementsAre(Is("./file", "inode flag: don't compress")));
}

TEST(CompareTreesTest, ComparesAttributesByName) {
  Tree a = OneFile();
  Tree b = OneFile();
  a.nodes[1].inode.attributes = {{.name = "1", .value = "same"},
                                 {.name = "2", .value = "x"},
                                 {.name = "4", .value = ""}};
  b.nodes[1].inode.attributes = {{.name = "1", .value = "same"},
                                 {.name = "2", .value = "y"},
                                 {.name = "3", .value = ""},
                                 {.name = "5", .value = ""}};
  EXPECT_THAT(
      CompareTrees(a, b),
      ElementsAre(Is("./file", "attribute 2"), Is("./file", "attribute 3"),
                  Is("./file", "attribute 4"), Is("./file", "attribute 5")));
}

TEST(CompareTreesTest, FindsNamesThatOneOfThemHas) {
  Tree a;
  a.nodes = {Directory({{.name = "b", .inode = 2}, {.name = "d", .inode = 3}}),
             File(), Directory({{.name = "in", .inode = 4}}), File()};
  Tree b;
  b.nodes = {Directory({{.name = "a", .inode = 2},
                        {.name = "d", .inode = 3},
                        {.name = "e", .inode = 4}}),
             File(), Directory({}), File()};
  EXPECT_THAT(
      CompareTrees(a, b),
      ElementsAre(Is("./a", "not in the original"), Is("./b", "not there"),
                  Is("./e", "not in the original"), Is("./d/in", "not there")));
}

TEST(CompareTreesTest, FindsHardLinksThatAreFilesOfTheirOwn) {
  Tree one;
  one.nodes = {
      Directory({{.name = "a", .inode = 2}, {.name = "b", .inode = 2}}),
      File()};
  Tree two;
  two.nodes = {
      Directory({{.name = "a", .inode = 2}, {.name = "b", .inode = 3}}), File(),
      File()};
  const std::string kWhat = "not the same file as under its other names";
  EXPECT_THAT(CompareTrees(one, one), IsEmpty());
  EXPECT_THAT(CompareTrees(one, two), ElementsAre(Is("./b", kWhat)));
  EXPECT_THAT(CompareTrees(two, one), ElementsAre(Is("./b", kWhat)));
}

}  // namespace
}  // namespace refold

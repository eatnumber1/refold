// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_name.h"

#include <string_view>

#include "gtest/gtest.h"

namespace refold {
namespace {

TEST(VolumeSetTest, IsTheSameForTheVolumesOfOneArchive) {
  EXPECT_EQ(VolumeSet(u"d/a.part1.rar"), VolumeSet(u"d/a.part2.rar"));
  EXPECT_EQ(VolumeSet(u"d/a.part09.rar"), VolumeSet(u"d/A.PART10.RAR"));
  EXPECT_EQ(VolumeSet(u"a.rar"), VolumeSet(u"a.r00"));
  EXPECT_EQ(VolumeSet(u"a.r99"), VolumeSet(u"a.s00"));
}

TEST(VolumeSetTest, TellsArchivesApart) {
  EXPECT_NE(VolumeSet(u"d/a.part1.rar"), VolumeSet(u"e/a.part1.rar"));
  EXPECT_NE(VolumeSet(u"a.rar"), VolumeSet(u"b.r00"));
  // It ends in digits, but not those of a volume.
  EXPECT_NE(VolumeSet(u"disc1.rar"), VolumeSet(u"disc2.rar"));
}

TEST(VolumeSetTest, IsZeroForOtherNames) {
  for (std::u16string_view name :
       {u"", u"rar", u"a", u"a.zip", u"a.r0", u"a.r000", u"a.raw", u"a.q00"}) {
    EXPECT_EQ(VolumeSet(name), 0) << name.size();
  }
}

}  // namespace
}  // namespace refold

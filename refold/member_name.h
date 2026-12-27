// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a survey says of the name of a member, which it does not write down.
#ifndef REFOLD_MEMBER_NAME_H_
#define REFOLD_MEMBER_NAME_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace refold {

// The last four characters, "?" for one that is not ASCII. The units may be
// bytes of any encoding that has ASCII in it.
std::string NameEnd(std::u16string_view name);

// Whether it would leave the directory it is unpacked in, or holds a
// backslash, a drive's colon or a control character.
bool IsUnsafeName(std::u16string_view name);

// The same number, not 0, for the names of all volumes of a rar archive, such
// as "a.part1.rar" and "a.part2.rar", or "a.rar", "a.r00" and "a.r01". 0 for
// the name of anything else.
uint64_t VolumeSet(std::u16string_view name);
// Of a name whose encoding has ASCII in it.
uint64_t VolumeSet(std::string_view name);
// The names of a set are in the order of these, as far as names tell it. Old
// volumes do not say which one they are: .r99 is before .s00, and .part9 before
// .part10. Only the .rar of .r00 is not where it belongs, but it says that it
// is the first (OrderOfRarVolumes).
inline std::pair<size_t, std::string_view> VolumeNameKey(
    std::string_view name) {
  return {name.size(), name};
}

}  // namespace refold

#endif  // REFOLD_MEMBER_NAME_H_

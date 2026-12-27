// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a survey says of the name of a member, which it does not write down.
#ifndef REFOLD_MEMBER_NAME_H_
#define REFOLD_MEMBER_NAME_H_

#include <cstdint>
#include <string>
#include <string_view>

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

}  // namespace refold

#endif  // REFOLD_MEMBER_NAME_H_

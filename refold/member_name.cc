// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_name.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/hash/hash.h"

namespace refold {

std::string NameEnd(std::u16string_view name) {
  constexpr size_t kLength = 4;
  name.remove_prefix(name.size() - std::min(name.size(), kLength));
  std::string end;
  for (char16_t unit : name) {
    end.push_back(unit < 0x80 ? static_cast<char>(unit) : '?');
  }
  return end;
}

bool IsUnsafeName(std::u16string_view name) {
  if (name.starts_with(u'/')) return true;
  for (char16_t unit : name) {
    if (unit < 0x20 || unit == u'\\' || unit == u':') return true;
  }
  while (true) {
    size_t slash = name.find(u'/');
    if (name.substr(0, slash) == u"..") return true;
    if (slash == std::u16string_view::npos) return false;
    name.remove_prefix(slash + 1);
  }
}

uint64_t VolumeSet(std::u16string_view name) {
  auto is_digit = [](char16_t unit) { return unit >= u'0' && unit <= u'9'; };
  std::u16string lower(name);
  for (char16_t &unit : lower) {
    if (unit >= u'A' && unit <= u'Z') unit += u'a' - u'A';
  }
  size_t dot = lower.rfind(u'.');
  if (dot == std::u16string::npos) return 0;
  std::u16string_view end = std::u16string_view(lower).substr(dot + 1);
  std::u16string_view stem = std::u16string_view(lower).substr(0, dot);
  if (end == u"rar") {
    std::u16string_view part = stem;
    while (!part.empty() && is_digit(part.back())) part.remove_suffix(1);
    constexpr std::u16string_view kPart = u".part";
    if (part.size() < stem.size() && part.ends_with(kPart)) stem = part;
  } else if (end.size() != 3 || end[0] < u'r' || end[0] > u'z' ||
             !is_digit(end[1]) || !is_digit(end[2])) {
    return 0;
  }
  return absl::HashOf(stem) | 1;
}

uint64_t VolumeSet(std::string_view name) {
  std::u16string units;
  for (char unit : name) units.push_back(static_cast<uint8_t>(unit));
  return VolumeSet(units);
}

}  // namespace refold

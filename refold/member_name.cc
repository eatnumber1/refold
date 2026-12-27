// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_name.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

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

}  // namespace refold

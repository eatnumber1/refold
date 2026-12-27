// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_tar.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/strings/str_format.h"

namespace refold {

std::string FakeTar(std::span<const FakeTarMember> members) {
  constexpr size_t kBlock = 512;
  std::string bytes;
  for (const FakeTarMember &member : members) {
    std::string header(kBlock, '\0');
    auto put = [&](size_t offset, std::string_view text) {
      header.replace(offset, text.size(), text);
    };
    put(0, member.name);
    put(100, "0000644");
    put(108, "0000000");
    put(116, "0000000");
    put(124, absl::StrFormat("%011o", member.contents.size()));
    put(136, "14524733400");
    put(156, std::string(1, member.type));
    if (member.type == '2') put(157, "target");
    put(257, std::string_view("ustar\x00"
                              "00",
                              8));
    if (member.sparse_size > 0) {
      put(156, "S");
      put(257, std::string_view("ustar  \0", 8));
      put(386, absl::StrFormat("%011o", 0));
      put(398, absl::StrFormat("%011o", member.contents.size()));
      // A number that does not start with a digit is in binary.
      std::string size(12, '\0');
      size[0] = '\x80';
      for (size_t i = 0; i < 8; ++i) {
        size[11 - i] = static_cast<char>(member.sparse_size >> (8 * i) & 0xFF);
      }
      put(483, size);
    }
    // The sum counts its own field as spaces.
    put(148, std::string(8, ' '));
    uint32_t sum = 0;
    for (char byte : header) sum += static_cast<uint8_t>(byte);
    put(148, absl::StrFormat("%06o", sum));
    put(154, std::string_view("\0 ", 2));
    bytes += header;
    bytes += member.contents;
    bytes.resize((bytes.size() + kBlock - 1) / kBlock * kBlock);
  }
  bytes.resize(bytes.size() + 2 * kBlock);
  return bytes;
}

}  // namespace refold

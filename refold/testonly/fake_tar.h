// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes tar archives for tests.
#ifndef REFOLD_TESTONLY_FAKE_TAR_H_
#define REFOLD_TESTONLY_FAKE_TAR_H_

#include <span>
#include <string>

namespace refold {

struct FakeTarMember {
  std::string name = {};
  std::string contents = {};
  // '0' for a file, '2' for a symbolic link, '5' for a directory.
  char type = '0';
};

std::string FakeTar(std::span<const FakeTarMember> members);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_TAR_H_

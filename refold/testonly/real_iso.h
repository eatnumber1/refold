// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes images of data discs for tests with genisoimage, which many programs
// that write discs run.
#ifndef REFOLD_TESTONLY_REAL_ISO_H_
#define REFOLD_TESTONLY_REAL_ISO_H_

#include <span>
#include <string>
#include <vector>

namespace refold {

struct IsoMember {
  // With its directories.
  std::string name;
  std::string contents;
};

// What genisoimage makes of files like these with the `switches`.
std::string Iso(std::span<const IsoMember> members,
                std::vector<std::string> switches = {});

}  // namespace refold

#endif  // REFOLD_TESTONLY_REAL_ISO_H_

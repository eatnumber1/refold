// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What tests pack in rar archives.
#ifndef REFOLD_TESTONLY_RAR_CONTENTS_H_
#define REFOLD_TESTONLY_RAR_CONTENTS_H_

#include <cstddef>
#include <random>
#include <string>

namespace refold {

// Text, runs of a byte, noise, calls, and pieces of what came before, which
// often lie a multiple of 16 away: the format has a short form for that.
std::string RandomRarContents(std::mt19937 &random, size_t size,
                              const std::string &before);

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR_CONTENTS_H_

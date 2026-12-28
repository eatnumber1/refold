// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Functions that changed_code_test compares with themselves: with OTHER, which
// makes no difference for a reader, and with CHANGED, which does.
#include "tools/changed_functions.h"

#include <cstdint>
#include <memory>
#include <source_location>

namespace refold {
namespace {

#ifdef OTHER
// Only a writer calls it.
uint32_t Guess(uint32_t number) { return number / 3; }

#endif

uint32_t Mix(uint32_t number) {
#ifdef CHANGED
  return number * 7;
#else
  return number * 5;
#endif
}

uint32_t Line(std::source_location where = std::source_location::current()) {
  return where.line();
}

class Mixer : public Reader {
 public:
  uint32_t Read(uint32_t number) const override {
#ifdef OTHER
    const uint32_t mixed = Mix(number);
    return mixed == 0 ? Line() : mixed;
#else
    const uint32_t kMixed = Mix(number);
    return kMixed == 0 ? Line() : kMixed;
#endif
  }
};

}  // namespace

Reader::~Reader() = default;

std::unique_ptr<const Reader> MixFunction() {
  return std::make_unique<Mixer>();
}

std::unique_ptr<const Reader> AllFunctions() { return MixFunction(); }

#ifdef OTHER
uint32_t Write(uint32_t number) { return Guess(number); }
#endif

}  // namespace refold

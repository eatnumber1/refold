// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_CHANGED_FUNCTIONS_H_
#define TOOLS_CHANGED_FUNCTIONS_H_

#include <cstdint>
#include <memory>

namespace refold {

class Reader {
 public:
  Reader() = default;
  virtual ~Reader();
  Reader(const Reader &) = delete;
  Reader &operator=(const Reader &) = delete;

  virtual uint32_t Read(uint32_t number) const = 0;
};

std::unique_ptr<const Reader> MixFunction();
std::unique_ptr<const Reader> AllFunctions();
#ifdef OTHER
uint32_t Write(uint32_t number);
#endif

}  // namespace refold

#endif  // TOOLS_CHANGED_FUNCTIONS_H_

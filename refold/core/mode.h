// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How an object is kept (DESIGN.md, "Two modes").
#ifndef REFOLD_CORE_MODE_H_
#define REFOLD_CORE_MODE_H_

#include <cstdint>

namespace refold {

enum class Mode : uint8_t {
  // A read of a part takes no longer for a larger object.
  kNormal,
  // The deep archive: a read may take any time, and only the size matters.
  kDeep,
};

}  // namespace refold

#endif  // REFOLD_CORE_MODE_H_

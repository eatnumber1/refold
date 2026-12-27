// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file that RAR 3 or 4 packed says, one thing after another. With the
// unpacked bytes, the steps are all that it takes to write the packed ones
// again: they are the choices that the packer had.
#ifndef REFOLD_RAR3_STEPS_H_
#define REFOLD_RAR3_STEPS_H_

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/rar3_format.h"

namespace refold {

struct Rar3Step {
  enum class Kind : uint8_t {
    // One byte.
    kLiteral,
    // The last match's distance and length again.
    kRepeat,
    // One of the last four distances: `value` is which, 0 the last.
    kOldDistance,
    // Two bytes from a distance of at most 256.
    kShort,
    kMatch,
    // The same in PPMd: a byte, bytes that are the one before them, and a match
    // that is far or long.
    kPpmdLiteral,
    kPpmdRun,
    kPpmdCopy,
    // The end of a block of LZ: `value` is 1 if the file goes on, else 0 or, if
    // the next file's bytes begin with a block's header, 2.
    kLzEnd,
    // The same of PPMd: `value` is the byte behind the escape.
    kPpmdEnd,
  };
  Kind kind = Kind::kLiteral;
  // Of a literal, the byte as it is packed, before a filter is undone.
  uint8_t value = 0;
  // Of kMatch: whether the code for the distance's low bits said that they are
  // the last ones again.
  bool same_low = false;
  uint32_t length = 0;
  uint32_t distance = 0;
};

// Bits as they stand in the file, the highest first.
struct Rar3Bits {
  uint32_t value = 0;
  uint32_t count = 0;

  bool operator==(const Rar3Bits &) const = default;
};

// The header of a block of LZ.
struct Rar3LzHeader {
  // What was in the bits before it, up to a whole byte.
  uint32_t padding = 0;
  // Of the four codes.
  Rar3Lengths lengths = {};
  // How those are written, from the bit on that says whether they are
  // differences from the last ones.
  std::vector<Rar3Bits> spelling;
};

// The header of a block of PPMd.
struct Rar3PpmdHeader {
  uint32_t padding = 0;
  // All but the highest bit of the first byte (rar3_format.h).
  uint32_t flags = 0;
  // Only if the flags say so.
  uint32_t mebibytes = 0;
  uint8_t escape = 0;
};

// Is told the steps of a packed file in their order.
class Rar3Listener {
 public:
  Rar3Listener() = default;
  virtual ~Rar3Listener();
  Rar3Listener(const Rar3Listener &) = delete;
  Rar3Listener &operator=(const Rar3Listener &) = delete;

  virtual void OnLzBlock(const Rar3LzHeader &header) = 0;
  virtual void OnPpmdBlock(const Rar3PpmdHeader &header) = 0;
  virtual void OnStep(const Rar3Step &step) = 0;
  // A filter's call: its flags, the size of the rest if that needs bytes of its
  // own, and the rest.
  virtual void OnFilter(std::span<const uint8_t> call) = 0;
};

}  // namespace refold

#endif  // REFOLD_RAR3_STEPS_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Follows bytes as machine code of x86, of 32 bits and mostly also of 64: which
// part of an instruction comes next, and what the instructions before it were.
// It is only to foresee bytes from. Of bytes that are no code, or where it
// loses its way, it says something that is as good as any other.
//
// Stored data depends on all of this.
#ifndef REFOLD_X86_PLACE_H_
#define REFOLD_X86_PLACE_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace refold {

class X86Place {
 public:
  void Add(uint8_t byte);

  // Numbers that are the same where code looks alike, from the least that is
  // looked at to the most.
  static constexpr size_t kContexts = 8;
  std::array<uint64_t, kContexts> Contexts() const;

 private:
  enum class Part : uint8_t {
    // A prefix or the operation, its second byte, and what follows it.
    kOperation,
    kSecond,
    kOperands,
    kScale,
    kDistance,
    kNumber,
  };

  void BeginOperation(uint32_t operation);
  // Goes to the distance, the number or the next instruction.
  void AfterOperands();
  void Next();

  Part part_ = Part::kOperation;
  // Whether numbers have 16 bits, and whether there are other prefixes.
  bool is_short_ = false;
  bool has_prefix_ = false;
  // With 256 more if it is one of two bytes.
  uint32_t operation_ = 0;
  uint32_t operands_ = 0;
  uint32_t scale_ = 0;
  // How many bytes of these are left.
  uint32_t distance_ = 0;
  uint32_t number_ = 0;
  // 12 bits for each instruction before, the last one lowest.
  uint64_t before_ = 0;
  uint32_t operands_before_ = 0;
};

}  // namespace refold

#endif  // REFOLD_X86_PLACE_H_

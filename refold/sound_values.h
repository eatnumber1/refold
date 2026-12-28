// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which values the samples of a sound have. A recording that was made louder,
// or had fewer bits, leaves many out. If those that it has are numbered, what
// is foreseen need not say between them.
#ifndef REFOLD_SOUND_VALUES_H_
#define REFOLD_SOUND_VALUES_H_

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace refold {

class SoundValues {
 public:
  // Which there are, in order, from the least.
  using Used = std::bitset<65'536>;
  static constexpr size_t PlaceOf(int16_t value) {
    int32_t place = int32_t{value} + 32'768;
    return static_cast<size_t>(place);
  }

  explicit SoundValues(const Used &used);

  // Of each value its number, and back. The numbers go on from each other, and
  // those of values below 0 are below 0, so all fit. A value that is not used
  // has some number; a number that no value has gives some value.
  void Number(std::span<int16_t> samples) const;
  void Restore(std::span<int16_t> samples) const;

  std::string Write() const;
  // Damaged data gives other values.
  static SoundValues Read(std::string_view bytes);

 private:
  Used used_;
  std::vector<int16_t> numbers_;
  // From the least number on.
  std::vector<int16_t> values_;
  int32_t least_ = 0;
};

}  // namespace refold

#endif  // REFOLD_SOUND_VALUES_H_

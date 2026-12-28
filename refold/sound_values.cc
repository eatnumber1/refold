// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_values.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bedrock/span_of.h"
#include "refold/choice_coder.h"

namespace refold {
namespace {

constexpr int32_t kLeast = -32'768;
constexpr uint32_t kTableBits = 16;

// Values are left out in patterns that come again, so each is foreseen from
// whether those before it are used.
SoundValues::Used Code(ChoiceCoder &coder, const SoundValues::Used &used) {
  SoundValues::Used result;
  uint32_t before = 0;
  for (size_t i = 0; i < used.size(); ++i) {
    std::array<uint32_t, 3> contexts = {before & 0xF, before & 0xFF,
                                        before & 0xFFFF};
    bool is_used = coder.Bit(used[i], 0, contexts);
    result[i] = is_used;
    before = before << 1 | (is_used ? 1U : 0U);
  }
  return result;
}

}  // namespace

SoundValues::SoundValues(const Used &used)
    : used_(used), numbers_(used.size()) {
  for (size_t i = 0; i < used.size(); ++i) {
    auto value = static_cast<int32_t>(i) + kLeast;
    if (value < 0 && used[i]) --least_;
  }
  int32_t next = least_;
  for (size_t i = 0; i < used.size(); ++i) {
    numbers_[i] = static_cast<int16_t>(std::min(next, 32'767));
    if (!used[i]) continue;
    values_.push_back(static_cast<int16_t>(static_cast<int32_t>(i) + kLeast));
    ++next;
  }
}

void SoundValues::Number(std::span<int16_t> samples) const {
  for (int16_t &sample : samples) sample = numbers_[PlaceOf(sample)];
}

void SoundValues::Restore(std::span<int16_t> samples) const {
  if (values_.empty()) return;
  for (int16_t &sample : samples) {
    sample = values_[static_cast<size_t>(std::clamp(
        sample - least_, 0, static_cast<int32_t>(values_.size()) - 1))];
  }
}

std::string SoundValues::Write() const {
  ChoiceCoder coder(kTableBits);
  Code(coder, used_);
  std::vector<uint8_t> bytes = coder.Finish();
  return std::string(bytes.begin(), bytes.end());
}

SoundValues SoundValues::Read(std::string_view bytes) {
  ChoiceCoder coder(kTableBits, bedrock::BlobOf(bytes));
  return SoundValues(Code(coder, {}));
}

}  // namespace refold

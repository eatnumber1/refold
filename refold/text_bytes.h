// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A text in memory as an object.
#ifndef REFOLD_TEXT_BYTES_H_
#define REFOLD_TEXT_BYTES_H_

#include <cstdint>
#include <span>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "refold/core/bytes.h"

namespace refold {

class TextBytes : public Bytes {
 public:
  explicit TextBytes(std::string text) : text_(std::move(text)) {}
  uint64_t size() const override { return text_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;

 private:
  std::string text_;
};

}  // namespace refold

#endif  // REFOLD_TEXT_BYTES_H_

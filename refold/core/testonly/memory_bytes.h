// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object in memory, for tests.
#ifndef REFOLD_CORE_TESTONLY_MEMORY_BYTES_H_
#define REFOLD_CORE_TESTONLY_MEMORY_BYTES_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

// A read that takes in the byte at `bad`, if there is one, fails.
class MemoryBytes : public Bytes {
 public:
  explicit MemoryBytes(std::string content,
                       std::optional<size_t> bad = std::nullopt)
      : content_(std::move(content)), bad_(bad) {}

  uint64_t size() const override;
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;

 private:
  std::string content_;
  std::optional<size_t> bad_;
};

std::unique_ptr<const Bytes> InMemory(std::string_view content);

// `count` bytes from `offset`, and all of them, as text.
absl::StatusOr<std::string> ReadText(const Bytes &bytes, uint64_t offset,
                                     size_t count);
absl::StatusOr<std::string> ReadAll(const Bytes &bytes);

}  // namespace refold

#endif  // REFOLD_CORE_TESTONLY_MEMORY_BYTES_H_

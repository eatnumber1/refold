// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// BLAKE3, the strong hash of what refold reads.
#ifndef REFOLD_HASH_H_
#define REFOLD_HASH_H_

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "blake3.h"

namespace refold {

class Blake3 {
 public:
  Blake3() { blake3_hasher_init(&hasher_); }
  void Update(std::span<const uint8_t> data) {
    blake3_hasher_update(&hasher_, data.data(), data.size());
  }
  // The hash so far, as bytes and in hexadecimal.
  std::array<uint8_t, BLAKE3_OUT_LEN> Digest() const;
  std::string Hex() const;

 private:
  blake3_hasher hasher_;
};

}  // namespace refold

#endif  // REFOLD_HASH_H_

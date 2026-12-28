// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the forms of streams that lie among others have in common, which take
// a file apart into its video, the rest and a record of its headers
// (refold/transport_pack.h, refold/program_stream_pack.h).
//
// Stored data depends on how CodeByte and CodeBytes code.
#ifndef REFOLD_STREAM_PARTS_H_
#define REFOLD_STREAM_PARTS_H_

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/choice_coder.h"
#include "refold/core/bytes.h"

namespace refold {

// Codes the lowest 8 bits of `value`, as ChoiceCoder does a bit.
uint8_t CodeByte(ChoiceCoder &coder, uint32_t value, uint32_t kind,
                 std::initializer_list<uint32_t> contexts);

// Codes bytes of which most are as they were `before`, which has at least as
// many, and puts them there. The first is at `place` in what they are part of.
void CodeBytes(ChoiceCoder &coder, std::span<uint8_t> bytes,
               std::span<uint8_t> before, uint32_t kind, uint32_t place = 0);

// The bytes of `file` from `offset` on, up to `most` of them.
absl::StatusOr<std::vector<uint8_t>> ReadPart(const Bytes &file,
                                              uint64_t offset, uint64_t most);

// Writes one of the parts.
class PartWriter {
 public:
  // `file` is empty, and must outlive this.
  explicit PartWriter(const bedrock::FileDescriptor &file) : file_(file) {}

  void Add(std::span<const uint8_t> bytes) {
    waiting_.insert(waiting_.end(), bytes.begin(), bytes.end());
  }
  // How many bytes were added since Write, and how many it has written.
  size_t waiting() const { return waiting_.size(); }
  uint64_t written() const { return written_; }
  absl::Status Write();

 private:
  const bedrock::FileDescriptor &file_;
  std::vector<uint8_t> waiting_;
  uint64_t written_ = 0;
};

}  // namespace refold

#endif  // REFOLD_STREAM_PARTS_H_

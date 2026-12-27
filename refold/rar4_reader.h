// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the members of rar archives from before RAR 5, with refold's own
// decoder (rar3_decoder.h).
#ifndef REFOLD_RAR4_READER_H_
#define REFOLD_RAR4_READER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/byte_source.h"
#include "refold/clocks.h"
#include "refold/hash.h"
#include "refold/rar3_decoder.h"
#include "refold/rar_archive.h"
#include "refold/stream_reader.h"

namespace refold {

class Rar4Reader final : public StreamReader {
 public:
  // `archive` is what ReadRarArchive found in the volumes. All must outlive the
  // reader.
  Rar4Reader(
      std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes,
      const RarArchive &archive, const bedrock::TerminationFlag &stop);

  absl::StatusOr<std::optional<StreamEntry>> Next() override;
  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;
  bool can_go_on() const override { return can_go_on_; }
  absl::StatusOr<std::vector<std::string>> HashVolumes() override;
  uint64_t bytes_after_end() const override { return 0; }
  const Clocks &hash_clocks() const override { return hash_clocks_; }

 private:
  struct Volume {
    const bedrock::FileDescriptor *absl_nonnull file;
    uint64_t offset = 0;
    Blake3 hash;
  };
  // The packed bytes of one member, in all of its volumes.
  class Packed final : public ByteSource {
   public:
    Packed(Rar4Reader &reader, std::span<const RarMember::Part> parts)
        : reader_(reader), parts_(parts) {}
    absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;

   private:
    Rar4Reader &reader_;
    std::span<const RarMember::Part> parts_;
    // Of the first of them.
    uint64_t done_ = 0;
  };

  // Goes on with a volume, whose every byte is read once and hashed.
  absl::StatusOr<size_t> ReadVolume(Volume &volume, std::span<uint8_t> out);
  absl::Status ReadTo(Volume &volume, uint64_t offset);

  std::vector<Volume> volumes_;
  const RarArchive &archive_;
  const bedrock::TerminationFlag &stop_;
  std::vector<uint8_t> scratch_;
  bool can_go_on_ = true;
  Clocks hash_clocks_;

  size_t next_ = 0;
  // The member that Next() returned last, null before the first.
  const RarMember *absl_nullable member_ = nullptr;
  std::optional<Packed> packed_;
  // Whether some of member_ was unpacked, and whether all of it was.
  bool began_ = false;
  bool ended_ = false;
  // Why a solid member cannot be unpacked after the last one.
  absl::Status solid_status_;
  Rar3Decoder decoder_;
};

}  // namespace refold

#endif  // REFOLD_RAR4_READER_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file that gzip, bzip2, xz or zstd made unpacks to. libarchive can do
// that too, but it does not check a gzip file's checksums, and what it has
// unpacked just before an error is lost.
#ifndef REFOLD_UNPACKING_SOURCE_H_
#define REFOLD_UNPACKING_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/termination_signals.h"
#include "refold/byte_source.h"
#include "refold/clocks.h"
#include "refold/hash.h"

namespace refold {

class UnpackingSource : public ByteSource {
 public:
  // `program` is one of the names above, as ContentTypeOf has them;
  // kInvalidArgument for another. `stop` must outlive the source.
  static absl::StatusOr<std::unique_ptr<UnpackingSource>> Create(
      std::string_view program, std::unique_ptr<ByteSource> packed,
      const bedrock::TerminationFlag &stop);
  ~UnpackingSource() override;

  // The file may have several streams, one after the other. An error comes
  // after all that could be unpacked before it: kDataLoss if the file is cut or
  // damaged, kUnimplemented if it needs more than 1 GiB for its dictionary,
  // kCancelled soon after `stop` is set, and else that of `packed`.
  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;

  // Reads what is left of `packed`, and returns the BLAKE3 of all of it.
  absl::StatusOr<std::string> HashPacked();
  // How many of the bytes behind the last stream are not zero, once HashPacked
  // has read them.
  uint64_t bytes_after_end() const { return bytes_after_end_; }
  // What the hash took so far.
  const Clocks &hash_clocks() const { return hash_clocks_; }

  // One of the libraries.
  class Codec;

 private:
  UnpackingSource(std::unique_ptr<Codec> codec,
                  std::unique_ptr<ByteSource> packed,
                  const bedrock::TerminationFlag &stop);

  absl::StatusOr<size_t> TryRead(std::span<uint8_t> out);
  // Begins the next stream, if there is one.
  absl::Status BeginStream();
  // Adds to input(); false at the end of `packed`.
  absl::StatusOr<bool> Refill();
  std::span<const uint8_t> input() const {
    return std::span(buffer_).subspan(input_begin_, input_end_ - input_begin_);
  }

  std::unique_ptr<Codec> codec_;
  std::unique_ptr<ByteSource> packed_;
  const bedrock::TerminationFlag &stop_;
  std::vector<uint8_t> buffer_;
  size_t input_begin_ = 0;
  size_t input_end_ = 0;
  bool in_stream_ = false;
  bool is_first_ = true;
  bool ended_ = false;
  // The error that ended it.
  absl::Status status_;
  Blake3 hash_;
  Clocks hash_clocks_;
  uint64_t bytes_after_end_ = 0;
};

// Whether these are the bytes of a tar archive. An archive of nothing is all
// zeros, as are the first bytes of many another file, so all of that is read.
// kDataLoss if the bytes end in one before that is known.
absl::StatusOr<bool> IsTar(ByteSource &source);

}  // namespace refold

#endif  // REFOLD_UNPACKING_SOURCE_H_

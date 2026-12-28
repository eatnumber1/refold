// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A small store as a text, and what it has. Every released form of the store
// has one that is never made again, for each later refold to read (DESIGN.md,
// "Better compression in later versions").
#ifndef REFOLD_STORE_SAMPLE_H_
#define REFOLD_STORE_SAMPLE_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace refold {

struct StoreSample {
  // What DescribeStore said of it when it was made.
  std::vector<std::string> has;
  // The contents of each file of the store's directory, by path.
  std::map<std::string, std::string> files;

  bool operator==(const StoreSample &) const = default;
};

// Of a store that this refold makes of data that is made up. It has at least
// one of everything that a store may write down. Directories for it are made in
// `scratch`.
absl::StatusOr<StoreSample> MakeStoreSample(const std::string &scratch);

std::string EncodeStoreSample(const StoreSample &sample);
absl::StatusOr<StoreSample> DecodeStoreSample(std::string_view text);

// Writes its files to `directory`, which must not exist.
absl::Status UnpackStoreSample(const StoreSample &sample,
                               const std::string &directory);

// Reads all that the store at `directory` has, as the later refold does, and
// says what that is, a line for each. A later one may say more, but never a
// line in another way: the old samples have it as it was. An error if an object
// cannot be read, unless it only was a file outside.
absl::StatusOr<std::vector<std::string>> DescribeStore(
    const std::string &directory, const std::string &scratch);

}  // namespace refold

#endif  // REFOLD_STORE_SAMPLE_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/test_sounds.h"

#include <cstddef>
#include <string>

#include "absl/status/statusor.h"
#include "bedrock/testonly/files.h"

namespace refold {

absl::StatusOr<std::string> ReadTestAdx(size_t channels) {
  return bedrock::ReadFileToString(channels == 1
                                       ? "refold/testonly/one_channel.adx"
                                       : "refold/testonly/two_channels.adx");
}

}  // namespace refold

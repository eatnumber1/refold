// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the sample of a store that this refold makes (store_sample.h).
#include <cstdio>
#include <string>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "refold/store_sample.h"

int main() {
  absl::StatusOr<refold::StoreSample> sample = refold::MakeStoreSample("/tmp");
  if (!sample.ok()) {
    absl::FPrintF(stderr, "%s\n", sample.status().ToString());
    return 1;
  }
  std::string text = refold::EncodeStoreSample(*sample);
  bool is_written = absl::PrintF("%s", text) >= 0 && std::fflush(stdout) == 0;
  return is_written ? 0 : 1;
}

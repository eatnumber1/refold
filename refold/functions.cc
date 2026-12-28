// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/functions.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/archive_functions.h"
#include "refold/cd_image_split.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/deflate_pack.h"
#include "refold/disc_functions.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/h264_pack.h"
#include "refold/isolated.h"
#include "refold/lossless_tiles.h"
#include "refold/rar3_pack.h"
#include "refold/sensor_pack.h"
#include "refold/store.h"
#include "refold/transport_pack.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

class Joiner : public Function {
 public:
  std::string_view name() const override { return "join"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (!parameters.empty()) {
      return absl::InvalidArgumentError("join has no parameters");
    }
    return Join(std::move(inputs));
  }
};

}  // namespace

std::shared_ptr<const Function> JoinFunction() {
  return std::make_shared<Joiner>();
}

Functions AllFunctions(const std::string &scratch) {
  // Each takes a file number, and memory of its own.
  constexpr size_t kMostWaiting = 32;
  Functions functions = Isolated(
      {ChdImageFunction(), UnpackFunction(scratch), UnrarFunction(scratch),
       Unrar4Function(scratch), UnxzFunction(), DeflatePackFunction(),
       Rar4PackFunction(), SubchannelFunction(), GameCubeDiscFunction(),
       GczFunction(), CdImageFunction(), H264PackFunction(),
       H264DeepPackFunction(), SensorPictureFunction(), LosslessTilesFunction(),
       LensPictureFunction(), TransportStreamFunction()},
      kMostWaiting);
  for (const auto &function : {JoinFunction(), SliceFunction(),
                               GatherFunction(), ShortGatherFunction()}) {
    functions.push_back(function);
  }
  return functions;
}

}  // namespace refold

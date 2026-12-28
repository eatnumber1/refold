// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/functions.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "refold/adpcm_pack.h"
#include "refold/archive_functions.h"
#include "refold/cd_image_split.h"
#include "refold/core/pieces.h"
#include "refold/deflate_pack.h"
#include "refold/disc_functions.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/general_pack.h"
#include "refold/h264_pack.h"
#include "refold/h265_pack.h"
#include "refold/isolated.h"
#include "refold/join_function.h"
#include "refold/jpeg_pack.h"
#include "refold/lossless_tiles.h"
#include "refold/program_stream_pack.h"
#include "refold/rar3_pack.h"
#include "refold/sensor_pack.h"
#include "refold/sound_pack.h"
#include "refold/store.h"
#include "refold/transport_pack.h"
#include "refold/xz_blocks.h"

namespace refold {

Functions AllFunctions(const std::string &scratch) {
  // Each takes a file number, and memory of its own.
  constexpr size_t kMostWaiting = 32;
  // What a process of this one keeps is large, and took long to make. So many
  // small objects may wait, and few large ones.
  Functions large = DecodingFunctions(scratch);
  std::string_view name = GeneralDeepPackFunction()->name();
  auto others = std::ranges::stable_partition(
      large, [&](const auto &function) { return function->name() == name; });
  Functions small(others.begin(), others.end());
  large.erase(others.begin(), others.end());
  Functions functions = Isolated(small, {.processes = kMostWaiting});
  for (auto &function : Isolated(large, {.processes = kMostWaiting,
                                         .bytes = 4 * kMostGeneralKept,
                                         .bytes_of_each = kMostGeneralKept})) {
    functions.push_back(std::move(function));
  }
  for (const auto &function : OrderingFunctions()) {
    functions.push_back(function);
  }
  return functions;
}

Functions DecodingFunctions(const std::string &scratch) {
  return {ChdImageFunction(),
          UnpackFunction(scratch),
          CheckpointedUnpackFunction(scratch),
          UnrarFunction(scratch),
          Unrar4Function(scratch),
          CheckpointedUnrar4Function(scratch),
          UnxzFunction(),
          DeflatePackFunction(),
          Rar4PackFunction(),
          SubchannelFunction(),
          GameCubeDiscFunction(),
          GczFunction(),
          CdImageFunction(),
          H264PackFunction(),
          H264DeepPackFunction(),
          H265PackFunction(),
          JpegPackFunction(),
          SensorPictureFunction(),
          LosslessTilesFunction(),
          LensPictureFunction(),
          TransportStreamFunction(),
          ProgramStreamFunction(),
          SoundFunction(),
          DeepSoundFunction(),
          AdpcmFunction(),
          GeneralDeepPackFunction()};
}

Functions OrderingFunctions() {
  return {JoinFunction(), SliceFunction(), GatherFunction(),
          ShortGatherFunction()};
}

}  // namespace refold

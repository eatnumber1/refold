// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/functions.h"

#include <cstddef>
#include <memory>
#include <string>

#include "refold/archive_functions.h"
#include "refold/cd_image_split.h"
#include "refold/core/pieces.h"
#include "refold/deflate_pack.h"
#include "refold/disc_functions.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/general_pack.h"
#include "refold/h264_pack.h"
#include "refold/isolated.h"
#include "refold/join_function.h"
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
  Functions functions = Isolated({ChdImageFunction(),
                                  UnpackFunction(scratch),
                                  UnrarFunction(scratch),
                                  Unrar4Function(scratch),
                                  UnxzFunction(),
                                  DeflatePackFunction(),
                                  Rar4PackFunction(),
                                  SubchannelFunction(),
                                  GameCubeDiscFunction(),
                                  GczFunction(),
                                  CdImageFunction(),
                                  H264PackFunction(),
                                  H264DeepPackFunction(),
                                  SensorPictureFunction(),
                                  LosslessTilesFunction(),
                                  LensPictureFunction(),
                                  TransportStreamFunction(),
                                  ProgramStreamFunction(),
                                  SoundFunction(),
                                  DeepSoundFunction(),
                                  GeneralDeepPackFunction()},
                                 kMostWaiting);
  for (const auto &function : {JoinFunction(), SliceFunction(),
                               GatherFunction(), ShortGatherFunction()}) {
    functions.push_back(function);
  }
  return functions;
}

}  // namespace refold

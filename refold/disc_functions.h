// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that make the files of a CD image from what is stored of it.
#ifndef REFOLD_DISC_FUNCTIONS_H_
#define REFOLD_DISC_FUNCTIONS_H_

#include <cstdint>
#include <memory>
#include <string>

#include "refold/core/pieces.h"

namespace refold {

// "chd-image": a stretch of the image that its one input, a CHD, has. The
// parameters are its offset and its size, each 8 bytes, little-endian.
std::shared_ptr<const Function> ChdImageFunction();
std::string ChdImageParameters(uint64_t offset, uint64_t size);

// "subchannel": the subchannel data that its one input has in the form of
// subchannel_codec.h. It has no parameters.
std::shared_ptr<const Function> SubchannelFunction();

}  // namespace refold

#endif  // REFOLD_DISC_FUNCTIONS_H_

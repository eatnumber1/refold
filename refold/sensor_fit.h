// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the weights with which the samples of a sensor are foreseen best
// (refold/sensor_model.h). Whatever it finds gives the samples back, so it may
// change at any time and use floating point.
#ifndef REFOLD_SENSOR_FIT_H_
#define REFOLD_SENSOR_FIT_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "refold/sensor_model.h"

namespace refold {

// A sound model for WriteSensorChunk, of whole rows of `width`, which is 2 or
// more. `has_lenses` is as in the model. nullopt if the samples are too large
// for one.
std::optional<SensorModel> FitSensorModel(size_t width,
                                          std::span<const uint16_t> samples,
                                          bool has_lenses = false);

}  // namespace refold

#endif  // REFOLD_SENSOR_FIT_H_

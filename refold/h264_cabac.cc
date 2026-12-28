// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_cabac.h"

#include <cstdint>
#include <vector>

#include "refold/h264_cabac_step.h"

namespace refold {

void CabacReader::ReadAhead() {
  while (state_.ahead <= 40) {
    uint8_t next = at_ < data_.size() ? data_[at_] : uint8_t{0};
    ++at_;
    state_.value = state_.value << 8 | next;
    state_.ahead += 8;
  }
  // The offset begins with the first 9 bits.
  if (!started_) {
    state_.ahead -= 9;
    starts_right_ = state_.value >> state_.ahead < state_.range;
  }
  started_ = true;
}

void CabacWriter::Terminate(bool bit) {
  WriteCabacTerminate(state_, bit);
  if (!bit) return Drain();
  uint32_t padding = (8 - state_.bits % 8) % 8;
  state_.low <<= padding;
  state_.bits += padding;
  while (state_.bits > 0) Put(TakeCabacByte(state_));
  Put({.any = true, .first = state_.pending, .run = state_.run, .rest = 0xFF});
}

void CabacWriter::Put(const CabacBytes &bytes) {
  if (!bytes.any) return;
  out_.push_back(bytes.first);
  out_.insert(out_.end(), bytes.run, bytes.rest);
}

}  // namespace refold

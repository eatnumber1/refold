// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_numbers_out.h"

#include <cstddef>
#include <cstdint>

#include "refold/jpeg_headers.h"
#include "refold/jpeg_huffman.h"
#include "refold/lossless_jpeg_step.h"

namespace refold {
namespace {

// Sixteen zeros.
constexpr uint32_t kManyZeros = 0xF0;

}  // namespace

bool JpegNumbersOut::Symbol(const JpegHuffmanCode &code, uint32_t symbol) {
  const JpegHuffmanCode::Code &found = code.Of(static_cast<uint8_t>(symbol));
  bits_.Put(found.code, found.bits);
  return found.bits != 0;
}

bool JpegNumbersOut::First(const JpegHuffmanCode &code, size_t component,
                           int16_t value) {
  int16_t &before = state_.firsts.at(component);
  JpegDistance distance = JpegDistanceOf(static_cast<uint16_t>(value),
                                         static_cast<uint16_t>(before));
  before = value;
  if (distance.bits == kMostJpegBits || !Symbol(code, distance.bits)) {
    return false;
  }
  bits_.Put(distance.value, distance.bits);
  return true;
}

bool JpegNumbersOut::Other(const JpegHuffmanCode &code, uint32_t zeros,
                           int16_t value) {
  for (; zeros >= 16; zeros -= 16) {
    if (!Symbol(code, kManyZeros)) return false;
  }
  JpegDistance distance = JpegDistanceOf(static_cast<uint16_t>(value), 0);
  if (distance.bits == kMostJpegBits ||
      !Symbol(code, zeros << 4 | distance.bits)) {
    return false;
  }
  bits_.Put(distance.value, distance.bits);
  return true;
}

void JpegNumbersOut::Restart(uint32_t number) {
  bits_.Fill(state_.fills_with_ones);
  out_.push_back(0xFF);
  out_.push_back(static_cast<uint8_t>(kFirstJpegRestart + number % 8));
  state_.firsts = {};
}

void JpegNumbersOut::Finish(bool is_last) {
  if (is_last) bits_.Fill(state_.fills_with_ones);
  state_.left = bits_.left();
}

}  // namespace refold

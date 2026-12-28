// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic coder of H.264's CABAC (ITU-T H.264, 9.3.1.2, 9.3.3.2 and
// 9.3.4.2 to 9.3.4.5), and its reverse. An H.264 stream leaves a coder nothing
// to choose: what CabacReader reads of any bytes, CabacWriter makes into the
// same bytes again. So the binary decisions can be stored in a better way.
#ifndef REFOLD_H264_CABAC_H_
#define REFOLD_H264_CABAC_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/h264_cabac_step.h"

namespace refold {

class CabacReader {
 public:
  // `data` begins with the codeword, and must outlive the reader.
  explicit CabacReader(std::span<const uint8_t> data) : data_(data) {}

  bool Decision(CabacContext &context) {
    Fill();
    return ReadCabacDecision(state_, context);
  }
  bool Bypass() {
    Fill();
    return ReadCabacBypass(state_);
  }
  bool Terminate() {
    Fill();
    return ReadCabacTerminate(state_);
  }

  // How many bits of `data` the decisions so far were read from. After a
  // Terminate that gave true these are the codeword, and the last of them is
  // the stop bit. More than `data` has if it ended too early.
  size_t position() const { return at_ * 8 - state_.ahead; }
  // After a Terminate that gave true: whether CabacWriter makes the same bits
  // again of what was read. That needs a first offset within the range, and a
  // stop bit at the end; the rest is proven (core/proof/cabac_step_proof.cc).
  bool ends_right() const {
    size_t last = position() - 1;
    return starts_right_ && last / 8 < data_.size() &&
           (data_[last / 8] >> (7 - last % 8) & 1) != 0;
  }

 private:
  void Fill() {
    if (state_.ahead < kCabacStepBits) [[unlikely]] {
      ReadAhead();
    }
  }
  void ReadAhead();

  std::span<const uint8_t> data_;
  // Past the end, zeros are read.
  size_t at_ = 0;
  CabacReaderState state_{.value = 0, .range = 510, .ahead = 0};
  bool started_ = false;
  bool starts_right_ = false;
};

// Appends to `out`, which must outlive the writer.
class CabacWriter {
 public:
  explicit CabacWriter(std::vector<uint8_t> &out) : out_(out) {}

  void Decision(CabacContext &context, bool bit) {
    WriteCabacDecision(state_, context, bit);
    Drain();
  }
  void Bypass(bool bit) {
    WriteCabacBypass(state_, bit);
    Drain();
  }
  // True ends the codeword with its stop bit, and fills its last byte with
  // zeros. Nothing may be written after it.
  void Terminate(bool bit);
  // Begins another codeword.
  void Restart() { state_ = CabacWriterState(); }

 private:
  void Drain() {
    while (state_.bits > kCabacMostBits - 8) Put(TakeCabacByte(state_));
  }
  void Put(const CabacBytes &bytes);

  std::vector<uint8_t> &out_;
  CabacWriterState state_;
};

}  // namespace refold

#endif  // REFOLD_H264_CABAC_H_

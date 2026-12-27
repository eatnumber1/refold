// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic coder of H.264's CABAC (ITU-T H.264, 9.3.1.2, 9.3.3.2 and
// 9.3.4.2 to 9.3.4.5), and its reverse. An H.264 stream leaves a coder nothing
// to choose: what CabacReader reads of any bytes, CabacWriter makes into the
// same bytes again. So the binary decisions can be stored in a better way.
//
// Each step is a function without a long loop, for the proof
// (refold/core/proof/cabac_step_proof.cc).
#ifndef REFOLD_H264_CABAC_H_
#define REFOLD_H264_CABAC_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace refold {

// How likely a decision is: the standard's pStateIdx (0 to 62) times two, plus
// valMPS, the likelier value.
using CabacContext = uint8_t;
inline constexpr CabacContext kCabacContexts = 126;

// The front of `value` is the standard's codIOffset, and the last `ahead` bits
// of it are the next ones of the stream.
struct CabacReaderState {
  uint64_t value = 0;
  uint32_t range = 510;
  uint32_t ahead = 0;
};

// The most bits that one step reads.
inline constexpr uint32_t kCabacStepBits = 8;

// Each needs `ahead` to be at least kCabacStepBits, and `context` to be less
// than kCabacContexts.
bool ReadCabacDecision(CabacReaderState &state, CabacContext &context);
// The part of a decision that is arithmetic: whether it is the likelier value,
// if the other one has `less_likely` of the range. At least 2 are for each.
bool ReadCabacPart(CabacReaderState &state, uint32_t less_likely);
bool ReadCabacBypass(CabacReaderState &state);
// True ends the codeword.
bool ReadCabacTerminate(CabacReaderState &state);

// The bytes that are certain are out. The others are `pending`, `run` bytes of
// 0xFF, and the last `bits` bits of `low`; a carry into the bit above those is
// still to be added to the bytes before.
struct CabacWriterState {
  uint64_t low = 0;
  uint32_t range = 510;
  uint32_t bits = 9;
  bool has_pending = false;
  uint8_t pending = 0;
  uint64_t run = 0;
};

// Each needs `bits` to be at most kCabacMostBits.
inline constexpr uint32_t kCabacMostBits = 48;
void WriteCabacDecision(CabacWriterState &state, CabacContext &context,
                        bool bit);
void WriteCabacPart(CabacWriterState &state, uint32_t less_likely, bool likely);
void WriteCabacBypass(CabacWriterState &state, bool bit);
void WriteCabacTerminate(CabacWriterState &state, bool bit);

// If `any`, the byte `first`, and after it `run` times the byte `rest`.
struct CabacBytes {
  bool any = false;
  uint8_t first = 0;
  uint64_t run = 0;
  uint8_t rest = 0;
};

// Moves the first 8 of the `bits` bits out of `low`. Between two steps, at
// least 16 others have to stay.
CabacBytes TakeCabacByte(CabacWriterState &state);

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

 private:
  void Fill();

  std::span<const uint8_t> data_;
  // Past the end, zeros are read.
  size_t at_ = 0;
  CabacReaderState state_{.value = 0, .range = 510, .ahead = 0};
  bool started_ = false;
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

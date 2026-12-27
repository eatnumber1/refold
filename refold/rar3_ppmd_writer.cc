// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_ppmd_writer.h"

#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/sdk.h"

extern "C" {
// Of the patched encoder (third_party/lzma_sdk/ppmd7a_encoder.patch).
void Ppmd7a_Init_RangeEnc(CPpmd7 *p);
void Ppmd7a_Flush_RangeEnc(CPpmd7 *p);
void Ppmd7a_EncodeSymbol(CPpmd7 *p, int symbol);
}

namespace refold {

Rar3PpmdWriter::Rar3PpmdWriter(std::vector<uint8_t> &out)
    : output_({.interface = {.Write = &WriteByte}, .bytes = &out}) {
  Ppmd7_Construct(&model_);
  model_.rc.enc.Stream = &output_.interface;
}

Rar3PpmdWriter::~Rar3PpmdWriter() { Ppmd7_Free(&model_, SdkAllocator()); }

void Rar3PpmdWriter::WriteByte(IByteOutPtr interface, Byte byte) {
  reinterpret_cast<Output *>(const_cast<IByteOut *>(interface))
      ->bytes->push_back(byte);
}

absl::Status Rar3PpmdWriter::NewModel(uint32_t order, uint32_t mebibytes) {
  has_model_ = false;
  if (order < PPMD7_MIN_ORDER || order > PPMD7_MAX_ORDER || mebibytes < 1 ||
      mebibytes > 256) {
    return absl::DataLossError("Not a model of RAR 3 or 4");
  }
  if (!Ppmd7_Alloc(&model_, mebibytes << 20, SdkAllocator())) {
    return absl::ResourceExhaustedError("No memory for a PPMd model");
  }
  Ppmd7_Init(&model_, order);
  has_model_ = true;
  learned_ = 0;
  return absl::OkStatus();
}

void Rar3PpmdWriter::BeginBlock() { Ppmd7a_Init_RangeEnc(&model_); }

void Rar3PpmdWriter::Put(uint8_t symbol) {
  // The text of what was learned grows by one byte or stays, or loses that
  // byte again. Only where the model begins anew does it lose more, or all.
  const Byte *before = model_.Text;
  Ppmd7a_EncodeSymbol(&model_, symbol);
  ++learned_;
  ++written_;
  if (before - model_.Text > 1) learned_ = 0;
}

void Rar3PpmdWriter::EndBlock() { Ppmd7a_Flush_RangeEnc(&model_); }

Rar3PpmdWriter::Coder Rar3PpmdWriter::coder() const {
  return {.low = static_cast<uint32_t>(model_.rc.enc.Low),
          .range = model_.rc.enc.Range};
}

void Rar3PpmdWriter::set_coder(const Coder &coder) {
  model_.rc.enc.Low = coder.low;
  model_.rc.enc.Range = coder.range;
}

}  // namespace refold

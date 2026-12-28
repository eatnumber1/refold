// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The model of the LZMA SDK's PPMd7 decoder, which 7z and RAR 3 use, as bytes
// for a checkpoint.
#ifndef REFOLD_PPMD_STATE_H_
#define REFOLD_PPMD_STATE_H_

#include <string>

#include "absl/status/status.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/core/encoding.h"

namespace refold {

// Zeroes the memory of a model that was just allocated, so that what is saved
// of it hangs on nothing but the stream.
void ClearPpmdMemory(CPpmd7 &model);

// Appends the model and its range decoder, but for the stream that that reads.
// Of the memory of the model only what is in use.
void SavePpmdModel(const CPpmd7 &model, std::string &state);

// The same back, into a model that has as much memory. kDataLoss for one that
// is cut or uses more. What is damaged within its memory is not found: the
// decoder then reads or writes anywhere.
absl::Status RestorePpmdModel(Decoder &state, CPpmd7 &model);

}  // namespace refold

#endif  // REFOLD_PPMD_STATE_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// PPMd as RAR 3 and 4 pack with it. All that the packer chose is the order and
// the memory of a model, so the same symbols give the same bytes again.
#ifndef REFOLD_RAR3_PPMD_WRITER_H_
#define REFOLD_RAR3_PPMD_WRITER_H_

#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"

namespace refold {

class Rar3PpmdWriter {
 public:
  // Appends to `out`, which must outlive it.
  explicit Rar3PpmdWriter(std::vector<uint8_t> &out);
  ~Rar3PpmdWriter();
  Rar3PpmdWriter(const Rar3PpmdWriter &) = delete;
  Rar3PpmdWriter &operator=(const Rar3PpmdWriter &) = delete;

  // Begins with a model that knows nothing. kDataLoss for an order that is not
  // one.
  absl::Status NewModel(uint32_t order, uint32_t mebibytes);
  void Forget() { has_model_ = false; }
  bool has_model() const { return has_model_; }

  // A block has its own coder, but may go on with the model of the last one,
  // which it must have.
  void BeginBlock();
  void Put(uint8_t symbol);
  void EndBlock();

  // How many symbols the model has learned from. One whose memory is full
  // begins anew, and then so does this. So they and no others make the model.
  uint64_t learned() const { return learned_; }
  // How many symbols there were in all, of every model.
  uint64_t written() const { return written_; }

  // Where the coder is within a block.
  struct Coder {
    uint32_t low = 0;
    uint32_t range = 0;
  };
  Coder coder() const;
  void set_coder(const Coder &coder);

 private:
  struct Output {
    // First, so that the SDK's pointer to it is a pointer to the whole.
    IByteOut interface;
    std::vector<uint8_t> *bytes;
  };
  static void WriteByte(IByteOutPtr interface, Byte byte);

  Output output_;
  CPpmd7 model_;
  bool has_model_ = false;
  uint64_t learned_ = 0;
  uint64_t written_ = 0;
};

}  // namespace refold

#endif  // REFOLD_RAR3_PPMD_WRITER_H_

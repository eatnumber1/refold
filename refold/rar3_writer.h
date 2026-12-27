// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes what RAR 3 or 4 packed again, from the steps that the packer took
// (rar3_steps.h).
#ifndef REFOLD_RAR3_WRITER_H_
#define REFOLD_RAR3_WRITER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "refold/rar3_format.h"
#include "refold/rar3_ppmd_writer.h"
#include "refold/rar3_steps.h"

namespace refold {

class Rar3Writer {
 public:
  Rar3Writer() : ppmd_(out_) {}
  Rar3Writer(const Rar3Writer &) = delete;
  Rar3Writer &operator=(const Rar3Writer &) = delete;

  // The files of an archive follow one another, each from Begin to End. One
  // that is not solid needs nothing of those before it.
  void Begin(bool solid);
  absl::Status PutLzBlock(const Rar3LzHeader &header);
  absl::Status PutPpmdBlock(const Rar3PpmdHeader &header);
  // kDataLoss for a step that the block that it is in cannot say, or that is in
  // none.
  absl::Status PutStep(const Rar3Step &step);
  absl::Status PutFilter(std::span<const uint8_t> call);
  // `padding` are the bits up to a whole byte.
  void End(uint32_t padding);

  // Whole bytes that were written, which the caller may take out. The bits of
  // the next one are in the state.
  std::vector<uint8_t> &out() { return out_; }

  // All that the next bytes depend on, but for the steps and the model of PPMd.
  struct State {
    enum class Block : uint8_t { kNone, kLz, kPpmd };
    Block block = Block::kNone;
    // Fewer than 8.
    uint32_t bit_count = 0;
    uint32_t bits = 0;
    // The low bits of the last long distance, and for how many more distances
    // they are said already.
    uint32_t low = 0;
    int low_repeats = 0;
    Rar3Lengths lengths = {};
    uint8_t escape = kFirstEscape;
    Rar3PpmdWriter::Coder coder = {};
  };
  // Within a file, too.
  State state() const;
  // Goes on from `state`. The model has to be made in ppmd() first. kDataLoss
  // if the state cannot be one.
  absl::Status Resume(const State &state);

  Rar3PpmdWriter &ppmd() { return ppmd_; }
  const Rar3PpmdWriter &ppmd() const { return ppmd_; }

  // The symbols of PPMd that say a step, or a filter's call.
  static void PpmdSymbols(const Rar3Step &step, uint8_t escape,
                          std::vector<uint8_t> &symbols);
  static void PpmdSymbols(std::span<const uint8_t> call, uint8_t escape,
                          std::vector<uint8_t> &symbols);

 private:
  static constexpr uint8_t kFirstEscape = 2;

  // The bits of each symbol of a prefix code.
  class Code {
   public:
    // kDataLoss if there are more than such a code can have.
    absl::Status Init(std::span<const uint8_t> lengths);
    Rar3Bits operator[](size_t symbol) const { return words_[symbol]; }

   private:
    std::array<Rar3Bits, kRar3MainSymbols> words_ = {};
  };

  absl::Status InitCodes();
  void Bits(Rar3Bits bits);
  // False if the code has no such symbol.
  [[nodiscard]] bool Symbol(const Code &code, size_t symbol);
  // The symbol that the value belongs to, and the rest of it.
  template <size_t kSize>
  [[nodiscard]] bool Value(const Code &code, size_t first_symbol,
                           const std::array<Rar3Base, kSize> &bases,
                           uint32_t value);
  bool PutLz(const Rar3Step &step);
  bool PutDistance(const Rar3Step &step);
  void PutPpmd();

  std::vector<uint8_t> out_;
  State state_;
  Rar3PpmdWriter ppmd_;
  Code main_code_;
  Code distance_code_;
  Code low_distance_code_;
  Code length_code_;
  std::vector<uint8_t> symbols_;
};

}  // namespace refold

#endif  // REFOLD_RAR3_WRITER_H_

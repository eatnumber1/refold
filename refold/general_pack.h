// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Bytes of any kind in the least room that refold knows, for the deep archive:
// GeneralModel (refold/general_model.h) foresees each bit, and what it did not
// foresee is written. It reads as slowly as it writes, some 10 kB a second.
#ifndef REFOLD_GENERAL_PACK_H_
#define REFOLD_GENERAL_PACK_H_

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/general_model.h"

namespace refold {

// Machine code whose calls are written as places (refold/branch_step.h).
enum class BranchCode : uint8_t { kNone, kX86, kPowerPc };
inline constexpr size_t kBranchCodes = 3;

// How a chunk is packed. It says it itself, so whoever packs may choose
// anything, and find better choices later.
struct GeneralSettings {
  BranchCode code = BranchCode::kNone;
  // Which of GeneralContexts() are looked at. At least one.
  std::bitset<GeneralModel::kMostContexts> contexts;
  // GeneralModel::Options::table_bits: reading takes 2^(6 + table_bits) bytes.
  uint32_t table_bits = GeneralModel::kFewestTableBits;
};

// All contexts that a chunk may name, by their numbers. One that is stored
// never changes, and new ones go to the end.
std::span<const GeneralContext> GeneralContexts();

// Settings with all contexts. The table is for `size` bytes, and takes at most
// 2^(6 + most_table_bits).
GeneralSettings UsualGeneralSettings(BranchCode code, size_t size,
                                     uint32_t most_table_bits);

// Both directions of a chunk without its header. Whatever `packed` is, `size`
// bytes come out.
std::vector<uint8_t> PackGeneral(std::span<const uint8_t> bytes,
                                 const GeneralSettings &settings);
std::vector<uint8_t> UnpackGeneral(std::span<const uint8_t> packed, size_t size,
                                   const GeneralSettings &settings);

struct GeneralPackOptions {
  // Of how many bytes each chunk is. Nothing is learned from one for the next,
  // and who reads a chunk has it in memory.
  static constexpr size_t kMostChunk = size_t{1} << 30;
  size_t chunk = size_t{1} << 28;
  uint32_t most_table_bits = 24;
  // How many bytes of a chunk are packed to see what code it is.
  size_t sample = size_t{1} << 20;
  // Instead of the usual ones. kInvalidArgument if no chunk may have them.
  std::optional<GeneralSettings> settings;
};

// Writes `bytes` to the empty file `out`, and returns how many bytes that took.
absl::StatusOr<uint64_t> WriteGeneralPack(const Bytes &bytes,
                                          const GeneralPackOptions &options,
                                          const bedrock::FileDescriptor &out);

// About how much of what it unpacked the function below keeps, of all objects
// together: several chunks of the usual size, as a file may be made from some
// objects in turn, and each chunk takes hours to make.
inline constexpr uint64_t kMostGeneralKept = uint64_t{1} << 30;

// "general-deep-pack": what its one input, such a file, was written from. It
// has no parameters.
std::shared_ptr<const Function> GeneralDeepPackFunction();

}  // namespace refold

#endif  // REFOLD_GENERAL_PACK_H_

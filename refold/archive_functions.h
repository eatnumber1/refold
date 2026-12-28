// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that make the members of an archive from it.
#ifndef REFOLD_ARCHIVE_FUNCTIONS_H_
#define REFOLD_ARCHIVE_FUNCTIONS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/checkpoints.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

// "slice": a stretch of its one input. The parameters are its offset and its
// size (refold/core/encoding.h).
std::unique_ptr<const Function> SliceFunction();
std::string SliceParameters(uint64_t offset, uint64_t size);

// "unpack": the first bytes, or all, of what the coders of a block make of
// packed bytes in the one input. The parameters are how many bytes, so that
// what lies before damage is an object; and then the main coder: its method,
// its properties, how many bytes it makes and how many inputs it has; and then
// each input, which is 0, an offset and a size, or 1 and a coder of the same
// form. So the archive's header is not read again, and no coder can be its own
// input.
//
// What it makes is kept in a file without a name in `directory`: see
// refold/spool.h. A read may take as long as all that lies before it.
std::unique_ptr<const Function> UnpackFunction(std::string directory);
std::string UnpackParameters(const Block &block, uint64_t size);

// Version 2 of "unpack" gives the same at a constant cost: its second input is
// what WriteUnpackCheckpoints wrote.
std::unique_ptr<const Function> CheckpointedUnpackFunction(
    std::string directory);
// Makes what version 1 does of the same and writes the checkpoints of it to the
// empty file `out`, as WriteCheckpoints (refold/checkpoints.h) does.
absl::StatusOr<std::vector<uint64_t>> WriteUnpackCheckpoints(
    std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out);

// "gather": stretches of the inputs, one after another, as the parts of a file
// that lies stored in several volumes. The parameters are each one's input,
// offset and size.
struct GatheredPart {
  size_t input = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
};
// All of them are looked at to open what they make, so more are refused. The
// same holds for the parts of a rar archive's members, below.
constexpr size_t kMostGatheredParts = size_t{1} << 16;
std::unique_ptr<const Function> GatherFunction();
std::string GatherParameters(std::span<const GatheredPart> parts);

// Version 2 of "gather" gives the same, and its parameters are far shorter if
// most parts begin where the one before from the same input ended.
std::unique_ptr<const Function> ShortGatherFunction();
std::string ShortGatherParameters(std::span<const GatheredPart> parts);

// Version 1 of "unrar": the first bytes, or all, of the members of a RAR 5
// archive one after another, from one on that can be unpacked without those
// before it. The inputs are the volumes from the one on that this member begins
// in. The parameters are how many bytes, where the archive's own header ends in
// the first input, and where the member's header is.
//
// What it makes is kept as by "unpack".
std::unique_ptr<const Function> UnrarFunction(std::string directory);
std::string UnrarParameters(uint64_t size, uint64_t header_end,
                            uint64_t member);

// "unrar4": the same of an archive before RAR 5. No header is read again: the
// parameters are how many bytes, and then of each member its size, whether it
// is stored (0), packed (1) or packed and solid (2), how many parts it has, and
// those as in "gather".
struct PackedRarMember {
  uint64_t size = 0;
  bool is_stored = false;
  bool solid = false;
  std::vector<GatheredPart> parts;
};
std::unique_ptr<const Function> Unrar4Function(std::string directory);
std::string Unrar4Parameters(uint64_t size,
                             std::span<const PackedRarMember> members);

// As for "unpack", with the checkpoints behind the volumes.
std::unique_ptr<const Function> CheckpointedUnrar4Function(
    std::string directory);
absl::StatusOr<std::vector<uint64_t>> WriteUnrar4Checkpoints(
    std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out);
// About how long a processor core takes to unpack so much of a rar archive
// before RAR 5, at most: only while it unpacks does it turn out which method
// has how much of it.
double MostUnrar4Seconds(uint64_t packed, uint64_t unpacked);

// Version 2 of "unrar": the same of RAR 5, by the parameters of "unrar4", which
// have the largest dictionary of a member behind the size. It is not above
// kMostRar5Dictionary (refold/rar5_decoder.h) if `size` is not either.
std::unique_ptr<const Function> Unrar5Function(std::string directory);
std::string Unrar5Parameters(uint64_t size, uint64_t dictionary,
                             std::span<const PackedRarMember> members);

// Version 3, as for "unrar4".
std::unique_ptr<const Function> CheckpointedUnrar5Function(
    std::string directory);
absl::StatusOr<std::vector<uint64_t>> WriteUnrar5Checkpoints(
    std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out);
double Unrar5Seconds(uint64_t packed, uint64_t unpacked);

}  // namespace refold

#endif  // REFOLD_ARCHIVE_FUNCTIONS_H_

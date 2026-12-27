// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that make the members of an archive from it.
#ifndef REFOLD_ARCHIVE_FUNCTIONS_H_
#define REFOLD_ARCHIVE_FUNCTIONS_H_

#include <cstdint>
#include <memory>
#include <string>

#include "refold/archive_7z.h"
#include "refold/core/pieces.h"

namespace refold {

// "slice": a stretch of its one input. The parameters are its offset and its
// size (refold/core/encoding.h).
std::shared_ptr<const Function> SliceFunction();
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
// refold/spool.h.
std::shared_ptr<const Function> UnpackFunction(std::string directory);
std::string UnpackParameters(const Block &block, uint64_t size);

}  // namespace refold

#endif  // REFOLD_ARCHIVE_FUNCTIONS_H_

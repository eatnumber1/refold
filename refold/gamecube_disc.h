// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes the image of a GameCube disc apart into what has to be stored, its
// data, and a map that says how the image is made again of the data, of padding
// (gamecube_padding.h) and of stretches of one byte.
//
// The data of an image depends only on what its own headers and its table of
// files say is used, in an order that does not depend on where the files lie.
// So the images of one disc have the same data, whether the bytes between the
// files are still there, were wiped, or the files were moved together as NKit
// does, and the store keeps it once. What differs is small: the header, the
// table, and what NKit writes between the files.
#ifndef REFOLD_GAMECUBE_DISC_H_
#define REFOLD_GAMECUBE_DISC_H_

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

// Of a disc's first bytes, how many IsGameCubeDisc looks at.
inline constexpr size_t kGameCubeHeaderBytes = 0x440;
bool IsGameCubeDisc(std::span<const uint8_t> front);

struct SplitDisc {
  // How the image is made of `data`.
  std::string map;
  // Of the image, in this order: each thing that is used beside the files, by
  // itself, such as the header and the main program; what is between files and
  // is neither padding nor one byte repeated; and the files, in the order of
  // the disc's table, cut into parts of kDataPart. A file of padding alone is
  // not in it. None is empty. They read the image.
  std::vector<std::unique_ptr<const Bytes>> data;
  // How much of the image is not in `data`.
  uint64_t padding_bytes = 0;
  uint64_t filled_bytes = 0;
};

inline constexpr uint64_t kDataPart = uint64_t{64} << 20;

// Reads `image` once, which must outlive what this gives. Damage is no error:
// what a broken table does not name is looked at like the bytes between files.
// kInvalidArgument if the image is not one of a GameCube disc, or has more
// pieces than a map may.
absl::StatusOr<SplitDisc> SplitGameCubeDisc(const Bytes &image);

// "gamecube-disc": the image. The inputs are the map and then the data, and it
// has no parameters.
std::unique_ptr<const Function> GameCubeDiscFunction();
// Far more than any disc has files. Maps are held in memory, and their pieces.
inline constexpr uint64_t kMostGameCubePieces = uint64_t{1} << 20;

}  // namespace refold

#endif  // REFOLD_GAMECUBE_DISC_H_

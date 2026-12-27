// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Images of GameCube discs that nobody made. It is a stand-in: Nintendo's
// mastering tools, which make the real ones, may not be had. The padding is of
// refold/gamecube_padding.h, which has a test of its own against real discs.
#ifndef REFOLD_TESTONLY_FAKE_GAMECUBE_H_
#define REFOLD_TESTONLY_FAKE_GAMECUBE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace refold {

struct FakeGameCube {
  // Between the files.
  enum class Gaps : uint8_t {
    kPadding,
    // Zeros from the first multiple of 32 KiB in the gap to the last one, as
    // programs do that wipe what is not used.
    kWiped,
    // The files are moved together, each to the next multiple of 4, and 4 bytes
    // in front of it say how long its gap was, as NKit does. It is a stand-in
    // for NKit's own program, and has nothing else of its format but the name
    // in the header.
    kMoved,
  };

  std::string id = "GRFE";
  uint8_t number = 0;
  // The files' contents, in the order of the table.
  std::vector<std::string> files;
  // Of each, how far it is from the end of the one that lies before it. They
  // lie in the order of the table, or in the opposite one.
  size_t gap = 100'000;
  bool is_backwards = false;
  Gaps gaps = Gaps::kPadding;
  // Of the image. Longer than everything in it.
  size_t size = size_t{8} << 20;
  // One of the files, which is padding instead of what `files` has.
  std::optional<size_t> padding_file = std::nullopt;
};

std::string MakeGameCube(const FakeGameCube &disc);

// `count` files of about `size` bytes each, half of them hard to pack.
std::vector<std::string> MakeGameFiles(size_t count, size_t size);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_GAMECUBE_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Packs files as RAR 5 does, for tests: rar itself takes only some of the ways
// that the format has to say something. Which one this takes, and the codes,
// are random, but the same for a seed.
#ifndef REFOLD_TESTONLY_RAR5_ENCODER_H_
#define REFOLD_TESTONLY_RAR5_ENCODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "refold/rar5_decoder.h"
#include "refold/testonly/rar_bit_writer.h"

namespace refold {

inline constexpr std::array<Rar5FilterKind, 4> kRar5Filters = {
    Rar5FilterKind::kDelta, Rar5FilterKind::kE8, Rar5FilterKind::kE8E9,
    Rar5FilterKind::kArm};

struct Rar5Filter {
  Rar5FilterKind kind = Rar5FilterKind::kDelta;
  // How many bytes there are before those that it is for: from the end of those
  // of the one before it, or from the block's first byte.
  // Both can go on behind the block's contents, which are then not undone
  // there.
  size_t lead = 0;
  size_t length = 0;
  uint32_t channels = 1;
};

struct Rar5Block {
  std::string_view contents;
  std::vector<Rar5Filter> filters = {};
};

class Rar5Encoder : private RarBitWriter {
 public:
  using RarBitWriter::Item;

  // No copy goes back farther than `window`.
  Rar5Encoder(uint32_t seed, size_t window);

  // Begins with a file, which needs those before it if it is solid.
  void Begin(bool solid);
  void Add(const Rar5Block &block);
  // A block of these, whether or not they make sense: symbols of the codes for
  // bytes and copies, distances, their low bits and lengths, in this order.
  // What they are of is not known to the blocks behind it.
  void AddItems(const std::vector<Item> &items) { WriteBlock(items); }
  // The packed file.
  std::string End();

 private:
  // A block that is written, but for what only the end of the file tells.
  struct Written {
    uint8_t flags = 0;
    std::string bytes;
  };

  std::vector<Item> ItemsOf(std::string_view bytes);
  void AddFilter(const Rar5Filter &filter, size_t lead,
                 std::vector<Item> &items);
  void WriteBlock(const std::vector<Item> &items);
  bool HasCodesFor(const std::vector<Item> &items) const;

  size_t file_begin_ = 0;
  std::array<size_t, 4> distances_ = {};
  size_t length_ = 0;
  std::vector<Written> blocks_;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR5_ENCODER_H_

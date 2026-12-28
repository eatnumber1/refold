// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Packs files as the versions 2.9 to 4 of RAR do, for tests: no free program
// does. It takes every way that the format has to say something, and not the
// shortest: which one, and the codes, are random, but the same for a seed.
#ifndef REFOLD_TESTONLY_RAR3_ENCODER_H_
#define REFOLD_TESTONLY_RAR3_ENCODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"

namespace refold {

enum class Rar3Filter : uint8_t { kE8, kE8E9, kItanium, kDelta, kRgb, kAudio };
inline constexpr std::array<Rar3Filter, 6> kRar3Filters = {
    Rar3Filter::kE8,    Rar3Filter::kE8E9, Rar3Filter::kItanium,
    Rar3Filter::kDelta, Rar3Filter::kRgb,  Rar3Filter::kAudio};

// What the filter makes of a file's bytes from `offset`, before they are
// packed. The number is that of the channels, or of an image's bytes in a line.
std::string ApplyRar3Filter(Rar3Filter filter, std::string_view bytes,
                            uint32_t offset, uint32_t number);

// RAR's program for it, or what a decoder takes for that.
std::string Rar3Program(Rar3Filter filter);

// A use of a filter, written as it is, whether or not that makes sense.
struct Rar3FilterCall {
  // Which program, from 1; 0 forgets all. Left out, it is the last again.
  std::optional<uint32_t> number = {};
  // How many bytes there are before those that it is for.
  uint32_t lead = 0;
  // Left out, it is that of the program's last use.
  std::optional<uint32_t> length = {};
  // The first registers.
  std::vector<uint32_t> registers = {};
  // Of a new one.
  std::string program = {};

  // As they are in the packed file.
  std::string Bytes() const;
};

struct Rar3Block {
  std::string_view contents;
  // Or with LZ.
  bool ppmd = false;
  // For PPMd: whether it goes on with the model of the one before.
  bool keep_model = false;
  // Of a new model, 1 to 256. Left out, it is any of up to 8.
  std::optional<uint32_t> mebibytes = {};
  // The same: 2 to 16, or up to 76 in steps of 3.
  std::optional<uint32_t> order = {};
  // What says that a byte with the value of the escape is itself. RAR writes 1,
  // and a decoder takes 6 and more for the same.
  uint8_t itself = 1;
  // Is for all but the first `lead` bytes.
  std::optional<Rar3Filter> filter = {};
  size_t lead = 0;
  // Of the filter; for an image a multiple of 3, but not 3.
  uint32_t number = 30;
  // Instead of `filter`. They do not change the contents that are packed.
  std::vector<Rar3FilterCall> calls = {};
};

class Rar3Encoder {
 public:
  explicit Rar3Encoder(uint32_t seed);
  ~Rar3Encoder();
  Rar3Encoder(const Rar3Encoder &) = delete;
  Rar3Encoder &operator=(const Rar3Encoder &) = delete;

  // Begins with a file, which needs those before it if it is solid.
  void Begin(bool solid);
  void Add(const Rar3Block &block);
  // The packed file.
  std::string End();

 private:
  // One of the four codes' symbols, or bits.
  struct Item {
    static constexpr size_t kBits = 4;
    size_t code = kBits;
    uint32_t value = 0;
    uint32_t bits = 0;
  };
  struct Code {
    std::vector<uint8_t> lengths;
    std::vector<uint32_t> words;
  };
  struct Output {
    // First, so that the SDK's pointer to it is a pointer to the whole.
    IByteOut interface;
    std::string *bytes;
  };

  static void WriteByte(IByteOutPtr interface, Byte byte);

  uint32_t Random(uint32_t below);
  Code RandomCode(const std::vector<bool> &used);
  void Bits(uint32_t value, uint32_t count);
  void SkipToByte();
  void EndBlock();
  Rar3FilterCall FilterCall(const Rar3Block &block, size_t length);
  void AddLz(std::string_view bytes, const std::vector<std::string> &filters);
  void AddPpmd(const Rar3Block &block, std::string_view bytes,
               const std::vector<std::string> &filters);
  void PpmdSymbol(uint8_t symbol);
  void WriteCodes(const std::vector<Item> &items);
  void WriteItems(const std::vector<Item> &items);
  // The last place with the three bytes at `place`, and how much is the same.
  struct Match {
    size_t distance = 0;
    size_t length = 0;
  };
  Match Find(size_t place);
  size_t LengthAt(size_t place, size_t distance, size_t most) const;

  uint32_t state_;
  std::string packed_;
  uint32_t bit_count_ = 0;

  // All bytes since the last file that was not solid, as the decoder has them.
  std::string history_;
  size_t file_begin_ = 0;
  absl::flat_hash_map<uint32_t, size_t> places_;

  enum class Last : uint8_t { kNone, kLz, kPpmd };
  Last last_ = Last::kNone;
  // Whether the next file can go on with the codes of the last.
  bool codes_stay_ = false;
  bool codes_have_all_ = false;
  std::array<Code, 4> codes_;
  std::vector<uint8_t> lengths_;
  std::array<size_t, 4> distances_ = {};
  size_t length_ = 0;
  uint32_t low_ = 0;
  std::vector<Rar3Filter> programs_;

  Output output_;
  CPpmd7 model_;
  bool has_model_ = false;
  uint8_t escape_ = 2;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR3_ENCODER_H_

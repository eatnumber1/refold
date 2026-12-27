// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/packing_ways.h"

#include <libzpaq.h>
#include <lzma.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"

// libzpaq calls it when it runs out of memory, or for a method that it does not
// know. It may not return.
#pragma clang diagnostic push
// The declaration in libzpaq.h does not say so, and has to come first.
#pragma clang diagnostic ignored "-Wmissing-noreturn"
void libzpaq::error(const char *message) { LOG(FATAL) << "zpaq: " << message; }
#pragma clang diagnostic pop

namespace refold {
namespace {

struct Literals {
  uint32_t lc = LZMA_LC_DEFAULT;
  uint32_t lp = LZMA_LP_DEFAULT;
  uint32_t pb = LZMA_PB_DEFAULT;
};

// As a block of refold/xz_blocks.h, but for `before`, a filter that the bytes
// go through first, and `literals`. The few bytes of its header are left out.
absl::StatusOr<uint64_t> XzSize(std::span<const uint8_t> data,
                                std::optional<lzma_filter> before,
                                Literals literals = {}) {
  lzma_options_lzma options;
  if (lzma_lzma_preset(&options, 9 | LZMA_PRESET_EXTREME)) {
    return absl::InternalError("liblzma does not know its strongest preset");
  }
  options.dict_size = std::max<uint32_t>(static_cast<uint32_t>(data.size()),
                                         LZMA_DICT_SIZE_MIN);
  options.lc = literals.lc;
  options.lp = literals.lp;
  options.pb = literals.pb;
  std::vector<lzma_filter> filters;
  if (before.has_value()) filters.push_back(*before);
  filters.push_back({.id = LZMA_FILTER_LZMA2, .options = &options});
  filters.push_back({.id = LZMA_VLI_UNKNOWN, .options = nullptr});
  std::vector<uint8_t> packed(lzma_block_buffer_bound(data.size()));
  size_t size = 0;
  lzma_ret result =
      lzma_raw_buffer_encode(filters.data(), nullptr, data.data(), data.size(),
                             packed.data(), &size, packed.size());
  if (result != LZMA_OK) {
    return absl::InternalError(absl::StrCat("liblzma failed: ", result));
  }
  return size;
}

absl::StatusOr<uint64_t> Delta(std::span<const uint8_t> data,
                               uint32_t distance) {
  lzma_options_delta options{};
  options.type = LZMA_DELTA_TYPE_BYTE;
  options.dist = distance;
  return XzSize(data,
                lzma_filter{.id = LZMA_FILTER_DELTA, .options = &options});
}

// Its strongest: several models of what the next bit is, mixed.
absl::StatusOr<uint64_t> Zpaq(std::span<const uint8_t> data) {
  std::string text(data.begin(), data.end());
  libzpaq::StringBuffer in(text.size());
  in.write(text.data(), static_cast<int>(text.size()));
  libzpaq::StringBuffer out;
  // Level 5, for a block of 2^6 MiB.
  libzpaq::compressBlock(&in, &out, "56");
  return out.size();
}

constexpr std::array kWays = {
    PackingWay{"xz",
               [](std::span<const uint8_t> data) {
                 return XzSize(data, std::nullopt);
               }},
    PackingWay{"xz_x86",
               [](std::span<const uint8_t> data) {
                 return XzSize(data, lzma_filter{.id = LZMA_FILTER_X86,
                                                 .options = nullptr});
               }},
    // The processor of a GameCube.
    PackingWay{"xz_powerpc",
               [](std::span<const uint8_t> data) {
                 return XzSize(data, lzma_filter{.id = LZMA_FILTER_POWERPC,
                                                 .options = nullptr});
               }},
    PackingWay{"xz_delta2",
               [](std::span<const uint8_t> data) { return Delta(data, 2); }},
    PackingWay{"xz_delta4",
               [](std::span<const uint8_t> data) { return Delta(data, 4); }},
    // For text and other things of single bytes.
    PackingWay{"xz_lc4_pb0",
               [](std::span<const uint8_t> data) {
                 return XzSize(data, std::nullopt, {.lc = 4, .lp = 0, .pb = 0});
               }},
    // For numbers of 4 bytes, and for frames of 8, as Nintendo's sound has.
    PackingWay{"xz_lc0_lp2",
               [](std::span<const uint8_t> data) {
                 return XzSize(data, std::nullopt, {.lc = 0, .lp = 2, .pb = 2});
               }},
    PackingWay{"xz_lc1_lp3_pb3",
               [](std::span<const uint8_t> data) {
                 return XzSize(data, std::nullopt, {.lc = 1, .lp = 3, .pb = 3});
               }},
    PackingWay{"zpaq", Zpaq},
};

}  // namespace

std::span<const PackingWay> PackingWays() { return kWays; }

}  // namespace refold

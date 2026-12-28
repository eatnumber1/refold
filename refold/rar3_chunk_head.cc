// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_chunk_head.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/encoding.h"
#include "refold/rar3_chunks.h"
#include "refold/rar3_filter_calls.h"
#include "refold/rar3_filters.h"
#include "refold/rar3_format.h"
#include "refold/rar3_raw.h"
#include "refold/stretches.h"

namespace refold {
namespace {

// The head is
//   the window and how far back the last symbols are,
//   how many calls there are, and of each its size and its bytes,
//   how many groups there are, and of each how far it is from the end of the
//     one before it or the beginning of the window, its length, its place in
//     its file, how many uses it has, and of each its kind and what it needs,
//   and how many patches there are, and of each the same distance, its size and
//     its bytes.
// All numbers are short ones.

// No filter looks at more registers.
constexpr size_t kRegisters = 2;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of what RAR 3 or 4 packed");
}

void AppendBytes(std::string &out, std::span<const uint8_t> bytes) {
  AppendShortNumber(out, bytes.size());
  out.append(bytes.begin(), bytes.end());
}

std::vector<uint8_t> TakeBytes(Decoder &decoder) {
  std::string_view bytes = decoder.Bytes(decoder.ShortNumber());
  return {bytes.begin(), bytes.end()};
}

absl::StatusOr<Rar3FilterGroup> TakeGroup(Decoder &decoder, uint64_t place) {
  Rar3FilterGroup group = {
      .begin = decoder.Place(place),
      .length = decoder.ShortNumber(),
      .offset = static_cast<uint32_t>(decoder.ShortNumber()),
      .uses = {}};
  for (uint64_t left = decoder.ShortNumber(); left > 0; --left) {
    Rar3FilterUse use = {.begin = group.begin, .length = group.length};
    uint64_t kind = decoder.ShortNumber();
    for (uint32_t &value : std::span(use.registers).first(kRegisters)) {
      value = static_cast<uint32_t>(decoder.ShortNumber());
    }
    if (!decoder.ok || kind > static_cast<uint64_t>(Rar3FilterKind::kAudio) ||
        group.uses.size() == kRar3MostFiltersTogether) {
      return Damaged();
    }
    use.kind = static_cast<Rar3FilterKind>(kind);
    if (!IsRight(use)) return Damaged();
    group.uses.push_back(use);
  }
  // Without a use it could be of any length.
  if (group.uses.empty()) return Damaged();
  return group;
}

}  // namespace

void AppendRar3ChunkHead(std::string &out, const Rar3ChunkHead &head,
                         uint64_t offset) {
  AppendShortNumber(out, head.window);
  AppendShortNumber(out, head.back);
  AppendShortNumber(out, head.calls.size());
  for (const Rar3FilterCallBytes &call : head.calls) AppendBytes(out, call);

  uint64_t place = offset - head.window;
  AppendShortNumber(out, head.groups.size());
  for (const Rar3FilterGroup &group : head.groups) {
    AppendDistance(out, place, group.begin);
    AppendShortNumber(out, group.length);
    AppendShortNumber(out, group.offset);
    AppendShortNumber(out, group.uses.size());
    for (const Rar3FilterUse &use : group.uses) {
      AppendShortNumber(out, static_cast<uint8_t>(use.kind));
      for (uint32_t value : std::span(use.registers).first(kRegisters)) {
        AppendShortNumber(out, value);
      }
    }
    place = group.begin + group.length;
  }

  place = offset - head.window;
  AppendShortNumber(out, head.patches.size());
  for (const Rar3Patch &patch : head.patches) {
    AppendDistance(out, place, patch.begin);
    AppendBytes(out, patch.bytes);
    place = patch.begin + patch.bytes.size();
  }
}

absl::StatusOr<Rar3ChunkHead> TakeRar3ChunkHead(Decoder &decoder,
                                                const Rar3ChunkPlace &chunk) {
  Rar3ChunkHead head = {.window = decoder.ShortNumber(),
                        .back = decoder.ShortNumber()};
  if (head.window > kRar3Window || head.window > chunk.offset ||
      head.back > chunk.index) {
    return Damaged();
  }
  for (uint64_t left = decoder.ShortNumber(); left > 0; --left) {
    head.calls.push_back(TakeBytes(decoder));
    if (!decoder.ok) return Damaged();
  }
  uint64_t begin = chunk.offset - head.window;
  Stretches grouped(begin, chunk.offset + chunk.size);
  for (uint64_t left = decoder.ShortNumber(); left > 0; --left) {
    ASSIGN_OR_RETURN(Rar3FilterGroup group,
                     TakeGroup(decoder, grouped.place()));
    if (!grouped.Add(group.begin, group.length) ||
        grouped.place() > chunk.contents_size) {
      return Damaged();
    }
    head.groups.push_back(std::move(group));
  }
  Stretches patched(begin, chunk.offset + chunk.size);
  for (uint64_t left = decoder.ShortNumber(); left > 0; --left) {
    Rar3Patch patch = {.begin = decoder.Place(patched.place()),
                       .bytes = TakeBytes(decoder)};
    if (!decoder.ok || !patched.Add(patch.begin, patch.bytes.size())) {
      return Damaged();
    }
    head.patches.push_back(std::move(patch));
  }
  if (!decoder.ok) return Damaged();
  return head;
}

}  // namespace refold

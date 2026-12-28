// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar5_encoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "refold/rar3_filter_steps.h"
#include "refold/rar3_filters.h"
#include "refold/rar5_decoder.h"

namespace refold {
namespace {

constexpr std::array<size_t, 4> kSymbols = {
    kRar5MainSymbols, kRar5DistanceSymbols, kRar5LowDistanceSymbols,
    kRar5LengthSymbols};

// How many bits follow a length's symbol, and a distance's.
uint32_t LengthBits(uint32_t symbol) { return symbol < 8 ? 0 : symbol / 4 - 1; }
uint32_t DistanceBits(uint32_t symbol) {
  return symbol < 4 ? 0 : symbol / 2 - 1;
}

// How much longer a copy from so far away is than its symbol says.
size_t FarBonus(size_t distance) {
  return (distance > 0x100 ? size_t{1} : size_t{0}) +
         (distance > 0x2000 ? size_t{1} : size_t{0}) +
         (distance > 0x40000 ? size_t{1} : size_t{0});
}

void Apply(const Rar5Filter &filter, uint32_t offset,
           std::vector<uint8_t> &bytes) {
  constexpr uint32_t kPlaces = 0x100'0000;
  if (filter.kind == Rar5FilterKind::kDelta) {
    ApplyRarFilter(
        {.kind = Rar3FilterKind::kDelta, .registers = {filter.channels}},
        offset, bytes);
  } else if (filter.kind == Rar5FilterKind::kArm) {
    for (size_t i = 0; i + 4 <= bytes.size(); i += 4) {
      std::span<uint8_t, 4> field = std::span(bytes).subspan(i).first<4>();
      if (field[3] != 0xEB) continue;
      uint32_t target =
          LoadRar3Field(field) + (offset + static_cast<uint32_t>(i)) / 4;
      StoreRar3Field(field, 0xEB00'0000 | target % kPlaces);
    }
  } else {
    for (size_t i = 1; i + 4 <= bytes.size(); ++i) {
      bool is_moved =
          bytes[i - 1] == 0xE8 ||
          (bytes[i - 1] == 0xE9 && filter.kind == Rar5FilterKind::kE8E9);
      if (!is_moved) continue;
      std::span<uint8_t, 4> field = std::span(bytes).subspan(i).first<4>();
      StoreRar3Field(
          field, ApplyRar3Call(LoadRar3Field(field),
                               (offset + static_cast<uint32_t>(i)) % kPlaces));
      i += 4;
    }
  }
}

}  // namespace

Rar5Encoder::Rar5Encoder(uint32_t seed, size_t window)
    : RarBitWriter(seed, kSymbols.size(), window) {}

void Rar5Encoder::Begin(bool solid) {
  if (!solid) {
    history_.clear();
    places_.clear();
    distances_ = {};
    length_ = 0;
    for (Code &code : codes_) code = {};
  }
  file_begin_ = history_.size();
}

std::vector<RarBitWriter::Item> Rar5Encoder::ItemsOf(std::string_view bytes) {
  constexpr size_t kLongest = 4'097;
  std::vector<Item> items;
  size_t place = history_.size();
  history_ += bytes;
  while (place < history_.size()) {
    Match match = Find(place, kLongest);
    bool is_literal = Random(16) == 0;
    if (!is_literal && length_ > 0 &&
        LengthAt(place, distances_[0], length_) == length_) {
      items.push_back(
          {.code = 0, .value = static_cast<uint32_t>(kRar5RepeatSymbol)});
      place += length_;
      continue;
    }
    size_t old = 0;
    size_t old_length = 0;
    for (size_t i = 0; i < distances_.size(); ++i) {
      size_t length = LengthAt(place, distances_[i], kLongest);
      if (length > old_length) {
        old = i;
        old_length = length;
      }
    }
    if (!is_literal && old_length >= 2 && old_length + 2 >= match.length) {
      RarCoded length = EncodeRarValue(old_length - 2, LengthBits);
      items.push_back(
          {.code = 0,
           .value = static_cast<uint32_t>(kRar5OldDistanceSymbol + old)});
      items.push_back({.code = 3, .value = length.symbol});
      items.push_back({.value = length.rest, .bits = length.bits});
      std::ranges::rotate(std::span(distances_).first(old + 1),
                          std::span(distances_).subspan(old).begin());
      length_ = old_length;
      place += length_;
      continue;
    }
    size_t bonus = FarBonus(match.distance);
    if (!is_literal && match.length >= 2 + bonus) {
      RarCoded length = EncodeRarValue(match.length - 2 - bonus, LengthBits);
      items.push_back(
          {.code = 0,
           .value = static_cast<uint32_t>(kRar5MatchSymbol) + length.symbol});
      items.push_back({.value = length.rest, .bits = length.bits});
      RarCoded distance = EncodeRarValue(match.distance - 1, DistanceBits);
      items.push_back({.code = 1, .value = distance.symbol});
      if (distance.bits < 4) {
        items.push_back({.value = distance.rest, .bits = distance.bits});
      } else {
        items.push_back(
            {.value = distance.rest >> 4, .bits = distance.bits - 4});
        items.push_back({.code = 2, .value = distance.rest & 0xF});
      }
      std::shift_right(distances_.begin(), distances_.end(), 1);
      distances_[0] = match.distance;
      length_ = match.length;
      place += length_;
      continue;
    }
    items.push_back({.code = 0, .value = ByteAt(place++)});
  }
  return items;
}

void Rar5Encoder::AddFilter(const Rar5Filter &filter, size_t lead,
                            std::vector<Item> &items) {
  items.push_back(
      {.code = 0, .value = static_cast<uint32_t>(kRar5FilterSymbol)});
  for (size_t number : {lead, filter.length}) {
    // At times more bytes than it needs.
    uint32_t more = Random(4);
    while (more < 3 && number >> (8 * (more + 1)) != 0) ++more;
    items.push_back({.value = more, .bits = 2});
    for (uint32_t i = 0; i <= more; ++i) {
      items.push_back({.value = static_cast<uint32_t>(number >> (8 * i) & 0xFF),
                       .bits = 8});
    }
  }
  items.push_back({.value = static_cast<uint32_t>(filter.kind), .bits = 3});
  if (filter.kind == Rar5FilterKind::kDelta) {
    items.push_back({.value = filter.channels - 1, .bits = 5});
  }
}

void Rar5Encoder::Add(const Rar5Block &block) {
  std::string bytes;
  std::vector<Item> items;
  std::string_view rest = block.contents;
  size_t lead = 0;
  for (const Rar5Filter &filter : block.filters) {
    lead += filter.lead;
    AddFilter(filter, lead, items);
    bytes += rest.substr(0, filter.lead);
    rest.remove_prefix(std::min(filter.lead, rest.size()));
    std::string_view front = rest.substr(0, filter.length);
    std::vector<uint8_t> filtered(front.begin(), front.end());
    Apply(filter,
          static_cast<uint32_t>(history_.size() - file_begin_ + bytes.size()),
          filtered);
    bytes.append(filtered.begin(), filtered.end());
    rest.remove_prefix(front.size());
    lead += filter.length;
  }
  bytes += rest;
  // As many filters as there are say what they are for before it comes.
  if (!items.empty() && Random(2) == 0) WriteBlock(std::exchange(items, {}));
  std::vector<Item> contents = ItemsOf(bytes);
  items.insert(items.end(), contents.begin(), contents.end());
  WriteBlock(items);
}

bool Rar5Encoder::HasCodesFor(const std::vector<Item> &items) const {
  return !codes_[0].lengths.empty() &&
         std::ranges::all_of(items, [this](const Item &item) {
           return item.code == Item::kBits ||
                  codes_[item.code].lengths[item.value] > 0;
         });
}

void Rar5Encoder::WriteBlock(const std::vector<Item> &items) {
  Written block;
  if (!HasCodesFor(items) || Random(3) == 0) {
    block.flags = 0x80;
    // For the blocks behind it.
    bool have_all = Random(2) == 0;
    std::vector<uint8_t> lengths;
    for (size_t i = 0; i < codes_.size(); ++i) {
      std::vector<bool> used(kSymbols[i], have_all);
      if (i == 0) used[kRar5FilterSymbol] = true;
      for (const Item &item : items) {
        if (item.code == i) used[item.value] = true;
      }
      codes_[i] = RandomCode(used);
      lengths.insert(lengths.end(), codes_[i].lengths.begin(),
                     codes_[i].lengths.end());
    }
    WriteLengths(lengths, {});
  }
  WriteItems(items);
  uint32_t used_bits = (bit_count_ + 7) % 8;
  if (!packed_.empty()) block.flags |= static_cast<uint8_t>(used_bits);
  SkipToByte();
  block.bytes = std::exchange(packed_, {});
  blocks_.push_back(std::move(block));
}

std::string Rar5Encoder::End() {
  if (blocks_.empty()) WriteBlock({});
  blocks_.back().flags |= 0x40;
  std::string packed;
  for (Written &block : blocks_) {
    size_t size = block.bytes.size();
    // At times more bytes than it needs.
    uint32_t more = Random(3);
    while (size >> (8 * (more + 1)) != 0) ++more;
    block.flags |= static_cast<uint8_t>(more << 3);
    std::string header(1, static_cast<char>(block.flags));
    uint8_t check = 0x5A ^ block.flags;
    for (uint32_t i = 0; i <= more; ++i) {
      auto byte = static_cast<uint8_t>(size >> (8 * i));
      check ^= byte;
      header.push_back(static_cast<char>(byte));
    }
    header.insert(1, 1, static_cast<char>(check));
    packed += header + block.bytes;
  }
  blocks_.clear();
  return packed;
}

}  // namespace refold

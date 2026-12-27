// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/encoding.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace refold {
namespace {

constexpr int kByteBits = 8;
constexpr int kShortBits = 7;
constexpr uint64_t kFollowed = uint64_t{1} << kShortBits;

}  // namespace

NumberBytes BytesOfNumber(uint64_t number) {
  NumberBytes bytes;
  for (char &byte : bytes) {
    byte = static_cast<char>(number & 0xFF);
    number >>= kByteBits;
  }
  return bytes;
}

ShortBytes ShortBytesOf(uint64_t number) {
  ShortBytes out;
  for (; number >= kFollowed; number >>= kShortBits) {
    out.bytes[out.count++] = static_cast<char>(number % kFollowed | kFollowed);
  }
  out.bytes[out.count++] = static_cast<char>(number);
  return out;
}

// Twice the distance, and less one if the place is before.
uint64_t DistanceOf(uint64_t from, uint64_t place) {
  return place >= from ? 2 * (place - from) : 2 * (from - place) - 1;
}

uint64_t PlaceAt(uint64_t from, uint64_t distance) {
  return distance % 2 == 0 ? from + distance / 2 : from - distance / 2 - 1;
}

void AppendNumber(std::string &out, uint64_t number) {
  NumberBytes bytes = BytesOfNumber(number);
  out.append(bytes.begin(), bytes.end());
}

void AppendShortNumber(std::string &out, uint64_t number) {
  ShortBytes number_bytes = ShortBytesOf(number);
  out.append(number_bytes.bytes.data(), number_bytes.count);
}

void AppendDistance(std::string &out, uint64_t from, uint64_t place) {
  AppendShortNumber(out, DistanceOf(from, place));
}

void AppendText(std::string &out, std::string_view text) {
  AppendNumber(out, text.size());
  out += text;
}

std::string_view Decoder::Bytes(uint64_t count) {
  if (count > left.size()) {
    ok = false;
    left = {};
    return {};
  }
  std::string_view bytes = left.substr(0, static_cast<size_t>(count));
  left.remove_prefix(bytes.size());
  return bytes;
}

uint64_t Decoder::Number() {
  uint64_t number = 0;
  std::string_view bytes = Bytes(sizeof(number));
  for (size_t i = bytes.size(); i != 0; --i) {
    number = (number << kByteBits) | static_cast<uint8_t>(bytes[i - 1]);
  }
  return number;
}

uint32_t Decoder::Number32() {
  uint64_t number = Number();
  if (number > UINT32_MAX) ok = false;
  return static_cast<uint32_t>(number);
}

uint64_t Decoder::ShortNumber() {
  uint64_t number = 0;
  for (int shift = 0; shift < 64; shift += kShortBits) {
    std::string_view byte = Bytes(1);
    if (byte.empty()) return 0;
    uint64_t bits = static_cast<uint8_t>(byte.front());
    uint64_t low = bits % kFollowed;
    // The last byte has room for one bit.
    if (low << shift >> shift != low) break;
    number |= low << shift;
    if (bits < kFollowed) return number;
  }
  ok = false;
  left = {};
  return 0;
}

uint64_t Decoder::Place(uint64_t from) { return PlaceAt(from, ShortNumber()); }

std::string_view Decoder::Text() { return Bytes(Number()); }

}  // namespace refold

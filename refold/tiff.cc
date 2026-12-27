// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/tiff.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

// More than any camera writes. A damaged file may say anything.
constexpr size_t kMostDirectories = 64;
constexpr size_t kFieldBytes = 12;
// Values of so many bytes lie in the field itself.
constexpr uint64_t kInlineBytes = 4;

uint64_t NumberOf(std::span<const uint8_t> bytes, bool is_big_endian) {
  uint64_t number = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {
    number = number << 8 | bytes[is_big_endian ? i : bytes.size() - 1 - i];
  }
  return number;
}

// Of a value of each type of TIFF, in bytes. 0 if there is no such type.
uint64_t SizeOfType(uint16_t type) {
  constexpr std::array<uint8_t, 14> kSizes = {0, 1, 1, 2, 4, 8, 1,
                                              1, 2, 4, 8, 4, 8, 4};
  return type < kSizes.size() ? kSizes.at(type) : 0;
}

// Whether the type is of whole numbers that are not less than 0. 13 is the
// place of a directory.
bool IsNumber(uint16_t type) {
  return type == 1 || type == 3 || type == 4 || type == 13;
}

class Reader {
 public:
  explicit Reader(const Bytes &file) : file_(file) {}

  absl::StatusOr<Tiff> Run();

 private:
  absl::StatusOr<uint64_t> NumberAt(uint64_t offset, size_t size) const {
    std::array<uint8_t, 4> bytes = {};
    std::span<uint8_t> out = std::span(bytes).first(size);
    RETURN_IF_ERROR(file_.ReadAt(offset, out));
    return NumberOf(out, tiff_.is_big_endian);
  }
  // Reads the directory at `offset`, and notes those that it tells of.
  absl::Status ReadDirectory(uint64_t offset);

  const Bytes &file_;
  Tiff tiff_;
  // Where directories are, each once, so that a circle ends. The first ones
  // were read.
  std::vector<uint64_t> places_;
};

absl::Status Reader::ReadDirectory(uint64_t offset) {
  if (!InRange(file_.size(), offset, 2)) return absl::OkStatus();
  ASSIGN_OR_RETURN(uint64_t count, NumberAt(offset, 2));
  offset += 2;
  if (!InRange(file_.size(), offset, count * kFieldBytes)) {
    return absl::OkStatus();
  }
  std::vector<uint8_t> bytes(count * kFieldBytes);
  RETURN_IF_ERROR(file_.ReadAt(offset, bytes));
  auto note = [&](uint64_t place) {
    if (place != 0 && !absl::c_linear_search(places_, place)) {
      places_.push_back(place);
    }
  };

  TiffDirectory directory;
  for (size_t i = 0; i < count; ++i) {
    auto number = [&](size_t at, size_t size) {
      return NumberOf(std::span(bytes).subspan(i * kFieldBytes + at, size),
                      tiff_.is_big_endian);
    };
    TiffField field = {.tag = static_cast<uint16_t>(number(0, 2)),
                       .type = static_cast<uint16_t>(number(2, 2)),
                       .count = number(4, 4)};
    field.size = field.count * SizeOfType(field.type);
    field.offset = field.size <= kInlineBytes ? offset + i * kFieldBytes + 8
                                              : number(8, 4);
    if (!InRange(file_.size(), field.offset, field.size)) continue;
    directory.fields.push_back(field);
  }
  tiff_.directories.push_back(std::move(directory));

  const TiffField *inside = tiff_.directories.back().Find(kTiffSubDirectories);
  if (inside != nullptr) {
    absl::StatusOr<std::vector<uint64_t>> places =
        TiffNumbers(file_, tiff_, *inside, kMostDirectories);
    if (places.ok()) {
      absl::c_for_each(*places, note);
    } else if (!absl::IsInvalidArgument(places.status())) {
      return places.status();
    }
  }
  offset += count * kFieldBytes;
  if (InRange(file_.size(), offset, 4)) {
    ASSIGN_OR_RETURN(uint64_t next, NumberAt(offset, 4));
    note(next);
  }
  return absl::OkStatus();
}

absl::StatusOr<Tiff> Reader::Run() {
  absl::Status none = absl::InvalidArgumentError("not a TIFF file");
  if (file_.size() < kTiffHeaderBytes) return none;
  std::array<uint8_t, 4> magic = {};
  RETURN_IF_ERROR(file_.ReadAt(0, magic));
  constexpr std::array<uint8_t, 4> kLittle = {'I', 'I', 42, 0};
  constexpr std::array<uint8_t, 4> kBig = {'M', 'M', 0, 42};
  if (magic != kLittle && magic != kBig) return none;
  tiff_.is_big_endian = magic == kBig;
  ASSIGN_OR_RETURN(uint64_t first, NumberAt(4, 4));
  places_.push_back(first);
  for (size_t i = 0; i < std::min(places_.size(), kMostDirectories); ++i) {
    RETURN_IF_ERROR(ReadDirectory(places_[i]));
  }
  return std::move(tiff_);
}

}  // namespace

const TiffField *TiffDirectory::Find(uint16_t tag) const {
  auto field = absl::c_find_if(
      fields, [&](const TiffField &one) { return one.tag == tag; });
  return field == fields.end() ? nullptr : &*field;
}

absl::StatusOr<Tiff> ReadTiff(const Bytes &file) { return Reader(file).Run(); }

absl::StatusOr<std::vector<uint64_t>> TiffNumbers(const Bytes &file,
                                                  const Tiff &tiff,
                                                  const TiffField &field,
                                                  uint64_t most) {
  if (!IsNumber(field.type) || field.count > most) {
    return absl::InvalidArgumentError("not the numbers that a TIFF has there");
  }
  std::vector<uint8_t> bytes(field.size);
  RETURN_IF_ERROR(file.ReadAt(field.offset, bytes));
  std::vector<uint64_t> numbers(field.count);
  size_t size = SizeOfType(field.type);
  for (size_t i = 0; i < numbers.size(); ++i) {
    numbers[i] =
        NumberOf(std::span(bytes).subspan(i * size, size), tiff.is_big_endian);
  }
  return numbers;
}

}  // namespace refold

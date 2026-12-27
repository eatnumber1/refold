// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lossless_jpeg.h"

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
#include "refold/lossless_jpeg_step.h"

namespace refold {
namespace {

constexpr size_t kMostComponents = 4;
constexpr size_t kMostCodeBits = 16;

constexpr uint8_t kStart = 0xD8;
constexpr uint8_t kLosslessFrame = 0xC3;
constexpr uint8_t kHuffmanTables = 0xC4;
constexpr uint8_t kScan = 0xDA;
constexpr uint8_t kRestartInterval = 0xDD;

absl::Status Unknown() {
  return absl::InvalidArgumentError("not a lossless JPEG that is known");
}

// A Huffman code for how many bits a distance has.
class DistanceCode {
 public:
  // `counts` says how many codes there are of 1 bit, of 2, and so on, and
  // `symbols` what they mean. False if there are not so many, or one means
  // nothing.
  bool Set(std::span<const uint8_t> counts, std::span<const uint8_t> symbols) {
    *this = {};
    uint32_t code = 0;
    size_t used = 0;
    for (size_t i = 0; i < kMostCodeBits; ++i) {
      uint32_t bits = static_cast<uint32_t>(i) + 1;
      code <<= 1;
      firsts_.at(i) = used;
      for (size_t left = counts[i]; left > 0; --left, ++used, ++code) {
        // T.81 leaves the code of only ones out.
        if (code + 1 >= 1U << bits) return false;
        uint8_t symbol = symbols[used];
        if (symbol > kMostJpegBits || codes_.at(symbol).bits != 0) return false;
        codes_.at(symbol) = {.code = code, .bits = bits};
        symbols_.at(used) = symbol;
      }
      // The first number of 16 bits that begins with no code so short.
      ends_.at(i) = code << (kMostCodeBits - bits);
    }
    return used > 0;
  }
  bool is_set() const { return ends_.back() != 0; }

  struct Code {
    uint32_t code = 0;
    // 0 if there is none.
    uint32_t bits = 0;
  };
  const Code &Of(uint32_t symbol) const { return codes_.at(symbol); }

  struct Found {
    uint32_t symbol = 0;
    uint32_t bits = 0;
  };
  // What `next`, 16 bits, begins with. No bits if it is no code.
  Found Find(uint32_t next) const {
    for (size_t i = 0; i < kMostCodeBits; ++i) {
      if (next >= ends_.at(i)) continue;
      auto bits = static_cast<uint32_t>(i) + 1;
      uint32_t shift = static_cast<uint32_t>(kMostCodeBits) - bits;
      uint32_t before = i == 0 ? 0 : ends_.at(i - 1);
      return {.symbol = symbols_.at(firsts_.at(i) + ((next - before) >> shift)),
              .bits = bits};
    }
    return {};
  }

 private:
  std::array<Code, kMostJpegBits + 1> codes_ = {};
  std::array<uint8_t, kMostJpegBits + 1> symbols_ = {};
  std::array<size_t, kMostCodeBits> firsts_ = {};
  std::array<uint32_t, kMostCodeBits> ends_ = {};
};

struct Header {
  uint32_t precision = 0;
  size_t rows = 0;
  size_t columns = 0;
  // In the order in which they take turns.
  std::vector<DistanceCode> codes;
  size_t size = 0;

  size_t row_samples() const { return columns * codes.size(); }
};

uint32_t Short(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint32_t>(bytes[at]) << 8 | bytes[at + 1];
}

// Takes the tables of a segment.
bool SetTables(std::span<const uint8_t> segment,
               std::array<DistanceCode, kMostComponents> &tables) {
  while (!segment.empty()) {
    if (segment.size() < 1 + kMostCodeBits || segment[0] >= kMostComponents) {
      return false;
    }
    std::span<const uint8_t> counts = segment.subspan(1, kMostCodeBits);
    size_t symbols = absl::c_accumulate(counts, size_t{0});
    size_t size = 1 + kMostCodeBits + symbols;
    if (symbols > kMostJpegBits + 1 || segment.size() < size ||
        !tables.at(segment[0])
             .Set(counts, segment.subspan(1 + kMostCodeBits, symbols))) {
      return false;
    }
    segment = segment.subspan(size);
  }
  return true;
}

absl::StatusOr<Header> ReadHeader(std::span<const uint8_t> stream) {
  if (stream.size() < 2 || stream[0] != 0xFF || stream[1] != kStart) {
    return Unknown();
  }
  Header header;
  std::array<DistanceCode, kMostComponents> tables;
  std::vector<uint8_t> components;
  size_t at = 2;
  while (true) {
    if (stream.size() - at < 4 || stream[at] != 0xFF) return Unknown();
    uint8_t marker = stream[at + 1];
    size_t size = Short(stream, at + 2);
    at += 2;
    if (size < 2 || stream.size() - at < size) return Unknown();
    std::span<const uint8_t> segment = stream.subspan(at + 2, size - 2);
    at += size;
    if (marker == kLosslessFrame) {
      if (!components.empty() || segment.size() < 6) return Unknown();
      header.precision = segment[0];
      header.rows = Short(segment, 1);
      header.columns = Short(segment, 3);
      size_t count = segment[5];
      if (header.precision < 2 || header.precision > 16 || header.rows == 0 ||
          header.columns == 0 || count == 0 || count > kMostComponents ||
          segment.size() != 6 + 3 * count) {
        return Unknown();
      }
      for (size_t i = 0; i < count; ++i) {
        // Each has as many samples as the others.
        if (segment[6 + 3 * i + 1] != 0x11) return Unknown();
        components.push_back(segment[6 + 3 * i]);
      }
    } else if (marker == kHuffmanTables) {
      if (!SetTables(segment, tables)) return Unknown();
    } else if (marker == kScan) {
      size_t count = components.size();
      if (count == 0 || segment.size() != 4 + 2 * count ||
          segment[0] != count) {
        return Unknown();
      }
      for (size_t i = 0; i < count; ++i) {
        size_t table = segment[1 + 2 * i + 1] >> 4;
        if (segment[1 + 2 * i] != components[i] || table >= kMostComponents ||
            !tables.at(table).is_set()) {
          return Unknown();
        }
        header.codes.push_back(tables.at(table));
      }
      // Predictor 1, and no bits left out.
      if (segment[1 + 2 * count] != 1 || segment[3 + 2 * count] != 0) {
        return Unknown();
      }
      header.size = at;
      return header;
    } else if (marker == kRestartInterval || marker < kLosslessFrame ||
               (marker > kHuffmanTables && marker < 0xD8)) {
      return Unknown();
    }
    // Any other says nothing about the samples.
  }
}

// The samples that others are foreseen from: the one before, or at the
// beginning of a row the one above.
uint16_t Foreseen(const Header &header, std::span<const uint16_t> samples,
                  size_t row, size_t place) {
  size_t components = header.codes.size();
  size_t at = row * header.row_samples() + place;
  if (place >= components) return samples[at - components];
  if (row > 0) return samples[at - header.row_samples()];
  return static_cast<uint16_t>(1U << (header.precision - 1));
}

// The bits of a scan, without the zeros that follow a byte of ones.
class ScanBits {
 public:
  explicit ScanBits(std::span<const uint8_t> scan) {
    bytes_.reserve(scan.size());
    for (size_t i = 0; i < scan.size(); ++i) {
      bytes_.push_back(scan[i]);
      if (scan[i] != 0xFF) continue;
      if (i + 1 == scan.size() || scan[i + 1] != 0) {
        // A marker, which ends it.
        bytes_.pop_back();
        break;
      }
      ++i;
    }
  }

  // The next 16 bits, with zeros after the end.
  uint32_t Next16() {
    while (count_ < 16) {
      window_ = window_ << 8 | (next_ < bytes_.size() ? bytes_[next_] : 0);
      ++next_;
      count_ += 8;
    }
    return static_cast<uint32_t>(window_ >> (count_ - 16)) & 0xFFFF;
  }
  // No more than 16, after Next16.
  void Skip(uint32_t bits) { count_ -= bits; }
  // Whether more bits were skipped than there are.
  bool is_past_end() const { return next_ - count_ / 8 > bytes_.size(); }

 private:
  std::vector<uint8_t> bytes_;
  size_t next_ = 0;
  uint64_t window_ = 0;
  uint32_t count_ = 0;
};

class ScanWriter {
 public:
  explicit ScanWriter(std::vector<uint8_t> &out) : out_(out) {}

  // The lowest `count` bits, no more than 16. The others are 0.
  void Put(uint32_t bits, uint32_t count) {
    window_ = window_ << count | bits;
    count_ += count;
    while (count_ >= 8) {
      count_ -= 8;
      auto byte = static_cast<uint8_t>(window_ >> count_ & 0xFF);
      out_.push_back(byte);
      if (byte == 0xFF) out_.push_back(0);
    }
  }
  void Fill(bool with_ones) {
    if (count_ == 0) return;
    uint32_t left = 8 - count_;
    Put(with_ones ? (1U << left) - 1 : 0, left);
  }

 private:
  std::vector<uint8_t> &out_;
  uint64_t window_ = 0;
  uint32_t count_ = 0;
};

absl::StatusOr<std::vector<uint16_t>> ReadScan(const Header &header,
                                               std::span<const uint8_t> scan) {
  ScanBits bits(scan);
  std::vector<uint16_t> samples(header.rows * header.row_samples());
  size_t at = 0;
  for (size_t row = 0; row < header.rows; ++row) {
    for (size_t place = 0; place < header.row_samples(); ++place, ++at) {
      const DistanceCode &code = header.codes[place % header.codes.size()];
      DistanceCode::Found found = code.Find(bits.Next16());
      if (found.bits == 0) return Unknown();
      bits.Skip(found.bits);
      JpegDistance distance = {.bits = found.symbol};
      uint32_t count = distance.bits_that_follow();
      distance.value = bits.Next16() >> (16 - count);
      bits.Skip(count);
      samples[at] =
          JpegSampleAt(distance, Foreseen(header, samples, row, place));
    }
    if (bits.is_past_end()) return Unknown();
  }
  return samples;
}

}  // namespace

absl::StatusOr<LosslessJpeg> ReadLosslessJpeg(std::span<const uint8_t> stream,
                                              size_t most_samples) {
  ASSIGN_OR_RETURN(Header header, ReadHeader(stream));
  // Each sample has a bit or more.
  if (header.rows > most_samples / header.row_samples() ||
      header.rows * header.row_samples() / 8 > stream.size()) {
    return Unknown();
  }
  ASSIGN_OR_RETURN(std::vector<uint16_t> samples,
                   ReadScan(header, stream.subspan(header.size)));
  for (bool with_ones : {true, false}) {
    ASSIGN_OR_RETURN(
        std::vector<uint8_t> again,
        WriteLosslessJpeg(stream.first(header.size), samples, with_ones));
    if (again.size() > stream.size() ||
        !absl::c_equal(again, stream.first(again.size()))) {
      continue;
    }
    return LosslessJpeg{.row_samples = header.row_samples(),
                        .rows = header.rows,
                        .samples = std::move(samples),
                        .header_size = header.size,
                        .fills_with_ones = with_ones,
                        .scan_end = again.size()};
  }
  return Unknown();
}

absl::StatusOr<std::vector<uint8_t>> WriteLosslessJpeg(
    std::span<const uint8_t> header_bytes, std::span<const uint16_t> samples,
    bool fills_with_ones) {
  ASSIGN_OR_RETURN(Header header, ReadHeader(header_bytes));
  if (header.size != header_bytes.size() ||
      samples.size() / header.row_samples() != header.rows ||
      samples.size() % header.row_samples() != 0) {
    return Unknown();
  }
  std::vector<uint8_t> stream(header_bytes.begin(), header_bytes.end());
  stream.reserve(stream.size() + samples.size() * 2);
  ScanWriter scan(stream);
  size_t at = 0;
  for (size_t row = 0; row < header.rows; ++row) {
    for (size_t place = 0; place < header.row_samples(); ++place, ++at) {
      JpegDistance distance =
          JpegDistanceOf(samples[at], Foreseen(header, samples, row, place));
      const DistanceCode::Code &code =
          header.codes[place % header.codes.size()].Of(distance.bits);
      if (code.bits == 0) return Unknown();
      scan.Put(code.code, code.bits);
      scan.Put(distance.value, distance.bits_that_follow());
    }
  }
  scan.Fill(fills_with_ones);
  return stream;
}

}  // namespace refold

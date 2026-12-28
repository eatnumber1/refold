// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_photo.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bedrock/span_of.h"
#include "refold/testonly/fake_zip.h"
#include "zlib.h"

namespace refold {
namespace {

// Of a normal distribution, near enough. The library's own may give other
// numbers in another version of it.
double Normal(std::mt19937 &random) {
  double sum = 0;
  for (int i = 0; i < 12; ++i) sum += static_cast<double>(random()) / 0x1p32;
  return sum - 6;
}

void AppendNumber(uint32_t number, size_t size, bool is_big_endian,
                  std::string &out) {
  for (size_t i = 0; i < size; ++i) {
    size_t place = is_big_endian ? size - 1 - i : i;
    out.push_back(static_cast<char>(number >> (8 * place) & 0xFF));
  }
}

// How much of the light is left at a place under lenses of a radius of 7.15,
// packed as tightly as circles can be. Near its edge a lens darkens fast.
double LensLight(double across, double down) {
  constexpr double kPitch = 14.3;
  constexpr double kRows = 12.4;
  double nearest = kPitch * kPitch;
  for (double row : {std::floor(down / kRows), std::ceil(down / kRows)}) {
    double shift = std::fmod(row, 2) * kPitch / 2;
    double column = std::round((across - shift) / kPitch);
    double x = across - shift - column * kPitch;
    double y = down - row * kRows;
    nearest = std::min(nearest, x * x + y * y);
  }
  return std::max(0.1, 1 - std::pow(nearest / 40, 3));
}

}  // namespace

std::vector<uint16_t> MakeSensorPicture(const FakeSensor &sensor) {
  constexpr double kBlack = 512;
  constexpr double kMost = 16'383;
  constexpr std::array<double, 4> kColours = {0.5, 1, 1, 0.7};
  std::mt19937 random(sensor.seed);
  std::vector<uint16_t> samples;
  samples.reserve(sensor.width * sensor.rows);
  for (size_t y = 0; y < sensor.rows; ++y) {
    for (size_t x = 0; x < sensor.width; ++x) {
      auto across = static_cast<double>(x);
      auto down = static_cast<double>(y);
      double light = 1500 + 1200 * std::sin(across / 90) * std::cos(down / 70);
      // Tiles of another brightness.
      if ((x / 150 + y / 100) % 3 == 0) light *= 2.5;
      light *= kColours[(y & 1) * 2 + (x & 1)];
      if (sensor.has_lenses) light *= LensLight(across, down);
      double sample = kBlack + light +
                      sensor.noise * std::sqrt(light + 20) * Normal(random);
      auto steps =
          static_cast<uint32_t>(std::clamp(sample, 0.0, kMost)) / sensor.step;
      uint32_t whole = steps * sensor.step;
      if (sensor.has_lenses) whole /= 16;
      samples.push_back(static_cast<uint16_t>(whole));
    }
  }
  return samples;
}

std::string SensorBytes(std::span<const uint16_t> samples) {
  std::string bytes;
  bytes.reserve(samples.size() * 2);
  for (uint16_t sample : samples) {
    bytes.push_back(static_cast<char>(sample & 0xFF));
    bytes.push_back(static_cast<char>(sample >> 8));
  }
  return bytes;
}

std::string FakeTiffHeader(uint32_t first, bool is_big_endian) {
  std::string header = is_big_endian ? "MM" : "II";
  AppendNumber(42, 2, is_big_endian, header);
  AppendNumber(first, 4, is_big_endian, header);
  return header;
}

std::string FakeTiffDirectory(std::span<const FakeTiffField> fields,
                              uint32_t next, bool is_big_endian) {
  constexpr uint32_t kLong = 4;
  std::string directory;
  AppendNumber(static_cast<uint32_t>(fields.size()), 2, is_big_endian,
               directory);
  for (const FakeTiffField &field : fields) {
    AppendNumber(field.tag, 2, is_big_endian, directory);
    AppendNumber(kLong, 2, is_big_endian, directory);
    AppendNumber(field.count, 4, is_big_endian, directory);
    AppendNumber(field.value, 4, is_big_endian, directory);
  }
  AppendNumber(next, 4, is_big_endian, directory);
  return directory;
}

std::string FakeArw(const FakeSensor &sensor) {
  constexpr uint32_t kInside = 64;
  constexpr uint32_t kPicture = 1024;
  auto width = static_cast<uint32_t>(sensor.width);
  auto rows = static_cast<uint32_t>(sensor.rows);
  std::string file = FakeTiffHeader(8);
  // 330 is the place of the directory of the picture.
  file += FakeTiffDirectory(
      std::array{FakeTiffField{.tag = 330, .value = kInside}}, 0);
  file.resize(kInside);
  // Its width, rows, bits, compression, filters, place and size.
  file += FakeTiffDirectory(
      std::array{FakeTiffField{.tag = 256, .value = width},
                 FakeTiffField{.tag = 257, .value = rows},
                 FakeTiffField{.tag = 258, .value = 14},
                 FakeTiffField{.tag = 259, .value = 1},
                 FakeTiffField{.tag = 262, .value = 32'803},
                 FakeTiffField{.tag = 273, .value = kPicture},
                 FakeTiffField{.tag = 279, .value = width * rows * 2}},
      0);
  file.resize(kPicture - 16, 'n');
  file += "of the camera...";
  file += SensorBytes(MakeSensorPicture(sensor));
  file += "after the picture";
  return file;
}

std::string LensBytes(std::span<const uint16_t> samples) {
  std::string bytes;
  for (; !samples.empty(); samples = samples.subspan(4)) {
    uint32_t low = 0;
    for (size_t i = 0; i < 4; ++i) {
      bytes.push_back(static_cast<char>(samples[i] / 4));
      low += (samples[i] % 4U) << (2 * i);
    }
    bytes.push_back(static_cast<char>(low));
  }
  return bytes;
}

std::string FakeLytroSection(std::string_view contents) {
  std::string section = "\x89LFC\r\n\x1A\n";
  AppendNumber(0, 4, true, section);
  AppendNumber(static_cast<uint32_t>(contents.size()), 4, true, section);
  if (contents.empty()) return section;
  section.append(80, 'h');
  section += contents;
  section.resize((section.size() + 15) / 16 * 16);
  return section;
}

std::string FakeLfr(const FakeSensor &sensor) {
  std::string file = "\x89LFP\r\n\x1A\n";
  AppendNumber(1, 4, true, file);
  AppendNumber(0, 4, true, file);
  file += FakeLytroSection("");
  file += FakeLytroSection("{\"thumbnail\": {\"width\": 64, \"height\": 48}}");
  file += FakeLytroSection(LensBytes(MakeSensorPicture(sensor)));
  file += FakeLytroSection(
      "{\n  \"image\": {\n    \"width\" : " + std::to_string(sensor.width) +
      ",\n    \"height\" : " + std::to_string(sensor.rows) + "\n  }\n}");
  return file;
}

std::string FakeDngOriginal(std::string_view file) {
  constexpr size_t kBlock = 65'536;
  size_t count = (file.size() + kBlock - 1) / kBlock;
  std::string value;
  AppendNumber(static_cast<uint32_t>(file.size()), 4, true, value);
  // The size, and where each block begins and the last one ends.
  size_t end = 4 * (count + 2);
  AppendNumber(static_cast<uint32_t>(end), 4, true, value);
  std::string blocks;
  for (size_t i = 0; i < count; ++i) {
    std::string_view block = file.substr(i * kBlock, kBlock);
    std::string packed = "\x78\x9C" + ZlibDeflate(block, 6);
    std::span<const uint8_t> bytes = bedrock::BlobOf(block);
    auto check = static_cast<uint32_t>(
        adler32(1, bytes.data(), static_cast<uInt>(bytes.size())));
    AppendNumber(check, 4, true, packed);
    end += packed.size();
    AppendNumber(static_cast<uint32_t>(end), 4, true, value);
    blocks += packed;
  }
  return value + blocks;
}

}  // namespace refold

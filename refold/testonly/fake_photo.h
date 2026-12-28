// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Made-up photos of a camera. They stand in for a camera's own files: only a
// camera writes those, and people's photos are no test data
// (docs/rules/data/fake-test-data.md).
#ifndef REFOLD_TESTONLY_FAKE_PHOTO_H_
#define REFOLD_TESTONLY_FAKE_PHOTO_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace refold {

struct FakeSensor {
  size_t width = 0;
  size_t rows = 0;
  // Samples are multiples of it: a camera that measures 12 bits writes them as
  // if they were 14.
  uint32_t step = 1;
  // How far samples are from the light that there was, times the square root of
  // that light: about 1 for a sensor that counts electrons.
  double noise = 1;
  uint32_t seed = 1;
  // As Lytro's sensor: a small lens is over every 14 samples or so, under which
  // it is darker at the edges. Samples have 10 bits.
  bool has_lenses = false;
};

// The rows of samples of 14 bits, behind red, green, green and blue filters: a
// scene of soft light with some edges, and the noise of light.
std::vector<uint16_t> MakeSensorPicture(const FakeSensor &sensor);

// Each as 2 bytes, the lower one first.
std::string SensorBytes(std::span<const uint16_t> samples);

// A field of a TIFF with one number, or, if `count` is another, with that many
// at the place that the number says.
struct FakeTiffField {
  uint16_t tag = 0;
  uint32_t value = 0;
  uint32_t count = 1;
};

// The first 8 bytes of a TIFF whose first directory is at `first`.
std::string FakeTiffHeader(uint32_t first, bool is_big_endian = false);
// A directory of them, with the place of the next one.
std::string FakeTiffDirectory(std::span<const FakeTiffField> fields,
                              uint32_t next, bool is_big_endian = false);

// A file as a Sony camera writes it without compression: two directories, some
// text, the picture, and more text.
std::string FakeArw(const FakeSensor &sensor);

// 4 samples of 10 bits in 5 bytes, as Lytro's cameras write them.
std::string LensBytes(std::span<const uint16_t> samples);
// A section of Lytro's files, or, if it is empty, its header.
std::string FakeLytroSection(std::string_view contents);
// An .lfr file of Lytro's Illum camera: the JSON that says how large a small
// picture is, the samples of the sensor, and the JSON that says how many these
// are. `sensor` has lenses, and a width that 4 divides.
std::string FakeLfr(const FakeSensor &sensor);

// A camera's own file as Adobe's DNG Converter puts it into a DNG
// (refold/dng_original.h). The converter runs on Windows and macOS alone, and
// their SDK takes this ready made.
std::string FakeDngOriginal(std::string_view file);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_PHOTO_H_

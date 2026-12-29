// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_jpeg.h"

// jpeglib.h needs these two first.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "jpeglib.h"

namespace refold {
namespace {

// The largest quantizer of a baseline picture.
constexpr unsigned kCoarsest = 255;
// The scale in percent that leaves quantizers as they are.
constexpr int kAsGiven = 100;

// A scene of soft light in several colours, with some edges.
std::vector<uint8_t> MakeRow(const FakeJpeg &picture, uint32_t y,
                             std::mt19937 &random) {
  std::vector<uint8_t> row;
  size_t samples =
      size_t{picture.width} * static_cast<size_t>(picture.components);
  if (picture.is_grey) {
    row.assign(samples, CENTERJSAMPLE);
    return row;
  }
  row.reserve(samples);
  for (uint32_t x = 0; x < picture.width; ++x) {
    double light = 110 + 60 * std::sin(x / 37.0) * std::cos(y / 29.0);
    if ((x / 45 + y / 35) % 3 == 0) light += 50;
    // Lines that lean.
    if ((x + 2 * y) % 90 < 4) light -= 70;
    for (int i = 0; i < picture.components; ++i) {
      double noise =
          picture.noise * (static_cast<double>(random()) / 0x1p31 - 1);
      double sample = light + 25 * i * std::sin((x + 60.0 * i) / 51.0) + noise;
      row.push_back(static_cast<uint8_t>(std::clamp(sample, 0.0, 255.0)));
    }
  }
  return row;
}

}  // namespace

std::string MakeJpeg(const FakeJpeg &picture) {
  jpeg_error_mgr errors = {};
  jpeg_compress_struct compress = {};
  // It ends the program at any error.
  compress.err = jpeg_std_error(&errors);
  jpeg_create_compress(&compress);
  unsigned char *bytes = nullptr;
  // It is what the library takes.
  unsigned long size = 0;  // NOLINT(google-runtime-int)
  jpeg_mem_dest(&compress, &bytes, &size);
  compress.image_width = picture.width;
  compress.image_height = picture.height;
  compress.input_components = picture.components;
  compress.in_color_space = picture.components == 1   ? JCS_GRAYSCALE
                            : picture.components == 3 ? JCS_RGB
                                                      : JCS_CMYK;
  jpeg_set_defaults(&compress);
  jpeg_set_quality(&compress, picture.quality, TRUE);
  if (picture.has_ends_only) {
    // The others get smaller than half of this, but for sharp edges.
    std::array<unsigned, DCTSIZE2> quantizers{};
    quantizers.fill(kCoarsest);
    quantizers.back() = 1;
    for (int table : {0, 1}) {
      jpeg_add_quant_table(&compress, table, quantizers.data(), kAsGiven, TRUE);
    }
  }
  compress.comp_info[0].h_samp_factor = picture.across;
  compress.comp_info[0].v_samp_factor = picture.down;
  compress.restart_interval = picture.restart_interval;
  compress.optimize_coding = picture.has_own_codes ? TRUE : FALSE;
  if (picture.is_progressive) jpeg_simple_progression(&compress);
  std::array<jpeg_scan_info, MAX_COMPS_IN_SCAN> scans = {};
  if (picture.has_scan_each) {
    for (int i = 0; i < picture.components; ++i) {
      jpeg_scan_info &scan = scans.at(static_cast<size_t>(i));
      scan.comps_in_scan = 1;
      scan.component_index[0] = i;
      scan.Se = DCTSIZE2 - 1;
    }
    compress.scan_info = scans.data();
    compress.num_scans = picture.components;
  }

  jpeg_start_compress(&compress, TRUE);
  if (!picture.comment.empty()) {
    std::vector<uint8_t> comment(picture.comment.begin(),
                                 picture.comment.end());
    jpeg_write_marker(&compress, JPEG_COM, comment.data(),
                      static_cast<unsigned>(comment.size()));
  }
  std::mt19937 random(picture.seed);
  for (uint32_t y = 0; y < picture.height; ++y) {
    std::vector<uint8_t> row = MakeRow(picture, y, random);
    std::array<JSAMPROW, 1> rows = {row.data()};
    jpeg_write_scanlines(&compress, rows.data(), 1);
  }
  jpeg_finish_compress(&compress);
  // The library writes unsigned bytes, and a string is made of char.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  std::string file(reinterpret_cast<const char *>(bytes), size);
  jpeg_destroy_compress(&compress);
  std::free(bytes);
  return file;
}

}  // namespace refold

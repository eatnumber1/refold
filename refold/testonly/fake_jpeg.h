// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// JPEG files of made-up pictures, written by the library of the Independent
// JPEG Group, from which most programs' come.
#ifndef REFOLD_TESTONLY_FAKE_JPEG_H_
#define REFOLD_TESTONLY_FAKE_JPEG_H_

#include <cstdint>
#include <string>

namespace refold {

struct FakeJpeg {
  uint32_t width = 160;
  uint32_t height = 120;
  // 1 for grey, 3 for colours, 4 for those of print.
  int components = 3;
  // How many blocks an MCU has of the first component. It has one of the
  // others.
  int across = 2;
  int down = 2;
  int quality = 85;
  // How far samples are from the scene.
  double noise = 3;
  uint32_t seed = 1;
  // The middle grey and nothing else, so that all numbers are 0.
  bool is_grey = false;
  // After how many MCUs all begins anew, or 0.
  uint32_t restart_interval = 0;
  // Codes that are made for this picture.
  bool has_own_codes = false;
  bool is_progressive = false;
  // Only the first and the last number of a block are not 0, so that a few
  // bytes stand for many numbers.
  bool has_ends_only = false;
  // A scan for each component, with all of its numbers.
  bool has_scan_each = false;
  // Is in the file, before its tables.
  std::string comment = {};
};

std::string MakeJpeg(const FakeJpeg &picture);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_JPEG_H_

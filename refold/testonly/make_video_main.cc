// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes a made-up video in YUV4MPEG2 for an encoder: make_video CHROMA OUT,
// where CHROMA is 420, 422 or mono. The same bytes each time.
//
// It has what an encoder treats in ways of its own: a background that stands
// still, one that scrolls by parts of a sample, shapes that move over both, a
// flash, a cut, and a corner of noise, which nothing predicts.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"

namespace refold {
namespace {

constexpr int kWidth = 176;
constexpr int kHeight = 112;
constexpr int kFrames = 30;
constexpr int kCut = 17;

// A smooth pattern in whole numbers: a sum of waves that are triangles.
int Wave(int place, int length) {
  int in_wave = place % length;
  return in_wave * 2 < length ? in_wave : length - in_wave;
}

// `x` and `y` are in samples of luma, also for chroma.
uint8_t Sample(int plane, int x, int y, int frame, std::mt19937 &random) {
  if (x >= kWidth - 24 && y < 24) return static_cast<uint8_t>(random());
  bool is_after_cut = frame >= kCut;
  int value = 60 + 50 * plane;
  if (y < kHeight / 2) {
    value += Wave(x * 3 + y + (is_after_cut ? 40 : 0), 64);
  } else {
    value += Wave(x * 4 + y * 3 + frame * 5, 90) + Wave(x * y / 8 + frame, 14);
  }
  for (int shape = 0; shape < 3; ++shape) {
    int left = (20 + 50 * shape + frame * (3 + shape)) % kWidth;
    int top = (10 + 30 * shape + frame * (2 - shape) + kHeight) % kHeight;
    if (x >= left && x < left + 18 + 9 * shape && y >= top && y < top + 21) {
      value = 200 - 40 * shape + ((x - left) * (y - top)) % 23;
    }
  }
  if (frame == 9) value += 30;
  return static_cast<uint8_t>(value);
}

std::string Video(std::string_view chroma) {
  int planes = chroma == "mono" ? 1 : 3;
  int rows_apart = chroma == "420" ? 2 : 1;
  std::mt19937 random(20261227);
  std::string video = absl::StrCat("YUV4MPEG2 W", kWidth, " H", kHeight,
                                   " F24:1 Ip A1:1 C", chroma, "\n");
  for (int frame = 0; frame < kFrames; ++frame) {
    video += "FRAME\n";
    for (int plane = 0; plane < planes; ++plane) {
      for (int y = 0; y < kHeight; y += plane == 0 ? 1 : rows_apart) {
        for (int x = 0; x < kWidth; x += plane == 0 ? 1 : 2) {
          video.push_back(
              static_cast<char>(Sample(plane, x, y, frame, random)));
        }
      }
    }
  }
  return video;
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  if (arguments.size() != 3) {
    absl::FPrintF(stderr, "usage: make_video CHROMA OUT\n");
    return 2;
  }
  absl::Status status = bedrock::WriteStringToFile(std::string(arguments[2]),
                                                   refold::Video(arguments[1]));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_video: %s\n", status.ToString());
  return 1;
}

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes a made-up photo as a camera and as Adobe's code for DNG files write
// it: make_dng ARW DNG DNG_ALONE. The first DNG has the ARW inside, as Adobe's
// DNG Converter does it, and the second one has not. Both have less at the
// edges.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "dng_auto_ptr.h"
#include "dng_camera_profile.h"
#include "dng_host.h"
#include "dng_image_writer.h"
#include "dng_memory.h"
#include "dng_memory_stream.h"
#include "dng_negative.h"
#include "dng_simple_image.h"
#include "refold/testonly/fake_photo.h"

namespace refold {
namespace {

constexpr FakeSensor kSensor = {.width = 800, .rows = 600};
constexpr size_t kLeft = 12;
constexpr size_t kTop = 6;
// They are no multiples of a tile's sides.
constexpr size_t kWidth = 770;
constexpr size_t kRows = 588;

std::string MakeDng(const std::string &original) {
  dng_host host;
  AutoPtr<dng_negative> negative(host.Make_dng_negative());
  negative->SetModelName("Made up");
  negative->SetRGB();
  negative->SetBayerMosaic(1);
  negative->SetWhiteLevel(16'383);
  negative->SetBlackLevel(512);
  negative->SetDefaultCropSize(kWidth, kRows);
  dng_vector neutral(3);
  for (uint32_t i = 0; i < 3; ++i) neutral[i] = 1;
  negative->SetCameraNeutral(neutral);
  AutoPtr<dng_camera_profile> profile(new dng_camera_profile);
  profile->SetColorMatrix1(dng_matrix_3by3(1, 0, 0, 0, 1, 0, 0, 0, 1));
  profile->SetCalibrationIlluminant1(lsD65);
  negative->AddProfile(profile);

  std::vector<uint16_t> samples = MakeSensorPicture(kSensor);
  AutoPtr<dng_image> image(new dng_simple_image(dng_rect(kRows, kWidth), 1,
                                                ttShort, host.Allocator()));
  std::vector<uint16_t> inside;
  for (size_t y = 0; y < kRows; ++y) {
    std::span<const uint16_t> row =
        std::span(samples).subspan((y + kTop) * kSensor.width + kLeft, kWidth);
    inside.insert(inside.end(), row.begin(), row.end());
  }
  dng_pixel_buffer buffer;
  buffer.fArea = image->Bounds();
  buffer.fPlane = 0;
  buffer.fPlanes = 1;
  buffer.fRowStep = kWidth;
  buffer.fColStep = 1;
  buffer.fPlaneStep = 1;
  buffer.fPixelType = ttShort;
  buffer.fPixelSize = 2;
  buffer.fData = inside.data();
  image->Put(buffer);
  negative->SetStage1Image(image);

  if (!original.empty()) {
    std::string value = FakeDngOriginal(original);
    AutoPtr<dng_memory_block> block(
        host.Allocate(static_cast<uint32_t>(value.size())));
    value.copy(block->Buffer_char(), value.size());
    negative->SetOriginalRawFileName("photo.arw");
    negative->SetHasOriginalRawFileData(true);
    negative->SetOriginalRawFileData(block);
  }

  dng_memory_stream stream(host.Allocator());
  dng_image_writer writer;
  writer.WriteDNG(host, stream, *negative);
  std::string file(stream.Length(), '\0');
  stream.SetReadPosition(0);
  stream.Get(file.data(), static_cast<uint32_t>(file.size()));
  return file;
}

}  // namespace
}  // namespace refold

int main(int argc, char **argv) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  CHECK_EQ(arguments.size(), 4U);
  std::string arw = refold::FakeArw(refold::kSensor);
  CHECK_OK(bedrock::WriteStringToFile(arguments[1], arw));
  CHECK_OK(bedrock::WriteStringToFile(arguments[2], refold::MakeDng(arw)));
  CHECK_OK(bedrock::WriteStringToFile(arguments[3], refold::MakeDng("")));
  return 0;
}

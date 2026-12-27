// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The inverse transforms of H.264 in one direction (ITU-T H.264, 8.5.10, 8.5.12
// and 8.5.13). Each makes numbers at most eight times as large as the largest
// that it is given (refold/core/proof/h264_transform_proof.cc).
#ifndef REFOLD_H264_TRANSFORM_STEP_H_
#define REFOLD_H264_TRANSFORM_STEP_H_

#include <array>
#include <cstdint>

namespace refold {

// The largest scaled coefficient: more than a stream of 14 bits may have
// (8.5.12), and few enough that both directions of a transform fit.
inline constexpr int32_t kH264MostScaled = 1 << 22;

// A Hadamard transform, in the order of 8.5.10.
constexpr std::array<int32_t, 4> H264Hadamard4(
    const std::array<int32_t, 4> &in) {
  int32_t a = in[0] + in[1];
  int32_t b = in[0] - in[1];
  int32_t c = in[2] - in[3];
  int32_t d = in[2] + in[3];
  return {a + d, a - d, b - c, b + c};
}

constexpr std::array<int32_t, 4> H264Transform4(
    const std::array<int32_t, 4> &in) {
  int32_t a = in[0] + in[2];
  int32_t b = in[0] - in[2];
  int32_t c = (in[1] >> 1) - in[3];
  int32_t d = in[1] + (in[3] >> 1);
  return {a + d, b + c, b - c, a - d};
}

// 8.5.13, in three parts: what the values 0, 2, 4 and 6 make, what 1, 3, 5 and
// 7 make, and the sums of the two.
constexpr std::array<int32_t, 4> H264EvenHalf8(
    const std::array<int32_t, 4> &in) {
  int32_t a0 = in[0] + in[2];
  int32_t a2 = in[0] - in[2];
  int32_t a4 = (in[1] >> 1) - in[3];
  int32_t a6 = in[1] + (in[3] >> 1);
  return {a0 + a6, a2 + a4, a2 - a4, a0 - a6};
}

constexpr std::array<int32_t, 4> H264OddHalf8(
    const std::array<int32_t, 4> &in) {
  int32_t a1 = -in[1] + in[2] - in[3] - (in[3] >> 1);
  int32_t a3 = in[0] + in[3] - in[1] - (in[1] >> 1);
  int32_t a5 = -in[0] + in[3] + in[2] + (in[2] >> 1);
  int32_t a7 = in[1] + in[2] + in[0] + (in[0] >> 1);
  return {a7 - (a1 >> 2), (a3 >> 2) - a5, a3 + (a5 >> 2), a1 + (a7 >> 2)};
}

constexpr std::array<int32_t, 8> H264JoinHalves8(
    const std::array<int32_t, 4> &even, const std::array<int32_t, 4> &odd) {
  return {even[0] + odd[0], even[1] + odd[1], even[2] + odd[2],
          even[3] + odd[3], even[3] - odd[3], even[2] - odd[2],
          even[1] - odd[1], even[0] - odd[0]};
}

constexpr std::array<int32_t, 8> H264Transform8(
    const std::array<int32_t, 8> &in) {
  return H264JoinHalves8(H264EvenHalf8({in[0], in[2], in[4], in[6]}),
                         H264OddHalf8({in[1], in[3], in[5], in[7]}));
}

}  // namespace refold

#endif  // REFOLD_H264_TRANSFORM_STEP_H_

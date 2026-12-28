// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which pictures an H.264 stream keeps to predict others from, and which of
// them a slice may use (ITU-T H.264, 8.2.1, 8.2.4 and 8.2.5). Only for frames.
//
// A stream may name pictures that are not there: it may be cut, or damaged.
// Then others stand for them, always the same ones.
#ifndef REFOLD_H264_REFERENCES_H_
#define REFOLD_H264_REFERENCES_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/h264_frame.h"
#include "refold/h264_headers.h"

namespace refold {

struct H264Reference {
  // Nothing if there is no such picture.
  const H264Frame *frame = nullptr;
  bool is_long_term = false;
};

// Borrows the pictures: whoever decodes owns them, and each has to stay as long
// as frames() names it.
class H264References {
 public:
  // max_num_ref_frames is at most this.
  static constexpr uint32_t kMost = 16;

  // Before the first slice of a picture: sets the frame's order and period.
  void Begin(const H264ParameterSets::Slice &slice, H264Frame &frame);
  // The two lists of a slice of the picture that has this order.
  std::array<std::vector<H264Reference>, 2> Lists(
      const H264ParameterSets::Slice &slice, int32_t order) const;
  // Those that are kept, as they came.
  std::vector<const H264Frame *> frames() const;
  // After the picture that `slice` is the first one of.
  void End(const H264ParameterSets::Slice &slice, H264Frame &frame);

 private:
  struct Kept {
    // Nothing for one that the stream left out.
    const H264Frame *frame = nullptr;
    bool is_long_term = false;
    // FrameNum, or LongTermFrameIdx.
    uint32_t number = 0;
  };

  static int64_t PicNum(const Kept &kept, uint32_t now, uint32_t numbers);
  int32_t OrderOf(const H264ParameterSets::Slice &slice);
  void MakeRoom(const H264ParameterSets::Slice &slice);
  void RemoveOldest(uint32_t now, uint32_t numbers);
  void Mark(const H264ParameterSets::Slice &slice,
            std::span<const H264Step> steps, H264Frame &frame, Kept &picture);
  std::vector<H264Reference> InOrder(const H264ParameterSets::Slice &slice,
                                     int32_t order, size_t list) const;
  void Reorder(const H264ParameterSets::Slice &slice, size_t list,
               std::vector<H264Reference> &pictures) const;

  std::vector<Kept> kept_;
  uint64_t period_ = 0;
  // PrevRefFrameNum, prevPicOrderCntMsb and -Lsb.
  uint32_t last_number_ = 0;
  int64_t last_high_ = 0;
  int64_t last_low_ = 0;
  // Of the picture before, whether it was kept or not: its frame_num, its
  // FrameNumOffset, and whether it reset all (operation 5).
  uint32_t before_number_ = 0;
  uint64_t before_offset_ = 0;
  bool has_reset_ = false;
};

}  // namespace refold

#endif  // REFOLD_H264_REFERENCES_H_

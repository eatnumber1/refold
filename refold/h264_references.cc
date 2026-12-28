// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_references.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "refold/h264_frame.h"
#include "refold/h264_headers.h"

namespace refold {
namespace {

uint32_t NumbersOf(const H264ParameterSets::Slice &slice) {
  return uint32_t{1} << slice.sequence.frame_number_bits;
}

size_t MostOf(const H264ParameterSets::Slice &slice) {
  return std::clamp<size_t>(slice.sequence.most_references, 1,
                            H264References::kMost);
}

}  // namespace

// Of one that is kept for long LongTermPicNum, which is below `numbers`.
int64_t H264References::PicNum(const Kept &kept, uint32_t now,
                               uint32_t numbers) {
  int64_t number = kept.number;
  return !kept.is_long_term && kept.number > now ? number - numbers : number;
}

// 8.2.1. Sums that no stream should have wrap around.
int32_t H264References::OrderOf(const H264ParameterSets::Slice &slice) {
  const H264Sequence &sequence = slice.sequence;
  const H264SliceHeader &header = slice.header;
  int64_t bottom = header.order_deltas[1];
  if (sequence.order_type == 0) {
    if (header.idr.has_value()) last_high_ = last_low_ = 0;
    int64_t range = int64_t{1} << sequence.order_bits;
    int64_t low = header.order;
    int64_t high = last_high_;
    if (low < last_low_ && last_low_ - low >= range / 2) {
      high += range;
    } else if (low > last_low_ && low - last_low_ > range / 2) {
      high -= range;
    }
    if (header.is_reference) {
      last_high_ = high;
      last_low_ = low;
    }
    return static_cast<int32_t>(high + low + std::min<int64_t>(bottom, 0));
  }
  // FrameNumOffset
  uint64_t offset = 0;
  if (!header.idr.has_value()) {
    offset = has_reset_ ? 0 : before_offset_;
    if (!has_reset_ && before_number_ > header.frame_number) {
      offset += NumbersOf(slice);
    }
  }
  before_offset_ = offset;
  uint64_t number = offset + header.frame_number;
  uint64_t other = header.is_reference ? 0 : 1;
  if (sequence.order_type == 2) {
    return header.idr.has_value()
               ? 0
               : static_cast<int32_t>(static_cast<int64_t>(2 * number - other));
  }
  uint64_t count = sequence.order_offsets.size();
  number = count == 0 || number == 0 ? 0 : number - (number > 0 ? other : 0);
  uint64_t expected = 0;
  if (number > 0) {
    uint64_t sum = 0;
    for (int32_t delta : sequence.order_offsets) {
      sum += static_cast<uint64_t>(int64_t{delta});
    }
    expected = (number - 1) / count * sum;
    for (uint64_t i = 0; i <= (number - 1) % count; ++i) {
      expected += static_cast<uint64_t>(int64_t{sequence.order_offsets[i]});
    }
  }
  if (!header.is_reference) {
    expected += static_cast<uint64_t>(int64_t{sequence.order_offset});
  }
  auto top = static_cast<int32_t>(
      expected + static_cast<uint64_t>(int64_t{header.order_deltas[0]}));
  return static_cast<int32_t>(
      top + std::min<int64_t>(sequence.bottom_offset + bottom, 0));
}

void H264References::RemoveOldest(uint32_t now, uint32_t numbers) {
  auto oldest = std::ranges::min_element(kept_, {}, [&](const Kept &kept) {
    return std::pair(kept.is_long_term, PicNum(kept, now, numbers));
  });
  if (oldest != kept_.end()) kept_.erase(oldest);
}

void H264References::MakeRoom(const H264ParameterSets::Slice &slice) {
  while (kept_.size() >= MostOf(slice)) {
    RemoveOldest(slice.header.frame_number, NumbersOf(slice));
  }
}

void H264References::Begin(const H264ParameterSets::Slice &slice,
                           H264Frame &frame) {
  const H264SliceHeader &header = slice.header;
  uint32_t numbers = NumbersOf(slice);
  if (header.idr.has_value()) {
    kept_.clear();
    ++period_;
  } else if (header.frame_number != last_number_ && !kept_.empty()) {
    // Those that were left out take room (8.2.5.2). Only the last ones matter.
    uint32_t missing =
        (header.frame_number + numbers - last_number_ - 1) % numbers;
    missing = std::min(missing, kMost);
    for (uint32_t i = missing; i > 0; --i) {
      uint32_t number = (header.frame_number + numbers - i) % numbers;
      while (kept_.size() >= MostOf(slice)) RemoveOldest(number, numbers);
      kept_.push_back({.frame = nullptr, .number = number});
      last_number_ = number;
    }
  }
  frame.order = OrderOf(slice);
  frame.period = period_;
}

// 8.2.4.2: the lists as they are if the slice does not say otherwise.
std::vector<H264Reference> H264References::InOrder(
    const H264ParameterSets::Slice &slice, int32_t order, size_t list) const {
  bool is_b = slice.header.type == H264SliceType::kB;
  // Which come first, by a number that is lower the earlier they come.
  std::vector<std::pair<std::tuple<int, int64_t>, H264Reference>> sorted;
  for (const Kept &kept : kept_) {
    int64_t number = PicNum(kept, slice.header.frame_number, NumbersOf(slice));
    std::tuple<int, int64_t> place = {0, -number};
    if (kept.is_long_term) {
      place = {2, number};
    } else if (is_b) {
      if (kept.frame == nullptr) continue;
      bool is_earlier = kept.frame->order < order;
      int64_t distance = int64_t{kept.frame->order} - order;
      place = {is_earlier == (list == 0) ? 0 : 1,
               is_earlier ? -distance : distance};
    }
    sorted.emplace_back(
        place,
        H264Reference{.frame = kept.frame, .is_long_term = kept.is_long_term});
  }
  std::ranges::stable_sort(sorted, {},
                           [](const auto &one) { return one.first; });
  std::vector<H264Reference> pictures;
  for (auto &[place, reference] : sorted) {
    pictures.push_back(std::move(reference));
  }
  return pictures;
}

// 8.2.4.3
void H264References::Reorder(const H264ParameterSets::Slice &slice, size_t list,
                             std::vector<H264Reference> &pictures) const {
  uint32_t now = slice.header.frame_number;
  uint32_t numbers = NumbersOf(slice);
  int64_t foreseen = now;
  size_t place = 0;
  for (const H264Step &step : slice.header.reorderings[list]) {
    if (place >= pictures.size()) return;
    bool is_long_term = step.operation == 2;
    int64_t number = step.number;
    if (!is_long_term) {
      int64_t distance = (number + 1) % numbers;
      foreseen =
          (foreseen + (step.operation == 0 ? -distance : distance) + numbers) %
          numbers;
      number = foreseen > now ? foreseen - numbers : foreseen;
    }
    auto found = std::ranges::find_if(kept_, [&](const Kept &kept) {
      return kept.is_long_term == is_long_term &&
             PicNum(kept, now, numbers) == number;
    });
    if (found == kept_.end()) continue;
    H264Reference reference = {.frame = found->frame,
                               .is_long_term = is_long_term};
    // It goes here, and leaves where it was after this place.
    size_t from = place;
    while (from + 1 < pictures.size() &&
           (pictures[from].frame != reference.frame ||
            pictures[from].is_long_term != is_long_term)) {
      ++from;
    }
    auto at = pictures.begin() + static_cast<ptrdiff_t>(place);
    std::move_backward(at, pictures.begin() + static_cast<ptrdiff_t>(from),
                       pictures.begin() + static_cast<ptrdiff_t>(from) + 1);
    *at = std::move(reference);
    ++place;
  }
}

std::array<std::vector<H264Reference>, 2> H264References::Lists(
    const H264ParameterSets::Slice &slice, int32_t order) const {
  std::array<std::vector<H264Reference>, 2> lists;
  if (slice.header.type == H264SliceType::kI) return lists;
  bool is_b = slice.header.type == H264SliceType::kB;
  for (size_t list = 0; list < (is_b ? 2 : 1); ++list) {
    lists[list] = InOrder(slice, order, list);
  }
  auto is_same = [](const H264Reference &one, const H264Reference &other) {
    return one.frame == other.frame;
  };
  if (lists[1].size() > 1 && std::ranges::equal(lists[0], lists[1], is_same)) {
    std::swap(lists[1][0], lists[1][1]);
  }
  for (size_t list = 0; list < 2; ++list) {
    lists[list].resize(slice.header.references[list]);
    Reorder(slice, list, lists[list]);
  }
  return lists;
}

// 8.2.5.4
void H264References::Mark(const H264ParameterSets::Slice &slice,
                          std::span<const H264Step> steps, H264Frame &frame,
                          Kept &picture) {
  uint32_t now = slice.header.frame_number;
  uint32_t numbers = NumbersOf(slice);
  auto remove = [&](bool is_long_term, auto test) {
    std::erase_if(kept_, [&](const Kept &kept) {
      return kept.is_long_term == is_long_term && test(kept);
    });
  };
  auto has_number = [&](int64_t number) {
    return [&, number](const Kept &kept) {
      return PicNum(kept, now, numbers) == number;
    };
  };
  for (const H264Step &step : steps) {
    int64_t before = int64_t{now} - step.number - 1;
    switch (step.operation) {
      case 1:
        remove(false, has_number(before));
        break;
      case 2:
        remove(true, has_number(step.number));
        break;
      case 3: {
        auto found = std::ranges::find_if(kept_, [&](const Kept &kept) {
          return !kept.is_long_term && has_number(before)(kept);
        });
        if (found == kept_.end()) break;
        Kept kept = *found;
        kept_.erase(found);
        remove(true, has_number(step.second));
        kept.is_long_term = true;
        kept.number = step.second;
        kept_.push_back(std::move(kept));
        break;
      }
      case 4:
        remove(true,
               [&](const Kept &kept) { return kept.number >= step.number; });
        break;
      case 5:
        kept_.clear();
        // From here on it is as if this were an IDR picture.
        has_reset_ = true;
        frame.order = 0;
        frame.period = ++period_;
        picture.number = 0;
        break;
      case 6:
        remove(true, has_number(step.number));
        picture.is_long_term = true;
        picture.number = step.number;
        break;
      default:
        break;
    }
  }
}

std::vector<const H264Frame *> H264References::frames() const {
  std::vector<const H264Frame *> frames;
  for (const Kept &kept : kept_) {
    if (kept.frame != nullptr) frames.push_back(kept.frame);
  }
  return frames;
}

void H264References::End(const H264ParameterSets::Slice &slice,
                         H264Frame &frame) {
  const H264SliceHeader &header = slice.header;
  has_reset_ = false;
  before_number_ = header.frame_number;
  if (!header.is_reference) return;
  Kept picture = {.frame = &frame, .number = header.frame_number};
  if (header.idr.has_value()) {
    picture.is_long_term = header.is_long_term;
    if (header.is_long_term) picture.number = 0;
  } else if (header.markings.has_value()) {
    Mark(slice, *header.markings, frame, picture);
  }
  if (has_reset_) {
    last_high_ = 0;
    // That of its top field, whose order may be behind the bottom one's.
    last_low_ = std::max<int64_t>(-int64_t{header.order_deltas[1]}, 0);
    before_number_ = 0;
  }
  last_number_ = before_number_;
  MakeRoom(slice);
  kept_.push_back(std::move(picture));
}

}  // namespace refold

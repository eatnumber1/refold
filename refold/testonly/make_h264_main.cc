// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes an H.264 stream that no encoder would make: make_h264 KIND OUT, where
// KIND is one of those in KindOf. The same bytes each time.
//
// Its macroblocks are random (refold/testonly/h264_random_elements.h), and so
// is all that its headers say about how to make the pictures: which are kept
// and for how long, the lists of them, their order, the weights. It holds to
// what the standard asks of a stream, so that each decoder must make the same
// pictures of it.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_references.h"
#include "refold/h264_slice_data.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/h264_random_elements.h"

namespace refold {
namespace {

constexpr uint32_t kWidth = 8;
constexpr uint32_t kHeight = 6;
constexpr uint32_t kPictures = 150;

struct Kind {
  H264Sequence sequence;
  bool leaves_out_pictures = false;
  // Whether the sequence has lists of scaling weights, some of them those of
  // the standard. They are large, so not for 8 bits, where FFmpeg makes samples
  // of 16 bits in between.
  bool has_scaling = false;
  // Whether some pictures begin anew without being IDR pictures (operation 5).
  bool resets = false;
  bool has_cabac = true;
};

std::optional<Kind> KindOf(std::string_view name) {
  Kind kind;
  H264Sequence &sequence = kind.sequence;
  sequence.width = kWidth;
  sequence.height = kHeight;
  sequence.frame_number_bits = 5;
  sequence.order_bits = 7;
  sequence.most_references = 5;
  if (name == "random") return kind;
  if (name == "random_corners") {
    // Motion that follows from others does so by 8x8 blocks.
    sequence.direct_8x8 = true;
    sequence.most_references = 3;
    return kind;
  }
  if (name == "random_steps") {
    sequence.order_type = 1;
    sequence.order_offset = -3;
    sequence.bottom_offset = 1;
    sequence.order_offsets = {8, 14, 6};
    sequence.frame_number_bits = 4;
    return kind;
  }
  if (name == "random_forward") {
    sequence.order_type = 2;
    sequence.frame_number_bits = 4;
    sequence.most_references = 2;
    // Only here: after one, FFmpeg 7.0.2 leaves the order of that picture and
    // FrameNumOffset as they are, which should become 0 (8.2.1). Here neither
    // changes a picture. H264ReferencesTest has the others.
    kind.resets = true;
    return kind;
  }
  if (name == "random_gaps") {
    kind.leaves_out_pictures = true;
    sequence.frame_number_bits = 4;
    return kind;
  }
  if (name == "random_deep") {
    sequence.chroma = 2;
    sequence.luma_bits = 10;
    sequence.chroma_bits = 10;
    // The parameters' own lists fall back on these.
    kind.has_scaling = true;
    return kind;
  }
  kind.has_cabac = false;
  if (name == "random_cavlc") return kind;
  if (name == "random_cavlc_deep") {
    sequence.chroma = 2;
    sequence.luma_bits = 10;
    sequence.chroma_bits = 10;
    sequence.direct_8x8 = true;
    return kind;
  }
  return std::nullopt;
}

class Maker {
 public:
  explicit Maker(Kind kind) : kind_(std::move(kind)) {
    if (kind_.has_scaling) kind_.sequence.scaling = Scaling();
    slice_.sequence = kind_.sequence;
  }

  std::vector<uint8_t> Make() {
    Append(0x67, SequencePayload(kind_.sequence, kind_.leaves_out_pictures));
    for (uint32_t i = 0; i < kPictures; ++i) {
      AddPicture(i % 50 == 0, kind_.resets && i % 50 == 30);
    }
    return std::move(stream_);
  }

 private:
  // A picture that is kept.
  struct Kept {
    uint32_t number = 0;
    std::optional<uint32_t> long_term = std::nullopt;
    // Not one that was left out.
    bool is_there = true;
  };

  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }
  int32_t UpTo(int32_t most) {
    return static_cast<int32_t>(Below(static_cast<uint32_t>(2 * most + 1))) -
           most;
  }

  void Append(uint8_t header, const std::vector<uint8_t> &payload) {
    stream_.insert(stream_.end(), {0, 0, 0, 1, header});
    std::vector<uint8_t> escaped = EscapeNal(payload);
    stream_.insert(stream_.end(), escaped.begin(), escaped.end());
  }

  H264Scaling Scaling() {
    H264Scaling scaling;
    H264Scaling standard = H264DefaultScaling();
    auto fill = [&](auto &lists, const auto &standards) {
      for (size_t i = 0; i < lists.size(); ++i) {
        if (Below(3) == 0) continue;
        if (kind_.has_scaling && Below(3) == 0) {
          lists[i] = standards[i];
          continue;
        }
        for (uint8_t &weight : lists[i].emplace()) {
          weight = static_cast<uint8_t>(10 + Below(12));
        }
      }
    };
    fill(scaling.small, standard.small);
    fill(scaling.large, standard.large);
    return scaling;
  }

  void ChooseParameters() {
    H264Parameters &parameters = slice_.parameters;
    parameters = {};
    parameters.has_cabac = kind_.has_cabac;
    parameters.has_deblocking = true;
    parameters.has_8x8 = Below(2) == 0;
    parameters.weighs_p = Below(2) == 0;
    parameters.weighs_b = Below(3);
    parameters.has_order_delta = Below(2) == 0;
    parameters.has_constrained_intra = Below(3) == 0;
    parameters.chroma_quantizers = {UpTo(6), UpTo(6)};
    if (Below(3) == 0) parameters.scaling = Scaling();
    Append(0x68, ParametersPayload(parameters));
  }

  // 8.2.5.3
  void DropOldest() {
    auto oldest = std::ranges::find_if(
        kept_, [](const Kept &kept) { return !kept.long_term.has_value(); });
    kept_.erase(oldest);
  }

  size_t ShortTerm() const {
    return static_cast<size_t>(std::ranges::count_if(
        kept_, [](const Kept &kept) { return !kept.long_term.has_value(); }));
  }

  void Drop(auto test) { std::erase_if(kept_, test); }
  void DropLongTerm(uint32_t number) {
    Drop([&](const Kept &kept) { return kept.long_term == number; });
  }

  // What becomes of those that are kept, once this one is.
  void ChooseMarkings(Kept now, bool resets) {
    H264SliceHeader &header = slice_.header;
    header.markings.reset();
    bool must_say = ShortTerm() == 0 && kept_.size() == Most();
    if (!must_say && !resets && Below(3) != 0) {
      if (kept_.size() == Most()) DropOldest();
      kept_.push_back(now);
      return;
    }
    std::vector<H264Step> &steps = header.markings.emplace();
    if (resets) {
      steps.push_back({.operation = 5});
      kept_ = {{.number = 0}};
      long_term_end_ = 0;
      number_ = 0;
      return;
    }
    if (long_term_end_ == 0 || Below(6) == 0) {
      long_term_end_ = Below(4);
      steps.push_back({.operation = 4, .number = long_term_end_});
      Drop([&](const Kept &kept) {
        return kept.long_term.has_value() && *kept.long_term >= long_term_end_;
      });
    }
    // frame_num is one that no other has, but for those that were left out.
    auto back_to = [&](const Kept &kept) {
      return (now.number + Numbers() - kept.number) % Numbers() - 1;
    };
    if (long_term_end_ > 0 && ShortTerm() > 0 && Below(2) == 0) {
      size_t which = Below(static_cast<uint32_t>(kept_.size()));
      if (kept_[which].is_there && !kept_[which].long_term.has_value()) {
        Kept kept = kept_[which];
        kept.long_term = Below(long_term_end_);
        steps.push_back({.operation = 3,
                         .number = back_to(kept),
                         .second = *kept.long_term});
        kept_.erase(kept_.begin() + static_cast<ptrdiff_t>(which));
        DropLongTerm(*kept.long_term);
        kept_.push_back(kept);
      }
    }
    if (long_term_end_ > 0 && Below(2) == 0) {
      now.long_term = Below(long_term_end_);
    }
    // Room is made before this one is kept, also if it takes another's number.
    while (kept_.size() >= Most() || (!kept_.empty() && Below(4) == 0)) {
      size_t which = Below(static_cast<uint32_t>(kept_.size()));
      const Kept &kept = kept_[which];
      steps.push_back(kept.long_term.has_value()
                          ? H264Step{.operation = 2, .number = *kept.long_term}
                          : H264Step{.operation = 1, .number = back_to(kept)});
      kept_.erase(kept_.begin() + static_cast<ptrdiff_t>(which));
    }
    if (now.long_term.has_value()) {
      steps.push_back({.operation = 6, .number = *now.long_term});
      DropLongTerm(*now.long_term);
    }
    kept_.push_back(now);
  }

  uint32_t Most() const { return kind_.sequence.most_references; }
  uint32_t Numbers() const {
    return uint32_t{1} << kind_.sequence.frame_number_bits;
  }

  // The order of the picture: one that none has, after that of the picture that
  // began anew, and that lets a decoder show them in order without keeping more
  // than sixteen (C.4.5.3).
  bool IsGoodOrder(int32_t order) const {
    return !orders_.contains(order) && order > first_order_ &&
           std::distance(orders_.upper_bound(order), orders_.end()) <= 6;
  }

  // Fills in the header's order, and gives what that makes the picture's.
  int32_t ChooseOrder(uint32_t unit_type, bool is_reference) {
    H264SliceHeader &header = slice_.header;
    header.is_reference = is_reference;
    header.idr = unit_type == 5 ? std::optional<uint32_t>(0) : std::nullopt;
    header.frame_number = number_;
    if (unit_type == 5) orders_.clear();
    uint32_t orders = uint32_t{1} << kind_.sequence.order_bits;
    while (true) {
      header.order = 0;
      header.order_deltas = {0, 0};
      if (kind_.sequence.order_type == 0 && unit_type != 5) {
        int32_t last = orders_.empty() ? 0 : *orders_.rbegin();
        header.order =
            static_cast<uint32_t>(last + 12 - static_cast<int32_t>(Below(24))) %
            orders;
      }
      if (kind_.sequence.order_type == 1 && unit_type != 5) {
        header.order_deltas[0] = UpTo(12);
      }
      if (slice_.parameters.has_order_delta && unit_type != 5) {
        header.order_deltas[1] = UpTo(3);
      }
      H264References probe = references_;
      H264Frame frame;
      probe.Begin(slice_, frame);
      if (kind_.sequence.order_type == 2 || unit_type == 5 ||
          IsGoodOrder(frame.order)) {
        orders_.insert(frame.order);
        if (unit_type == 5) first_order_ = frame.order;
        return frame.order;
      }
    }
  }

  // Which pictures a list begins with. If some are not there, it says all, so
  // that none of those is in it (8.2.5.2).
  void ChooseList(size_t list) {
    H264SliceHeader &header = slice_.header;
    std::vector<H264Step> &steps = header.reorderings[list];
    steps.clear();
    std::vector<Kept> there;
    std::ranges::copy_if(kept_, std::back_inserter(there),
                         [](const Kept &kept) { return kept.is_there; });
    bool is_whole = there.size() < kept_.size();
    std::set<size_t> taken;
    auto foreseen = static_cast<int32_t>(number_);
    auto numbers = static_cast<int32_t>(Numbers());
    uint32_t count = is_whole ? 1 + Below(4) : Below(2) * Below(5);
    for (uint32_t i = 0; i < count; ++i) {
      size_t which = Below(static_cast<uint32_t>(there.size()));
      taken.insert(which);
      const Kept &kept = there[which];
      if (kept.long_term.has_value()) {
        steps.push_back({.operation = 2, .number = *kept.long_term});
        continue;
      }
      auto number = static_cast<int32_t>(kept.number);
      // Either way around.
      bool is_back = Below(2) == 0;
      int32_t distance = is_back ? foreseen - number : number - foreseen;
      if (distance <= 0) distance += numbers;
      steps.push_back({.operation = is_back ? 0U : 1U,
                       .number = static_cast<uint32_t>(distance - 1)});
      foreseen = number;
    }
    // One that is named twice is there twice.
    auto most = static_cast<uint32_t>(there.size() + count - taken.size());
    header.references[list] = is_whole ? count : 1 + Below(most);
    // The steps that it has no room for would be too many (7.4.3.1).
    header.references[list] = std::max(header.references[list], count);
  }

  void ChooseWeights(size_t list) {
    H264SliceHeader &header = slice_.header;
    header.weights[list].clear();
    for (uint32_t i = 0; i < header.references[list]; ++i) {
      H264Weight &weight = header.weights[list].emplace_back();
      for (size_t plane = 0; plane < 3; ++plane) {
        int32_t one = 1 << header.weight_bits[plane == 0 ? 0 : 1];
        weight.weights[plane] = one + UpTo(10);
        weight.offsets[plane] = UpTo(10);
      }
    }
  }

  // Whether the motion of the first picture of list 1 refers to pictures that
  // are in list 0 (8.4.1.2.3).
  bool MayFollowInTime(int32_t order) const {
    std::array<std::vector<H264Reference>, 2> lists =
        references_.Lists(slice_, order);
    auto refers = refers_.find(lists[1][0].frame->number);
    if (refers == refers_.end()) return false;
    std::set<uint64_t> numbers;
    for (const H264Reference &one : lists[0]) numbers.insert(one.frame->number);
    return std::ranges::includes(numbers, refers->second);
  }

  void ChooseHeader(int32_t order) {
    H264SliceHeader &header = slice_.header;
    header.references = {0, 0};
    header.reorderings = {};
    header.weights = {};
    header.deblocking = Below(3);
    header.deblocking_offsets = {UpTo(6), UpTo(6)};
    header.context_table = header.type == H264SliceType::kI ? 0 : 1 + Below(3);
    header.weight_bits = {Below(6), Below(6)};
    size_t lists = header.type == H264SliceType::kI   ? 0
                   : header.type == H264SliceType::kP ? 1
                                                      : 2;
    for (size_t list = 0; list < lists; ++list) {
      ChooseList(list);
      ChooseWeights(list);
    }
    header.is_direct_spatial =
        lists < 2 || !MayFollowInTime(order) || Below(4) == 0;
  }

  void AddPicture(bool is_first, bool resets) {
    if (Below(3) == 0 || is_first) ChooseParameters();
    if (is_first) {
      kept_.clear();
      number_ = 0;
    } else if (kind_.leaves_out_pictures && was_kept_ && Below(5) == 0) {
      // Not after one that is not kept, whose number FFmpeg counts from then,
      // instead of the last kept one's (7.4.3).
      for (uint32_t left = 1 + Below(3); left > 0; --left) {
        if (kept_.size() == Most() && ShortTerm() == 0) break;
        if (kept_.size() == Most()) DropOldest();
        kept_.push_back({.number = number_, .is_there = false});
        number_ = (number_ + 1) % Numbers();
      }
    }
    bool has_any = std::ranges::any_of(
        kept_, [](const Kept &kept) { return kept.is_there; });
    // With order type 2 no two in a row are not kept.
    bool is_kept = is_first || resets || Below(2) == 0 ||
                   (kind_.sequence.order_type == 2 && !was_kept_);
    was_kept_ = is_kept;
    H264SlicePlace place = {.unit_type = is_first ? 5U : 1U,
                            .reference = is_kept ? 1 + Below(3) : 0};
    int32_t order = ChooseOrder(place.unit_type, is_kept);
    place.frame_number = number_;
    place.order = slice_.header.order;

    H264Frame &frame = pictures_.emplace_back();
    frame.number = ++frames_;
    references_.Begin(slice_, frame);
    std::set<uint64_t> refers;
    uint32_t slices = 1 + Below(3);
    std::vector<uint32_t> starts = {0};
    while (starts.size() < slices) {
      starts.push_back(starts.back() + 1 + Below(kWidth * kHeight / 3 - 1));
    }
    std::vector<std::vector<uint8_t>> payloads;
    std::vector<Kept> before = kept_;
    uint32_t number = number_;
    bool is_long_term = is_first && Below(2) == 0;
    slice_.header.is_long_term = is_long_term;
    if (is_first) {
      kept_ = {{.number = 0,
                .long_term =
                    is_long_term ? std::optional<uint32_t>(0) : std::nullopt}};
      long_term_end_ = is_long_term ? 1 : 0;
      slice_.header.markings.reset();
    } else if (is_kept) {
      ChooseMarkings({.number = number_}, resets);
    } else {
      slice_.header.markings.reset();
    }
    std::vector<Kept> after = std::exchange(kept_, before);
    uint32_t next = std::exchange(number_, number);

    // P and B do not meet in one picture, as FFmpeg compares other references
    // there than 8.7.2.1 says.
    H264SliceType type = kind_.sequence.order_type == 2 || Below(5) < 2
                             ? H264SliceType::kP
                             : H264SliceType::kB;
    for (uint32_t i = 0; i < slices; ++i) {
      H264SliceHeader &header = slice_.header;
      header.type = !has_any || Below(10) == 0 ? H264SliceType::kI : type;
      header.first_macroblock = starts[i];
      // Higher ones where there is room for what they make, so that edges next
      // to samples are smoothed too.
      header.quantizer = 6 + static_cast<int32_t>(
                                 Below(4 + kind_.sequence.luma_bits * 8 - 56));
      ChooseHeader(order);
      std::array<std::vector<H264Reference>, 2> lists =
          references_.Lists(slice_, order);
      for (const std::vector<H264Reference> &list : lists) {
        for (const H264Reference &one : list) {
          refers.insert(one.frame->number);
        }
      }
      std::vector<uint8_t> payload = BeginSlice(slice_, place);
      uint32_t end = i + 1 < slices ? starts[i + 1] : kWidth * kHeight;
      H264RandomElements in(slice_, end - starts[i], /*are_wild=*/false,
                            random_);
      WriteH264Slice(slice_, in, payload);
      Append(static_cast<uint8_t>(place.reference << 5 | place.unit_type),
             payload);
    }
    references_.End(slice_, frame);
    kept_ = std::move(after);
    // Decoders remember the lists of one slice, as encoders use no others.
    if (is_kept && slices == 1) refers_[frame.number] = std::move(refers);
    if (resets) {
      orders_ = {0};
      first_order_ = 0;
    }
    number_ = is_kept ? (next + 1) % Numbers() : next;
  }

  Kind kind_;
  H264ParameterSets::Slice slice_;
  std::mt19937 random_{20261227};
  std::vector<uint8_t> stream_;
  // All of them, in places that stay, and without samples.
  std::deque<H264Frame> pictures_;
  H264References references_;
  // In the order in which they came.
  std::vector<Kept> kept_;
  // MaxLongTermFrameIdx, and one more.
  uint32_t long_term_end_ = 0;
  // frame_num of the next one.
  uint32_t number_ = 0;
  uint64_t frames_ = 0;
  bool was_kept_ = true;
  // Since the last picture that all others come after.
  std::set<int32_t> orders_;
  int32_t first_order_ = 0;
  // By H264Frame::number: those that its motion may refer to.
  std::map<uint64_t, std::set<uint64_t>> refers_;
};

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  std::optional<refold::Kind> kind;
  if (arguments.size() == 3) kind = refold::KindOf(arguments[1]);
  if (!kind.has_value()) {
    absl::FPrintF(stderr, "usage: make_h264 KIND OUT\n");
    return 2;
  }
  std::vector<uint8_t> stream = refold::Maker(*std::move(kind)).Make();
  absl::Status status = bedrock::WriteStringToFile(
      std::string(arguments[2]), std::string(stream.begin(), stream.end()));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_h264: %s\n", status.ToString());
  return 1;
}

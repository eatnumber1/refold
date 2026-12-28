// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_find.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/adpcm_model.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

using Frame = std::span<const uint8_t, kAdpcmFrameBytes>;

// So few frames that are not silent may look like sound by chance.
constexpr uint64_t kLeastFrames = 128;
// So many frames of zeros part two sounds. They pack well as they are.
constexpr uint64_t kMostZeroFrames = 64;
// A shorter sound is given with the next one.
constexpr uint64_t kLeastSoundBytes = 1024;
constexpr uint64_t kWindowBytes = uint64_t{1} << 16;
constexpr uint64_t kMostWindowBytes = uint64_t{1} << 20;

// Whether a frame could begin with these: one of five filters, one of 13
// scales, and three flags.
bool IsHeader(uint8_t first, uint8_t flags) {
  return first >> 4 <= 4 && (first & 0xF) <= 12 && flags <= 7;
}

bool IsLoudNumber(uint32_t number) { return number >= 4 && number < 12; }

// Frames behind each other, as far as they look like sound. A long run is
// looked at in windows, so that little is remembered of other data.
class Run {
 public:
  void Add(uint64_t offset, Frame frame) {
    if (absl::c_all_of(frame, [](uint8_t byte) { return byte == 0; })) {
      if (is_going() && ++zeros_ > kMostZeroFrames) End();
      return;
    }
    if (cuts_.empty()) cuts_.push_back(offset);
    zeros_ = 0;
    end_ = offset + kAdpcmFrameBytes;
    std::span<const uint8_t> numbers = frame.subspan(2);
    if (absl::c_any_of(numbers, [](uint8_t byte) { return byte != 0; })) {
      ++heard_;
      // The scale is chosen so that the largest number is a large one.
      if (absl::c_any_of(numbers, [](uint8_t byte) {
            return IsLoudNumber(byte & 0xF) || IsLoudNumber(byte >> 4);
          })) {
        ++loud_;
      }
      // Data of small numbers looks like a header everywhere.
      if (IsHeader(frame[8], frame[9])) ++alike_;
    }
    if ((frame[1] & 1) != 0 && end_ - cuts_.back() >= kLeastSoundBytes) {
      cuts_.push_back(end_);
    }
    // With a sound, if one ends in time, so that no window parts it.
    uint64_t window = end_ - cuts_.front();
    if (window >= kMostWindowBytes ||
        (window >= kWindowBytes && cuts_.back() == end_)) {
      EndWindow();
    }
  }
  void End() {
    if (cuts_.empty()) return;
    EndWindow();
    cuts_.clear();
    zeros_ = 0;
    was_sound_ = false;
  }
  bool is_going() const { return !cuts_.empty(); }
  const std::vector<AdpcmSound> &found() const { return found_; }

 private:
  // The last window of a sound may be a short one.
  void EndWindow() {
    was_sound_ = heard_ >= (was_sound_ ? 0 : kLeastFrames) &&
                 loud_ >= heard_ / 4 * 3 && alike_ <= heard_ / 4;
    if (was_sound_) {
      if (cuts_.back() != end_) cuts_.push_back(end_);
      for (size_t i = 1; i < cuts_.size(); ++i) {
        found_.push_back(
            {.offset = cuts_[i - 1], .size = cuts_[i] - cuts_[i - 1]});
      }
    }
    cuts_.assign(1, end_);
    heard_ = loud_ = alike_ = 0;
  }

  // Where the sounds of the window begin, and after the last whole one its end
  // so far.
  std::vector<uint64_t> cuts_;
  uint64_t end_ = 0;
  uint64_t zeros_ = 0;
  uint64_t heard_ = 0;
  uint64_t loud_ = 0;
  uint64_t alike_ = 0;
  // Whether the window before this one was sound.
  bool was_sound_ = false;
  std::vector<AdpcmSound> found_;
};

}  // namespace

absl::StatusOr<std::vector<AdpcmSound>> FindAdpcm(const Bytes &bytes) {
  // By where in 16 bytes the frames begin.
  std::array<Run, kAdpcmFrameBytes> runs;
  constexpr uint64_t kReadBytes = uint64_t{1} << 20;
  std::vector<uint8_t> block;
  for (uint64_t begin = 0; begin + kAdpcmFrameBytes <= bytes.size();
       begin += kReadBytes) {
    // With what the last frames have of the next block.
    block.resize(
        std::min(kReadBytes + kAdpcmFrameBytes - 1, bytes.size() - begin));
    RETURN_IF_ERROR(bytes.ReadAt(begin, block));
    for (size_t at = 0; at + kAdpcmFrameBytes <= block.size(); ++at) {
      Run &run = runs[at % kAdpcmFrameBytes];
      if (IsHeader(block[at], block[at + 1])) {
        run.Add(begin + at,
                std::span(block).subspan(at).first<kAdpcmFrameBytes>());
      } else if (run.is_going()) {
        run.End();
      }
    }
  }
  std::vector<AdpcmSound> all;
  for (Run &run : runs) {
    run.End();
    all.insert(all.end(), run.found().begin(), run.found().end());
  }
  absl::c_sort(all, [](const AdpcmSound &a, const AdpcmSound &b) {
    return std::pair(a.offset, b.size) < std::pair(b.offset, a.size);
  });
  std::vector<AdpcmSound> apart;
  uint64_t end = 0;
  for (const AdpcmSound &sound : all) {
    if (sound.offset < end) continue;
    apart.push_back(sound);
    end = sound.offset + sound.size;
  }
  return apart;
}

}  // namespace refold

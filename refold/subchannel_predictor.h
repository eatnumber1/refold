// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the subchannel data of a CD's next sector should be. All but a few
// bytes of it follow from the sector before, so only the difference needs to be
// stored.
//
// Stored data depends on each bit of what is predicted here: a change makes
// another version of the format in subchannel_codec.h.
#ifndef REFOLD_SUBCHANNEL_PREDICTOR_H_
#define REFOLD_SUBCHANNEL_PREDICTOR_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

// 12 bytes of each of the channels P to W: a sector of a CloneCD .sub file.
inline constexpr size_t kSubchannelBytes = 96;
using SubchannelSector = std::array<uint8_t, kSubchannelBytes>;

// What channel Q has (ECMA-130, section 22). Most sectors have their place on
// the disc. About one of 100 has the disc's catalogue number instead, and
// another the track's ISRC.
enum class SubchannelKind : uint8_t { kPlace, kCatalogue, kIsrc };
inline constexpr size_t kSubchannelKinds = 3;

class SubchannelPredictor {
 public:
  // The next sector, if its channel Q is of `kind`.
  SubchannelSector Predict(SubchannelKind kind) const;

  // The kind for which the most bytes of `actual`, the next sector, are right.
  SubchannelKind KindOf(
      std::span<const uint8_t, kSubchannelBytes> actual) const;

  // Goes on to the sector after `actual`, which was the next one.
  void Update(std::span<const uint8_t, kSubchannelBytes> actual);

 private:
  // Channel Q of the last sector that had its place, and how many there were
  // from that one to the next.
  struct Place {
    uint8_t control = 0;
    uint8_t track = 0;
    uint8_t index = 0;
    // In sectors, from the start of the track and of the disc.
    uint32_t in_track = 0;
    uint32_t on_disc = 0;
    uint32_t age = 0;
  };

  bool has_place_ = false;
  Place place_;
  // The number of each kind but kPlace, with what comes before it.
  std::array<std::array<uint8_t, 9>, kSubchannelKinds> numbers_{};
  bool is_pause_ = false;
};

}  // namespace refold

#endif  // REFOLD_SUBCHANNEL_PREDICTOR_H_

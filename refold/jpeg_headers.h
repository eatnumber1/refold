// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The segments of a JPEG file that say how its scans are coded (ITU-T T.81,
// annex B). refold/jpeg_scan.h and refold/jpeg_picture.h say which scans they
// know.
#ifndef REFOLD_JPEG_HEADERS_H_
#define REFOLD_JPEG_HEADERS_H_

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"

namespace refold {

inline constexpr uint8_t kJpegScanMarker = 0xDA;
inline constexpr uint8_t kFirstJpegRestart = 0xD0;

// A segment, from its marker on.
struct JpegSegment {
  uint8_t marker = 0;
  std::span<const uint8_t> payload;
  size_t size = 0;
};
// nullopt if `bytes` do not begin with a whole one.
std::optional<JpegSegment> ReadJpegSegment(std::span<const uint8_t> bytes);

// What a scan has of a picture: of some components, the numbers from `first`
// to `last` in the order of kJpegZigzag, without their `low` lowest bits. If
// `high` is not 0 the scans before had those above `high`, and this one has the
// next. Only a progressive picture has any but all at once.
struct JpegPartScan {
  struct Component {
    // Its place in the layout.
    size_t index = 0;
    // How many blocks it has, without those that only fill up MCUs, which a
    // scan of it alone leaves out.
    uint32_t blocks_across = 0;
    uint32_t blocks_down = 0;
    JpegHuffmanCode first_code;
    JpegHuffmanCode other_code;
  };
  std::vector<Component> components;
  uint32_t first = 0;
  uint32_t last = 0;
  uint32_t high = 0;
  uint32_t low = 0;
  // After so many MCUs, a marker follows and all begins anew. 0 for never.
  uint32_t restart_interval = 0;
};

// What the segments so far said.
class JpegHeaders {
 public:
  // False if it is not known, or a scan of what is not there. A code that a
  // scan lacks shows only when it is used.
  bool Take(const JpegSegment &segment);

  bool is_progressive() const { return is_progressive_; }
  // Its quantizers are those that were there last.
  JpegLayout Layout() const;
  // Whether all of them were there.
  bool HasQuantizers() const;
  // That of the last segment, if it began one.
  const JpegPartScan &scan() const { return scan_; }

 private:
  static constexpr size_t kTables = 4;

  bool TakeQuantizers(std::span<const uint8_t> left);
  bool TakeCodes(std::span<const uint8_t> left);
  bool TakeFrame(std::span<const uint8_t> payload);
  bool TakeScan(std::span<const uint8_t> payload);

  struct Component {
    uint8_t id = 0;
    size_t quantizers = 0;
  };

  JpegLayout layout_;
  std::vector<Component> components_;
  uint32_t rows_ = 0;
  uint32_t columns_ = 0;
  uint32_t most_across_ = 1;
  uint32_t most_down_ = 1;
  bool is_progressive_ = false;
  std::array<std::array<uint16_t, kJpegBlock>, kTables> quantizers_ = {};
  std::bitset<kTables> has_quantizers_;
  // Those for the first number of a block, and for the others.
  std::array<std::array<JpegHuffmanCode, kTables>, 2> codes_;
  uint32_t restart_interval_ = 0;
  JpegPartScan scan_;
};

}  // namespace refold

#endif  // REFOLD_JPEG_HEADERS_H_

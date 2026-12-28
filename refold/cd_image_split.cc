// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_image_split.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/cd_runs.h"
#include "refold/cd_sector.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

// The number of runs, the bytes after the sectors, two numbers for each run,
// and the hash.
constexpr uint64_t kMaxRecordBytes = 32 + (2 + 2 * kMostCdImageRuns) * 10;

// How many sectors are read at once.
constexpr size_t kBatch = 32;

constexpr size_t Number(CdStream stream) { return static_cast<size_t>(stream); }

CdSectorKind SectorKindOf(CdRunKind kind) {
  switch (kind) {
    case CdRunKind::kAudio:
    case CdRunKind::kWhole:
      return CdSectorKind::kRaw;
    case CdRunKind::kMode0:
      return CdSectorKind::kMode0;
    case CdRunKind::kMode1:
      return CdSectorKind::kMode1;
    case CdRunKind::kMode2:
      return CdSectorKind::kMode2;
    case CdRunKind::kMode2Form1:
      return CdSectorKind::kMode2Form1;
    case CdRunKind::kMode2Form2:
      return CdSectorKind::kMode2Form2;
    case CdRunKind::kMode2Form2NoEdc:
      return CdSectorKind::kMode2Form2NoEdc;
  }
}

bool HasSync(std::span<const uint8_t> bytes) {
  return bytes.size() >= kCdSync.size() &&
         std::ranges::equal(bytes.first(kCdSync.size()), kCdSync);
}

struct Classified {
  CdRunKind kind = CdRunKind::kWhole;
  uint64_t frame = 0;
};

Classified Classify(CdSector sector) {
  Classified whole = {.kind = CdRunKind::kWhole, .frame = 0};
  if (!HasSync(sector)) return {.kind = CdRunKind::kAudio, .frame = 0};
  std::optional<uint64_t> frame = FrameOf(CdAddressOf(sector));
  if (!frame.has_value()) return whole;
  switch (KindOfCdSector(sector)) {
    case CdSectorKind::kRaw:
      return whole;
    case CdSectorKind::kMode0:
      return {.kind = CdRunKind::kMode0, .frame = *frame};
    case CdSectorKind::kMode1:
      return {.kind = CdRunKind::kMode1, .frame = *frame};
    case CdSectorKind::kMode2:
      return {.kind = CdRunKind::kMode2, .frame = *frame};
    case CdSectorKind::kMode2Form1:
      return {.kind = CdRunKind::kMode2Form1, .frame = *frame};
    case CdSectorKind::kMode2Form2:
      return {.kind = CdRunKind::kMode2Form2, .frame = *frame};
    case CdSectorKind::kMode2Form2NoEdc:
      return {.kind = CdRunKind::kMode2Form2NoEdc, .frame = *frame};
  }
}

// The runs of an image, and where each begins in it and in the streams.
class Layout {
 public:
  struct Begin {
    CdRun run;
    uint64_t sector = 0;
    CdStreamBytes places = {};
  };

  void Add(const CdRun &run) {
    begins_.push_back({.run = run, .sector = sectors_, .places = ends_});
    sectors_ += run.count;
    ends_ = After(ends_, run.kind, run.count);
  }
  void set_trailing(uint64_t bytes) { trailing_ = bytes; }

  uint64_t sectors() const { return sectors_; }
  // The bytes after the last whole sector, which kOther has at its end.
  uint64_t trailing() const { return trailing_; }
  uint64_t image_size() const { return sectors_ * kCdSectorBytes + trailing_; }
  uint64_t stream_size(CdStream stream) const {
    return ends_[Number(stream)] + (stream == CdStream::kOther ? trailing_ : 0);
  }
  const std::vector<Begin> &begins() const { return begins_; }

  // The run of a sector that there is.
  const Begin &AtSector(uint64_t sector) const {
    return *std::prev(
        std::ranges::upper_bound(begins_, sector, {}, &Begin::sector));
  }
  // The run that has the byte `place` of a stream, which is not one of those
  // after the sectors.
  const Begin &AtPlace(CdStream stream, uint64_t place) const {
    return *std::prev(std::ranges::upper_bound(
        begins_, place, {},
        [&](const Begin &begin) { return begin.places[Number(stream)]; }));
  }

 private:
  std::vector<Begin> begins_;
  uint64_t sectors_ = 0;
  CdStreamBytes ends_ = {};
  uint64_t trailing_ = 0;
};

// The record: how many runs there are and how many bytes after the sectors, and
// of each run the numbers of CodeCdRun, the second one only for a kind with a
// frame. Then a hash of all that.
std::string EncodeRecord(const Layout &layout) {
  std::string record;
  AppendShortNumber(record, layout.begins().size());
  AppendShortNumber(record, layout.trailing());
  uint64_t expected = 0;
  for (const Layout::Begin &begin : layout.begins()) {
    CodedCdRun coded = CodeCdRun(begin.run, expected);
    AppendShortNumber(record, coded.count_and_kind);
    if (HasFrame(begin.run.kind)) AppendShortNumber(record, coded.distance);
    expected = ExpectedFrame(expected, begin.run);
  }
  AppendHash(record);
  return record;
}

absl::Status DamagedRecord() {
  return absl::DataLossError("a damaged record of a CD image");
}

absl::StatusOr<Layout> DecodeRecord(std::string_view record) {
  if (!TakeHash(record)) return DamagedRecord();
  Decoder decoder = {.left = record};
  uint64_t count = decoder.ShortNumber();
  uint64_t trailing = decoder.ShortNumber();
  if (!decoder.ok || count > kMostCdImageRuns || trailing >= kCdSectorBytes) {
    return DamagedRecord();
  }
  Layout layout;
  layout.set_trailing(trailing);
  uint64_t expected = 0;
  for (; count != 0; --count) {
    CodedCdRun coded = {.count_and_kind = decoder.ShortNumber(), .distance = 0};
    if (HasFrame(KindOf(coded))) coded.distance = decoder.ShortNumber();
    std::optional<CdRun> run = DecodeCdRun(coded, expected);
    if (!decoder.ok || !run.has_value() ||
        run->count > kMaxCdSectors - layout.sectors()) {
      return DamagedRecord();
    }
    layout.Add(*run);
    expected = ExpectedFrame(expected, *run);
  }
  if (!decoder.left.empty()) return DamagedRecord();
  return layout;
}

// The streams of an image, one after another. They have the layout together, as
// it may have 64 MiB.
class StreamsOfImage : public Bytes {
 public:
  StreamsOfImage(const Bytes &image, Layout layout)
      : image_(image), layout_(std::move(layout)) {}

  uint64_t size_of(CdStream stream) const {
    return layout_.stream_size(stream);
  }
  uint64_t size() const override {
    uint64_t size = 0;
    for (size_t i = 0; i < kCdStreams; ++i) {
      size += size_of(static_cast<CdStream>(i));
    }
    return size;
  }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    for (size_t i = 0; i < kCdStreams && !out.empty(); ++i) {
      auto stream = static_cast<CdStream>(i);
      if (offset >= size_of(stream)) {
        offset -= size_of(stream);
        continue;
      }
      std::span<uint8_t> part = out.first(static_cast<size_t>(
          std::min<uint64_t>(out.size(), size_of(stream) - offset)));
      RETURN_IF_ERROR(ReadStream(stream, offset, part));
      out = out.subspan(part.size());
      offset = 0;
    }
    return absl::OkStatus();
  }

 private:
  absl::Status ReadStream(CdStream stream, uint64_t offset,
                          std::span<uint8_t> out) const {
    std::vector<uint8_t> sectors;
    while (!out.empty()) {
      uint64_t trailing_at =
          size_of(stream) -
          (stream == CdStream::kOther ? layout_.trailing() : 0);
      if (offset >= trailing_at) {
        return image_.ReadAt(
            layout_.sectors() * kCdSectorBytes + (offset - trailing_at), out);
      }
      const Layout::Begin &begin = layout_.AtPlace(stream, offset);
      uint64_t size = BytesOfSector(begin.run.kind)[Number(stream)];
      uint64_t place = offset - begin.places[Number(stream)];
      size_t skip = static_cast<size_t>(place % size);
      // As many sectors as hold what is still asked for.
      size_t count = static_cast<size_t>(
          std::min<uint64_t>({kBatch, begin.run.count - place / size,
                              (skip + out.size() + size - 1) / size}));
      sectors.resize(count * kCdSectorBytes);
      RETURN_IF_ERROR(image_.ReadAt(
          (begin.sector + place / size) * kCdSectorBytes, sectors));
      for (size_t i = 0; i < count; ++i) {
        std::span<const uint8_t> part =
            PartOf(stream, begin.run.kind,
                   CdSector(std::span(sectors).subspan(i * kCdSectorBytes,
                                                       kCdSectorBytes)))
                .subspan(skip);
        part = part.first(std::min(part.size(), out.size()));
        absl::c_copy(part, out.begin());
        out = out.subspan(part.size());
        offset += part.size();
        skip = 0;
      }
    }
    return absl::OkStatus();
  }

  // What the stream has of a sector.
  static std::span<const uint8_t> PartOf(CdStream stream, CdRunKind kind,
                                         CdSector sector) {
    std::span<const uint8_t> payload = CdPayloadOf(SectorKindOf(kind), sector);
    size_t subheader =
        static_cast<size_t>(BytesOfSector(kind)[Number(CdStream::kSubheaders)]);
    return stream == CdStream::kSubheaders ? payload.first(subheader)
                                           : payload.subspan(subheader);
  }

  const Bytes &image_;
  const Layout layout_;
};

class CdImage : public Bytes {
 public:
  // Null for those without a byte.
  using Streams = std::array<const Bytes *absl_nullable, kCdStreams>;
  CdImage(Layout layout, Streams streams)
      : layout_(std::move(layout)), streams_(streams) {}

  uint64_t size() const override { return layout_.image_size(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    std::vector<uint8_t> payloads;
    std::vector<uint8_t> subheaders;
    std::array<uint8_t, kCdSectorBytes> sector;
    while (!out.empty()) {
      uint64_t number = offset / kCdSectorBytes;
      size_t skip = static_cast<size_t>(offset % kCdSectorBytes);
      if (number == layout_.sectors()) {
        uint64_t at =
            layout_.stream_size(CdStream::kOther) - layout_.trailing();
        return streams_[Number(CdStream::kOther)]->ReadAt(at + skip, out);
      }
      const Layout::Begin &begin = layout_.AtSector(number);
      const CdRun &run = begin.run;
      uint64_t in_run = number - begin.sector;
      size_t count = static_cast<size_t>(std::min<uint64_t>(
          {kBatch, run.count - in_run,
           (skip + out.size() + kCdSectorBytes - 1) / kCdSectorBytes}));
      CdStreamBytes sizes = BytesOfSector(run.kind);
      CdStreamBytes places = After(begin.places, run.kind, in_run);

      size_t subheader =
          static_cast<size_t>(sizes[Number(CdStream::kSubheaders)]);
      subheaders.resize(count * subheader);
      if (subheader != 0) {
        RETURN_IF_ERROR(streams_[Number(CdStream::kSubheaders)]->ReadAt(
            places[Number(CdStream::kSubheaders)], subheaders));
      }
      // What the sector has beside it is in one stream, if anywhere.
      size_t rest = 0;
      for (CdStream stream :
           {CdStream::kData, CdStream::kOther, CdStream::kAudio}) {
        if (sizes[Number(stream)] == 0) continue;
        rest = static_cast<size_t>(sizes[Number(stream)]);
        payloads.resize(count * rest);
        RETURN_IF_ERROR(
            streams_[Number(stream)]->ReadAt(places[Number(stream)], payloads));
      }

      for (size_t i = 0; i < count; ++i) {
        std::array<uint8_t, kCdSectorBytes> payload;
        absl::c_copy(std::span(subheaders).subspan(i * subheader, subheader),
                     payload.begin());
        absl::c_copy(
            std::span(payloads).first(count * rest).subspan(i * rest, rest),
            std::span(payload).subspan(subheader).begin());
        CdAddress address = {};
        if (HasFrame(run.kind))
          address = AddressOfFrame(run.frame + in_run + i);
        RETURN_IF_ERROR(RebuildCdSector(
            SectorKindOf(run.kind), address,
            std::span(payload).first(subheader + rest), sector));
        std::span<const uint8_t> part = std::span(sector).subspan(skip);
        part = part.first(std::min(part.size(), out.size()));
        absl::c_copy(part, out.begin());
        out = out.subspan(part.size());
        offset += part.size();
        skip = 0;
      }
    }
    return absl::OkStatus();
  }

 private:
  Layout layout_;
  Streams streams_;
};

class CdImageOpener : public Function {
 public:
  std::string_view name() const override { return "cd-image"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (!parameters.empty() || inputs.empty()) {
      return absl::DataLossError("a damaged recipe for a CD image");
    }
    if (inputs[0]->size() > kMaxRecordBytes) return DamagedRecord();
    std::vector<uint8_t> record(static_cast<size_t>(inputs[0]->size()));
    RETURN_IF_ERROR(inputs[0]->ReadAt(0, record));
    ASSIGN_OR_RETURN(Layout layout,
                     DecodeRecord(std::string(record.begin(), record.end())));
    CdImage::Streams streams{};
    size_t next = 1;
    for (size_t i = 0; i < kCdStreams; ++i) {
      uint64_t size = layout.stream_size(static_cast<CdStream>(i));
      if (size == 0) continue;
      if (next == inputs.size() || inputs[next]->size() != size) {
        return absl::DataLossError("not the streams of this CD image");
      }
      streams[i] = inputs[next++];
    }
    if (next != inputs.size()) {
      return absl::DataLossError("not the streams of this CD image");
    }
    return std::make_unique<CdImage>(std::move(layout), streams);
  }
  // The record is read when it is opened.
  bool keeps_work() const override { return true; }
};

}  // namespace

bool IsRawCdImage(std::span<const uint8_t> front) {
  return front.size() >= kCdSectorBytes && HasSync(front);
}

bool IsPlainCdImage(std::span<const uint8_t> front) {
  if (!IsRawCdImage(front)) return false;
  std::span<const uint8_t> next = front.subspan(kCdSectorBytes);
  return next.size() < kCdSync.size() || HasSync(next);
}

absl::StatusOr<SplitCd> SplitCdImage(const Bytes &image) {
  if (image.size() / kCdSectorBytes > kMaxCdSectors) {
    return absl::InvalidArgumentError("a CD image that is too large");
  }
  SplitCd split;
  split.sectors = image.size() / kCdSectorBytes;
  Layout layout;
  layout.set_trailing(image.size() % kCdSectorBytes);
  CdRun run;
  bool is_after_others = false;
  std::vector<uint8_t> batch(kBatch * kCdSectorBytes);
  for (uint64_t at = 0; at < split.sectors;) {
    auto count =
        static_cast<size_t>(std::min<uint64_t>(kBatch, split.sectors - at));
    std::span<uint8_t> sectors = std::span(batch).first(count * kCdSectorBytes);
    RETURN_IF_ERROR(image.ReadAt(at * kCdSectorBytes, sectors));
    at += count;
    for (; !sectors.empty(); sectors = sectors.subspan(kCdSectorBytes)) {
      Classified next = Classify(sectors.first<kCdSectorBytes>());
      split.audio_sectors += next.kind == CdRunKind::kAudio ? 1 : 0;
      split.whole_sectors += next.kind == CdRunKind::kWhole ? 1 : 0;
      bool is_data =
          BytesOfSector(next.kind)[static_cast<size_t>(CdStream::kData)] != 0;
      split.data_has_gaps |= is_data && is_after_others;
      is_after_others |= !is_data;
      if (run.count != 0) {
        if (run.Step(next.kind, next.frame)) continue;
        layout.Add(run);
        if (layout.begins().size() == kMostCdImageRuns) {
          return absl::InvalidArgumentError(
              "a CD image with too many runs of sectors");
        }
      }
      run = {.kind = next.kind, .count = 1, .frame = next.frame};
    }
  }
  if (run.count != 0) layout.Add(run);
  split.record = EncodeRecord(layout);
  auto all = std::make_unique<StreamsOfImage>(image, std::move(layout));
  uint64_t begin = 0;
  for (size_t i = 0; i < kCdStreams; ++i) {
    uint64_t size = all->size_of(static_cast<CdStream>(i));
    if (size == 0) continue;
    ASSIGN_OR_RETURN(split.streams[i], Slice(*all, begin, size));
    begin += size;
  }
  split.all_streams = std::move(all);
  return split;
}

std::unique_ptr<const Function> CdImageFunction() {
  return std::make_unique<CdImageOpener>();
}

}  // namespace refold

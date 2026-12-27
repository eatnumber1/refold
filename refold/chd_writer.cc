// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The format is what src/lib/util/chd.cpp, chdcodec.cpp and cdrom.cpp of MAME
// 0.283 write. Its numbers are big-endian.
#include "refold/chd_writer.h"

#include <sys/types.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "FLAC/format.h"
#include "FLAC/ordinals.h"
#include "FLAC/stream_encoder.h"
#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/LzmaEnc.h"
#include "refold/byte_source.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/sdk.h"
#include "zlib.h"

namespace refold {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr size_t kHeaderBytes = 124;
constexpr uint32_t kVersion = 5;
constexpr size_t kMetadataHeaderBytes = 16;
// The file's SHA-1 covers this metadata.
constexpr uint8_t kMetadataChecked = 1;
constexpr std::string_view kTrackTag = "CHT2";
constexpr std::string_view kGdTrackTag = "CHGD";
// The codecs of the file, in the order of their numbers in the map.
constexpr std::string_view kCodecs[] = {"cdlz", "cdzl", "cdfl"};
constexpr size_t kCodecSlots = 4;

// How a hunk is stored, in the map: the number of a codec, or one of these.
constexpr uint8_t kStored = 4;
constexpr uint8_t kSameAsHunk = 5;
constexpr size_t kMapHeaderBytes = 16;

// A hunk's sectors without the subchannel data, and that alone.
constexpr size_t kHunkSectorBytes = kChdHunkFrames * kChdSectorBytes;
constexpr size_t kHunkSubchannelBytes = kChdHunkBytes - kHunkSectorBytes;
// The FLAC frames of a hunk, which have no header that would say how long they
// are: MAME halves a hunk's samples until they are at most 2352.
constexpr uint32_t kFlacBlockSamples = 2352;
static_assert(kHunkSectorBytes / 4 % kFlacBlockSamples == 0);

constexpr size_t kEccOffset = 2076;

void AppendNumber(Bytes &bytes, uint64_t value, int size) {
  for (int shift = 8 * (size - 1); shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<uint8_t>(value >> shift));
  }
}

void AppendText(Bytes &bytes, std::string_view text) {
  std::span<const uint8_t> blob = bedrock::BlobOf(text);
  bytes.insert(bytes.end(), blob.begin(), blob.end());
}

// CRC-16 with the polynomial 0x1021 and 0xFFFF to start with.
uint16_t Crc16(std::span<const uint8_t> data) {
  static constexpr std::array<uint16_t, 256> kTable = [] {
    std::array<uint16_t, 256> table{};
    for (uint32_t i = 0; i < table.size(); ++i) {
      uint32_t value = i << 8;
      for (int bit = 0; bit < 8; ++bit) {
        value = value << 1 ^ ((value & 0x8000) != 0 ? 0x1021 : 0);
      }
      table[i] = static_cast<uint16_t>(value);
    }
    return table;
  }();
  uint16_t crc = 0xFFFF;
  for (uint8_t byte : data) {
    crc = static_cast<uint16_t>(crc << 8 ^ kTable[crc >> 8 ^ byte]);
  }
  return crc;
}

class BitWriter {
 public:
  void Write(uint64_t value, int bits) {
    for (int bit = bits - 1; bit >= 0; --bit) {
      if (used_ % 8 == 0) bytes_.push_back(0);
      bytes_.back() |=
          static_cast<uint8_t>((value >> bit & 1) << (7 - used_ % 8));
      ++used_;
    }
  }
  const Bytes &bytes() const { return bytes_; }

 private:
  Bytes bytes_;
  size_t used_ = 0;
};

absl::StatusOr<Bytes> Deflate(std::span<const uint8_t> data) {
  z_stream stream{};
  // Without zlib's header.
  if (deflateInit2(&stream, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS,
                   MAX_MEM_LEVEL, Z_DEFAULT_STRATEGY) != Z_OK) {
    return absl::ResourceExhaustedError("no memory for zlib");
  }
  Bytes packed(deflateBound(&stream, static_cast<uLong>(data.size())));
  // zlib does not write to its input, but does not say so in the type.
  stream.next_in = const_cast<Bytef *>(data.data());
  stream.avail_in = static_cast<uInt>(data.size());
  stream.next_out = packed.data();
  stream.avail_out = static_cast<uInt>(packed.size());
  int result = deflate(&stream, Z_FINISH);
  packed.resize(stream.total_out);
  deflateEnd(&stream);
  if (result != Z_STREAM_END) {
    return absl::InternalError(absl::StrCat("zlib: deflate gave ", result));
  }
  return packed;
}

// A hunk taken apart into its sectors and its subchannel data.
struct Planes {
  std::array<uint8_t, kHunkSectorBytes> sectors;
  std::array<uint8_t, kHunkSubchannelBytes> subchannel;
};

Planes PlanesOf(std::span<const uint8_t, kChdHunkBytes> hunk) {
  Planes planes;
  for (size_t i = 0; i < kChdHunkFrames; ++i) {
    std::span<const uint8_t> frame =
        hunk.subspan(i * kChdFrameBytes, kChdFrameBytes);
    absl::c_copy(frame.first(kChdSectorBytes),
                 &planes.sectors[i * kChdSectorBytes]);
    std::span<const uint8_t> subchannel = frame.subspan(kChdSectorBytes);
    absl::c_copy(subchannel, &planes.subchannel[i * subchannel.size()]);
  }
  return planes;
}

// Whether the decoder makes the same sync and ECC again. It makes them for any
// sector with its bit set, but only these two kinds have an ECC.
bool HasRightEcc(CdSector sector) {
  CdSectorCheck check = CheckCdSector(sector);
  return check.ecc_ok && (check.claimed == CdSectorKind::kMode1 ||
                          check.claimed == CdSectorKind::kMode2Form1);
}

// Takes the sync and the ECC that the decoder makes again out of the sectors,
// and returns a bit for each such sector.
uint8_t TakeOutEcc(Planes &planes) {
  uint8_t taken = 0;
  for (size_t i = 0; i < kChdHunkFrames; ++i) {
    std::span<uint8_t, kChdSectorBytes> sector =
        std::span(planes.sectors)
            .subspan(i * kChdSectorBytes)
            .first<kChdSectorBytes>();
    if (!HasRightEcc(sector)) continue;
    taken |= static_cast<uint8_t>(1U << i);
    absl::c_fill(sector.first<kCdSync.size()>(), uint8_t{0});
    absl::c_fill(sector.subspan<kEccOffset>(), uint8_t{0});
  }
  return taken;
}

// cdlz and cdzl: the bits of TakeOutEcc, the length of the compressed sectors,
// those, and the subchannel data with deflate.
Bytes DataHunk(uint8_t taken, std::span<const uint8_t> sectors,
               std::span<const uint8_t> subchannel) {
  Bytes packed = {taken};
  AppendNumber(packed, sectors.size(), 2);
  packed.insert(packed.end(), sectors.begin(), sectors.end());
  packed.insert(packed.end(), subchannel.begin(), subchannel.end());
  return packed;
}

absl::StatusOr<Bytes> Lzma(std::span<const uint8_t> data) {
  CLzmaEncProps props;
  LzmaEncProps_Init(&props);
  props.level = 9;
  // The decoder is not told these: it takes the defaults, and a dictionary no
  // shorter than a hunk.
  props.lc = 3;
  props.lp = 0;
  props.pb = 2;
  props.dictSize = static_cast<UInt32>(data.size());
  props.numThreads = 1;
  // Room for data that LZMA makes longer, as its own programs leave.
  Bytes packed(data.size() + data.size() / 3 + 128);
  size_t size = packed.size();
  std::array<Byte, LZMA_PROPS_SIZE> written;
  size_t written_size = written.size();
  SRes result =
      LzmaEncode(packed.data(), &size, data.data(), data.size(), &props,
                 written.data(), &written_size, /*writeEndMark=*/0,
                 /*progress=*/nullptr, SdkAllocator(), SdkAllocator());
  RETURN_IF_ERROR(SdkStatus(result, "compress a hunk"));
  packed.resize(size);
  return packed;
}

// cdfl: FLAC frames without a header, and the subchannel data with deflate.
class FlacCodec {
 public:
  absl::StatusOr<Bytes> Compress(const Planes &planes,
                                 std::span<const uint8_t> subchannel) {
    // Not kept for the next hunk: libFLAC 1.5.0 allocates its buffer for a
    // frame again for each stream, and frees only the last one.
    std::unique_ptr<FLAC__StreamEncoder, Delete> encoder(
        FLAC__stream_encoder_new());
    if (encoder == nullptr) {
      return absl::ResourceExhaustedError("no memory for a FLAC encoder");
    }
    FLAC__stream_encoder_set_channels(encoder.get(), 2);
    FLAC__stream_encoder_set_bits_per_sample(encoder.get(), 16);
    FLAC__stream_encoder_set_sample_rate(encoder.get(), 44100);
    FLAC__stream_encoder_set_compression_level(encoder.get(), 8);
    FLAC__stream_encoder_set_streamable_subset(encoder.get(), false);
    // The most that a decoder takes, and more windows than level 8 tries. A
    // full search of the models costs ten times as much for less than 1%.
    FLAC__stream_encoder_set_max_lpc_order(encoder.get(), FLAC__MAX_LPC_ORDER);
    FLAC__stream_encoder_set_apodization(encoder.get(), "subdivide_tukey(5)");
    FLAC__stream_encoder_set_blocksize(encoder.get(), kFlacBlockSamples);

    std::array<FLAC__int32, kHunkSectorBytes / 2> samples;
    for (size_t i = 0; i < samples.size(); ++i) {
      samples[i] = static_cast<int16_t>(unsigned{planes.sectors[2 * i]} << 8 |
                                        planes.sectors[2 * i + 1]);
    }
    Bytes packed;
    FLAC__StreamEncoderInitStatus init = FLAC__stream_encoder_init_stream(
        encoder.get(), AppendFrame, /*seek_callback=*/nullptr,
        /*tell_callback=*/nullptr, /*metadata_callback=*/nullptr, &packed);
    if (init != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
      return absl::InternalError(
          absl::StrCat("libFLAC: cannot start an encoder, status ", init));
    }
    bool is_encoded = FLAC__stream_encoder_process_interleaved(
        encoder.get(), samples.data(), samples.size() / 2);
    if (!FLAC__stream_encoder_finish(encoder.get()) || !is_encoded) {
      return absl::InternalError("libFLAC: cannot encode a hunk");
    }
    packed.insert(packed.end(), subchannel.begin(), subchannel.end());
    return packed;
  }

 private:
  struct Delete {
    void operator()(FLAC__StreamEncoder *absl_nonnull encoder) const {
      FLAC__stream_encoder_delete(encoder);
    }
  };

  static FLAC__StreamEncoderWriteStatus AppendFrame(
      const FLAC__StreamEncoder * /*encoder*/, const FLAC__byte buffer[],
      size_t bytes, uint32_t samples, uint32_t /*frame*/, void *client) {
    // The header has no samples.
    if (samples != 0) {
      std::span<const uint8_t> frame = bedrock::SpanOf(buffer, bytes);
      Bytes &packed = *static_cast<Bytes *>(client);
      packed.insert(packed.end(), frame.begin(), frame.end());
    }
    return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
  }
};

struct MapEntry {
  uint8_t kind = 0;
  uint32_t size = 0;
  // In the file; for kSameAsHunk, the number of the hunk.
  uint64_t offset = 0;
  uint16_t crc = 0;
};

class Writer {
 public:
  explicit Writer(const bedrock::FileDescriptor &out) : out_(out) {}

  absl::Status AddTracks(std::span<const ChdTrack> tracks) {
    if (tracks[0].gd_padding.has_value()) tag_ = kGdTrackTag;
    Bytes metadata;
    std::vector<Sha1Digest> digests;
    for (size_t i = 0; i < tracks.size(); ++i) {
      if (tracks[i].gd_padding.has_value() !=
          tracks[0].gd_padding.has_value()) {
        return absl::InvalidArgumentError(
            "the tracks are partly those of a GD-ROM");
      }
      ASSIGN_OR_RETURN(std::string text,
                       FormatChdTrack(static_cast<uint32_t>(i + 1), tracks[i]));
      // With the zero that ends it.
      text.push_back('\0');
      uint64_t next =
          i + 1 == tracks.size()
              ? 0
              : end_ + metadata.size() + kMetadataHeaderBytes + text.size();
      AppendText(metadata, tag_);
      AppendNumber(metadata, kMetadataChecked, 1);
      AppendNumber(metadata, text.size(), 3);
      AppendNumber(metadata, next, 8);
      AppendText(metadata, text);
      digests.push_back(Sha1Of(bedrock::BlobOf(text)));
    }
    absl::c_sort(digests);
    metadata_digests_ = std::move(digests);
    return Append(metadata);
  }

  absl::Status AddHunk(std::span<const uint8_t, kChdHunkBytes> hunk) {
    auto [place, is_new] =
        hunks_.try_emplace(Sha256Of(hunk), static_cast<uint32_t>(map_.size()));
    if (!is_new) {
      map_.push_back({.kind = kSameAsHunk, .offset = place->second});
      return absl::OkStatus();
    }

    Planes planes = PlanesOf(hunk);
    ASSIGN_OR_RETURN(Bytes subchannel, Deflate(planes.subchannel));
    std::array<Bytes, std::size(kCodecs)> packed;
    ASSIGN_OR_RETURN(packed[2], flac_.Compress(planes, subchannel));
    uint8_t taken = TakeOutEcc(planes);
    ASSIGN_OR_RETURN(Bytes lzma, Lzma(planes.sectors));
    packed[0] = DataHunk(taken, lzma, subchannel);
    ASSIGN_OR_RETURN(Bytes deflated, Deflate(planes.sectors));
    packed[1] = DataHunk(taken, deflated, subchannel);
    size_t best = static_cast<size_t>(
        absl::c_min_element(packed,
                            [](const Bytes &a, const Bytes &b) {
                              return a.size() < b.size();
                            }) -
        packed.begin());
    bool is_smaller = packed[best].size() < hunk.size();
    std::span<const uint8_t> data = hunk;
    if (is_smaller) data = packed[best];
    map_.push_back({.kind = is_smaller ? static_cast<uint8_t>(best) : kStored,
                    .size = static_cast<uint32_t>(data.size()),
                    .offset = end_,
                    .crc = Crc16(hunk)});
    return Append(data);
  }

  // `raw` is the SHA-1 of the frames, which are `bytes` long.
  absl::StatusOr<uint64_t> Finish(const Sha1Digest &raw, uint64_t bytes) {
    uint64_t map_offset = end_;
    RETURN_IF_ERROR(Append(PackedMap()));

    Sha1 whole;
    whole.Update(raw);
    for (const Sha1Digest &digest : metadata_digests_) {
      whole.Update(bedrock::BlobOf(tag_));
      whole.Update(digest);
    }
    Bytes header;
    AppendText(header, "MComprHD");
    AppendNumber(header, kHeaderBytes, 4);
    AppendNumber(header, kVersion, 4);
    for (std::string_view codec : kCodecs) AppendText(header, codec);
    AppendNumber(header, 0, 4 * (kCodecSlots - std::size(kCodecs)));
    AppendNumber(header, bytes, 8);
    AppendNumber(header, map_offset, 8);
    AppendNumber(header, kHeaderBytes, 8);
    AppendNumber(header, kChdHunkBytes, 4);
    AppendNumber(header, kChdFrameBytes, 4);
    header.insert(header.end(), raw.begin(), raw.end());
    Sha1Digest all = whole.Finish();
    header.insert(header.end(), all.begin(), all.end());
    // No parent.
    header.resize(kHeaderBytes);
    RETURN_IF_ERROR(WriteAt(0, header));
    return end_;
  }

 private:
  absl::Status WriteAt(uint64_t offset, std::span<const uint8_t> data) {
    while (!data.empty()) {
      ASSIGN_OR_RETURN(size_t count,
                       bedrock::syscalls::pwrite(out_, data.data(), data.size(),
                                                 static_cast<off_t>(offset)));
      offset += count;
      data = data.subspan(count);
    }
    return absl::OkStatus();
  }

  absl::Status Append(std::span<const uint8_t> data) {
    RETURN_IF_ERROR(WriteAt(end_, data));
    end_ += data.size();
    return absl::OkStatus();
  }

  Bytes PackedMap() const {
    uint32_t longest = 0;
    uint64_t furthest = 0;
    uint64_t first_offset = 0;
    Bytes plain;
    for (const MapEntry &entry : map_) {
      if (entry.kind == kSameAsHunk) {
        furthest = std::max(furthest, entry.offset);
      } else {
        longest = std::max(longest, entry.size);
        if (first_offset == 0) first_offset = entry.offset;
      }
      AppendNumber(plain, entry.kind, 1);
      AppendNumber(plain, entry.size, 3);
      AppendNumber(plain, entry.offset, 6);
      AppendNumber(plain, entry.crc, 2);
    }
    int size_bits = std::bit_width(longest);
    int hunk_bits = std::bit_width(furthest);

    BitWriter bits;
    // The lengths of the Huffman codes of the 16 kinds. With 4 bits for each,
    // the code of a kind is its number.
    for (int kind = 0; kind < 16; ++kind) bits.Write(4, 4);
    for (const MapEntry &entry : map_) bits.Write(entry.kind, 4);
    for (const MapEntry &entry : map_) {
      if (entry.kind == kSameAsHunk) {
        bits.Write(entry.offset, hunk_bits);
        continue;
      }
      if (entry.kind != kStored) bits.Write(entry.size, size_bits);
      bits.Write(entry.crc, 16);
    }

    Bytes map;
    AppendNumber(map, bits.bytes().size(), 4);
    AppendNumber(map, first_offset, 6);
    AppendNumber(map, Crc16(plain), 2);
    AppendNumber(map, static_cast<uint64_t>(size_bits), 1);
    AppendNumber(map, static_cast<uint64_t>(hunk_bits), 1);
    // No references to a parent, and a byte that is not used.
    map.resize(kMapHeaderBytes);
    map.insert(map.end(), bits.bytes().begin(), bits.bytes().end());
    return map;
  }

  const bedrock::FileDescriptor &out_;
  uint64_t end_ = kHeaderBytes;
  // Of each track.
  std::string_view tag_ = kTrackTag;
  std::vector<Sha1Digest> metadata_digests_;
  std::vector<MapEntry> map_;
  // The first hunk with each content. Not by SHA-1, as MAME does: hunks that
  // differ can be made to have the same.
  absl::flat_hash_map<Sha256Digest, uint32_t> hunks_;
  FlacCodec flac_;
};

// The frames of the whole CHD, collected into hunks.
class Frames {
 public:
  explicit Frames(Writer &writer) : writer_(writer) {}

  // The next frame. `sector` has at most kChdSectorBytes, and `subchannel` all
  // or none of its bytes.
  absl::Status Add(std::span<const uint8_t> sector,
                   std::span<const uint8_t> subchannel) {
    std::span<uint8_t> frame =
        std::span(hunk_).subspan(used_ * kChdFrameBytes, kChdFrameBytes);
    absl::c_fill(frame, uint8_t{0});
    absl::c_copy(sector, frame.begin());
    absl::c_copy(subchannel, frame.subspan(kChdSectorBytes).begin());
    sha1_.Update(frame);
    ++count_;
    if (++used_ < kChdHunkFrames) return absl::OkStatus();
    used_ = 0;
    return writer_.AddHunk(hunk_);
  }

  absl::StatusOr<uint64_t> Finish() {
    uint64_t bytes = count_ * kChdFrameBytes;
    // The SHA-1 does not cover what fills up the last hunk.
    Sha1Digest raw = sha1_.Finish();
    if (used_ != 0) {
      absl::c_fill(std::span(hunk_).subspan(used_ * kChdFrameBytes),
                   uint8_t{0});
      RETURN_IF_ERROR(writer_.AddHunk(hunk_));
    }
    return writer_.Finish(raw, bytes);
  }

 private:
  Writer &writer_;
  std::array<uint8_t, kChdHunkBytes> hunk_{};
  size_t used_ = 0;
  uint64_t count_ = 0;
  Sha1 sha1_;
};

// Fills `out` from `source`, which must not end before.
absl::Status ReadNext(ByteSource &source, std::span<uint8_t> out) {
  ASSIGN_OR_RETURN(size_t count, ReadUpTo(source, out));
  if (count == out.size()) return absl::OkStatus();
  return absl::InvalidArgumentError("the image is shorter than its tracks");
}

absl::Status CheckEnd(ByteSource &source) {
  std::array<uint8_t, 1> more;
  ASSIGN_OR_RETURN(size_t left, source.Read(more));
  if (left == 0) return absl::OkStatus();
  return absl::InvalidArgumentError("the image is longer than its tracks");
}

absl::Status AddTrack(const ChdTrack &track, ByteSource &image,
                      ByteSource *absl_nullable subchannel, Frames &frames) {
  std::array<uint8_t, kChdSectorBytes> buffer;
  std::span<uint8_t> sector = std::span(buffer).first(track.sector_bytes);
  std::array<uint8_t, kChdSubchannelBytes> subchannel_buffer;
  std::span<uint8_t> channels = subchannel_buffer;
  if (track.subchannel == ChdTrack::Subchannel::kNone) channels = {};
  for (uint64_t i = 0; i < track.sectors; ++i) {
    RETURN_IF_ERROR(ReadNext(image, sector));
    if (track.type == CdSheet::TrackType::kAudio) {
      for (size_t j = 0; j < sector.size(); j += 2) {
        std::swap(sector[j], sector[j + 1]);
      }
    }
    if (!channels.empty()) RETURN_IF_ERROR(ReadNext(*subchannel, channels));
    RETURN_IF_ERROR(frames.Add(sector, channels));
  }
  for (uint64_t i = track.sectors; i < track.padded_frames(); ++i) {
    RETURN_IF_ERROR(frames.Add({}, {}));
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<uint64_t> WriteChd(std::span<const ChdTrack> tracks,
                                  ByteSource &image,
                                  ByteSource *absl_nullable subchannel,
                                  const bedrock::FileDescriptor &out) {
  if (tracks.empty() || tracks.size() > kChdMaxTracks) {
    return absl::InvalidArgumentError("a CD has from 1 to 99 tracks");
  }
  uint64_t total = 0;
  bool has_subchannel = false;
  for (const ChdTrack &track : tracks) {
    total += track.padded_frames();
    if (track.subchannel != ChdTrack::Subchannel::kNone) has_subchannel = true;
  }
  if (total > kChdMaxFrames) {
    return absl::InvalidArgumentError("the image is far longer than a CD");
  }
  if (has_subchannel != (subchannel != nullptr)) {
    return absl::InvalidArgumentError(
        "subchannel data without a track that has it, or a track without its");
  }
  Writer writer(out);
  RETURN_IF_ERROR(writer.AddTracks(tracks));
  Frames frames(writer);
  for (const ChdTrack &track : tracks) {
    RETURN_IF_ERROR(AddTrack(track, image, subchannel, frames));
  }
  RETURN_IF_ERROR(CheckEnd(image));
  if (subchannel != nullptr) RETURN_IF_ERROR(CheckEnd(*subchannel));
  return frames.Finish();
}

}  // namespace refold

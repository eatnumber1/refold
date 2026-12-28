// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/transport_pack.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/choice_coder.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/file_bytes.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

constexpr size_t kPacket = 188;
constexpr size_t kTimeBytes = 4;
constexpr size_t kLongest = kTimeBytes + kPacket;
constexpr uint8_t kSync = 0x47;
constexpr uint32_t kStreams = 1U << 13;
// The part of a PES header that each has, up to how much more there is.
constexpr size_t kPesHeader = 9;
// How much of a file is looked at to find its video.
constexpr uint64_t kMostLook = uint64_t{8} << 20;
// How many packets have to follow each other to be believed.
constexpr size_t kFewestPackets = 8;
// The most that the chunks keep in memory after they were made.
constexpr uint64_t kMostKept = uint64_t{32} << 20;
constexpr uint32_t kTableBits = 16;
// A chunk is made in memory, so one that says to be longer is damaged.
constexpr size_t kMostChunk = size_t{1} << 26;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of a transport stream");
}

// What the packets of a file have in common.
struct Shape {
  // Before each packet.
  size_t time_bytes = 0;
  uint32_t video_stream = 0;

  size_t packet_bytes() const { return time_bytes + kPacket; }
};

// One packet. Its header is all that is in the record: the time, the header of
// the packet with its adaptation field, and in the video the header of a PES
// packet that begins with it.
struct Packet {
  std::array<uint8_t, kLongest> bytes = {};
  size_t header_bytes = 0;
  bool has_pes = false;
  // Whether each byte behind the header is 0xFF. Then no part has them.
  bool is_filled = false;
};

uint32_t StreamOf(std::span<const uint8_t> packet) {
  return static_cast<uint32_t>((packet[1] & 0x1F) << 8 | packet[2]);
}
bool HasPayload(std::span<const uint8_t> packet) {
  return (packet[3] & 0x10) != 0;
}
bool HasAdaptation(std::span<const uint8_t> packet) {
  return (packet[3] & 0x20) != 0;
}
bool BeginsUnit(std::span<const uint8_t> packet) {
  return (packet[1] & 0x40) != 0;
}

// Codes the headers, one packet after another. One class writes and reads, as
// ChoiceCoder does: each method returns what was given to the one that wrote.
class HeaderCoder {
 public:
  explicit HeaderCoder(const Shape &shape)
      : shape_(shape), coder_(kTableBits) {}
  HeaderCoder(const Shape &shape, std::span<const uint8_t> record)
      : shape_(shape), coder_(kTableBits, record) {}

  std::vector<uint8_t> Finish() { return coder_.Finish(); }

  // Whether a packet comes next, and no other bytes.
  bool IsPacket(bool value) { return Bit(value, kIsPacket, 0); }
  // How many other bytes.
  uint32_t Others(uint32_t value) { return coder_.Number(value, kOthers, 0); }

  // False if there is no such packet, which only a damaged record says.
  bool Code(Packet &packet) {
    size_t begin = shape_.time_bytes;
    if (begin != 0) Time(std::span(packet.bytes).first<kTimeBytes>());
    std::span<uint8_t> bytes = std::span(packet.bytes).subspan(begin, kPacket);
    bytes[0] = kSync;
    uint32_t stream = Stream(StreamOf(bytes));
    Known &known = known_[stream];
    // The highest three bits are flags.
    uint8_t flags = CodeByte(bytes[1] & 0xE0, kFlags, {stream, known.flags});
    bytes[1] = static_cast<uint8_t>((flags & 0xE0) | stream >> 8);
    bytes[2] = static_cast<uint8_t>(stream);
    // Whether it is encrypted and what it has, and then a count, which goes on
    // with each packet that has a payload.
    uint8_t has =
        CodeByte(bytes[3] & 0xF0, kHas, {stream * 256 + flags, known.has});
    uint32_t next = known.count + ((has & 0x10) != 0 ? 1U : 0U);
    uint8_t ahead = CodeByte(static_cast<uint8_t>(bytes[3] - next) & 0x0F,
                             kCount, {known.has});
    known.flags = flags;
    known.has = has;
    known.count = (ahead + next) & 0x0F;
    bytes[3] = static_cast<uint8_t>((has & 0xF0) | known.count);
    size_t size = 4;
    if (HasAdaptation(bytes)) {
      size_t length = CodeByte(bytes[4], kLength,
                               {stream * 256 + known.adaptation_length, flags});
      bytes[4] = static_cast<uint8_t>(length);
      size = 5 + length;
      if (size > kPacket) return false;
      known.adaptation_length = bytes[4];
      CodeBytes(bytes.subspan(5, length), known.adaptation, kAdaptation);
    }
    if (IsVideo(bytes) && BeginsUnit(bytes)) {
      packet.has_pes = Bit(packet.has_pes, kHasPes, 0);
      if (packet.has_pes) {
        std::span<uint8_t> pes = bytes.subspan(size);
        if (pes.size() < kPesHeader) return false;
        CodeBytes(pes.first(kPesHeader), known.pes, kPes);
        size_t length = kPesHeader + pes[kPesHeader - 1];
        if (length > pes.size()) return false;
        CodeBytes(pes.subspan(kPesHeader, length - kPesHeader),
                  std::span(known.pes).subspan(kPesHeader), kPes);
        size += length;
      }
    }
    packet.is_filled = Bit(packet.is_filled, kIsFilled, stream);
    packet.header_bytes = begin + size;
    return true;
  }

  bool IsVideo(std::span<const uint8_t> packet) const {
    return StreamOf(packet) == shape_.video_stream && HasPayload(packet);
  }

 private:
  enum Kind : uint32_t {
    kIsPacket,
    // Each number takes two.
    kOthers,
    kMayCopy = kOthers + 2,
    kTimeSame,
    kTimeSign,
    kTimeSize,
    kStream = kTimeSize + 2,
    kFlags,
    kHas,
    kCount,
    kLength,
    kAdaptation,
    kHasPes,
    kPes,
    kIsFilled,
    kEndOfKinds,
  };
  static_assert(kEndOfKinds <= ChoiceCoder::kKinds);

  // What the last packet of a stream had.
  struct Known {
    uint8_t flags = 0;
    uint8_t has = 0;
    uint32_t count = 0;
    uint8_t adaptation_length = 0;
    // The adaptation field, and the header of a PES packet.
    std::array<uint8_t, kPacket> adaptation = {};
    std::array<uint8_t, kPacket> pes = {};
  };

  bool Bit(bool value, uint32_t kind, uint32_t context) {
    return coder_.Bit(value, kind, std::span(&context, 1));
  }

  uint8_t CodeByte(uint32_t value, uint32_t kind,
                   std::initializer_list<uint32_t> contexts) {
    std::array<uint32_t, ChoiceCoder::kMostContexts> all;
    uint32_t node = 1;
    for (uint32_t i = 8; i > 0; --i) {
      size_t count = 0;
      for (uint32_t context : contexts) all[count++] = context * 256 + node;
      bool bit = coder_.Bit((value >> (i - 1) & 1) != 0, kind,
                            std::span(all).first(count));
      node = node * 2 + (bit ? 1 : 0);
    }
    return static_cast<uint8_t>(node);
  }

  // Bytes of which most are as they were `before`, which has at least as many.
  void CodeBytes(std::span<uint8_t> bytes, std::span<uint8_t> before,
                 uint32_t kind) {
    uint32_t last = 0;
    for (size_t i = 0; i < bytes.size(); ++i) {
      uint32_t place = static_cast<uint32_t>(i) * 256;
      bytes[i] =
          CodeByte(bytes[i], kind, {place + before[i], place + last, place});
      last = bytes[i];
      before[i] = bytes[i];
    }
  }

  uint32_t Stream(uint32_t value) {
    // Which come after the last two, or after so many of the last one.
    uint32_t after_last = last_streams_[0] << 14;
    uint32_t after_both = after_last ^ last_streams_[1] * 0x9E3779B1U;
    uint32_t after_run = after_last ^ (std::min(run_, 255U) + 1) * 0x85EBCA6BU;
    uint32_t node = 1;
    for (uint32_t i = 13; i > 0; --i) {
      std::array<uint32_t, 3> contexts = {after_last + node, after_both + node,
                                          after_run + node};
      bool bit = coder_.Bit((value >> (i - 1) & 1) != 0, kStream, contexts);
      node = node * 2 + (bit ? 1 : 0);
    }
    uint32_t stream = node - kStreams;
    if (stream == last_streams_[0]) {
      ++run_;
    } else {
      last_streams_ = {stream, last_streams_[0]};
      run_ = 0;
    }
    return stream;
  }

  // The time is of 30 bits, and goes on by much the same from packet to packet.
  // Two bits before it say whether the packet may be copied.
  void Time(std::span<uint8_t, kTimeBytes> bytes) {
    constexpr uint32_t kTimes = 1U << 30;
    uint32_t value = 0;
    for (uint8_t byte : bytes) value = value << 8 | byte;
    may_copy_ = CodeByte(value / kTimes, kMayCopy, {may_copy_});
    // How much more it goes on than it did before, from -kTimes / 2 on.
    uint32_t more = (value - time_ - step_) % kTimes;
    if (!TimeBit(more == 0, kTimeSame)) {
      bool is_less = TimeBit(more >= kTimes / 2, kTimeSign);
      // One is less than 0 and the other is 0 or more, so each has a 0.
      uint32_t size = coder_.Number(is_less ? kTimes - 1 - more : more,
                                    kTimeSize, last_sizes_ & 0xFF);
      more = is_less ? kTimes - 1 - size : size;
      last_sizes_ = last_sizes_ << 8 | (is_less ? 0x80U : 0x40U) |
                    static_cast<uint32_t>(std::bit_width(size));
    } else {
      more = 0;
      last_sizes_ <<= 8;
    }
    step_ = (step_ + more) % kTimes;
    time_ = (time_ + step_) % kTimes;
    value = may_copy_ * kTimes | time_;
    for (size_t i = 0; i < kTimeBytes; ++i) {
      bytes[i] = static_cast<uint8_t>(value >> (8 * (3 - i)));
    }
  }
  bool TimeBit(bool value, uint32_t kind) {
    // How the last 1, 4 and 8 went on.
    std::array<uint32_t, 3> contexts = {
        static_cast<uint32_t>(last_sizes_ & 0xFF),
        static_cast<uint32_t>(last_sizes_),
        static_cast<uint32_t>(last_sizes_ ^ (last_sizes_ >> 32) * 0x9E3779B1U)};
    return coder_.Bit(value, kind, contexts);
  }

  const Shape shape_;
  ChoiceCoder coder_;
  absl::flat_hash_map<uint32_t, Known> known_;
  // The last stream and the one before it, and for how many packets it is.
  std::array<uint32_t, 2> last_streams_ = {};
  uint32_t run_ = 0;
  uint32_t may_copy_ = 0;
  uint32_t time_ = 0;
  uint32_t step_ = 0;
  // Of how the time went on, one byte for each of the last 8 packets.
  uint64_t last_sizes_ = 0;
};

// The packet that `bytes` are. nullopt if they are none.
std::optional<Packet> ReadPacket(const Shape &shape,
                                 std::span<const uint8_t> bytes) {
  std::span<const uint8_t> packet = bytes.subspan(shape.time_bytes);
  if (packet[0] != kSync) return std::nullopt;
  size_t size = 4;
  if (HasAdaptation(packet)) size += 1 + packet[4];
  if (size > kPacket) return std::nullopt;
  Packet read;
  std::ranges::copy(bytes, read.bytes.begin());
  std::span<const uint8_t> payload = packet.subspan(size);
  if (StreamOf(packet) == shape.video_stream && HasPayload(packet) &&
      BeginsUnit(packet) && payload.size() >= kPesHeader && payload[0] == 0 &&
      payload[1] == 0 && payload[2] == 1 &&
      kPesHeader + payload[kPesHeader - 1] <= payload.size()) {
    read.has_pes = true;
    size += kPesHeader + payload[kPesHeader - 1];
  }
  read.header_bytes = shape.time_bytes + size;
  read.is_filled = absl::c_all_of(packet.subspan(size),
                                  [](uint8_t byte) { return byte == 0xFF; });
  return read;
}

// Whether there are packets from the start of `bytes` to their end, or for some
// while.
bool HasPackets(size_t time_bytes, std::span<const uint8_t> bytes) {
  size_t size = time_bytes + kPacket;
  size_t count = std::min(bytes.size() / size, kFewestPackets);
  for (size_t i = 0; i < count; ++i) {
    if (bytes[i * size + time_bytes] != kSync) return false;
  }
  return count != 0;
}

absl::StatusOr<std::vector<uint8_t>> ReadPart(const Bytes &file,
                                              uint64_t offset, uint64_t most) {
  std::vector<uint8_t> bytes(std::min(file.size() - offset, most));
  RETURN_IF_ERROR(file.ReadAt(offset, bytes));
  return bytes;
}

absl::StatusOr<std::optional<size_t>> TimeBytesOf(const Bytes &file) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> begin,
                   ReadPart(file, 0, kFewestPackets * kLongest));
  if (begin.size() < kFewestPackets * kLongest) return std::nullopt;
  for (size_t time_bytes : {size_t{0}, kTimeBytes}) {
    if (HasPackets(time_bytes, begin)) return time_bytes;
  }
  return std::nullopt;
}

// The stream with the most bytes, of those that say to be video. 0xE0 to 0xEF
// are video. 0xFD is what came later, such as VC-1, but also sound, so it
// counts only where there are none of the others.
absl::StatusOr<std::optional<uint32_t>> VideoOf(const Bytes &file,
                                                size_t time_bytes) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> begin, ReadPart(file, 0, kMostLook));
  // No stream has this number, so no packet is of the video.
  Shape shape = {.time_bytes = time_bytes, .video_stream = kStreams};
  struct Found {
    bool is_surely_video = false;
    uint64_t size = 0;
  };
  absl::btree_map<uint32_t, Found> all;
  std::span<const uint8_t> left = begin;
  for (; left.size() >= shape.packet_bytes();
       left = left.subspan(shape.packet_bytes())) {
    std::span<const uint8_t> bytes = left.first(shape.packet_bytes());
    std::optional<Packet> packet = ReadPacket(shape, bytes);
    if (!packet.has_value()) continue;
    std::span<const uint8_t> payload = bytes.subspan(packet->header_bytes);
    bytes = bytes.subspan(time_bytes);
    uint32_t stream = StreamOf(bytes);
    if (BeginsUnit(bytes) && payload.size() >= kPesHeader && payload[0] == 0 &&
        payload[1] == 0 && payload[2] == 1) {
      bool is_surely_video = (payload[3] & 0xF0) == 0xE0;
      if (is_surely_video || payload[3] == 0xFD) {
        all.try_emplace(stream, Found{.is_surely_video = is_surely_video});
      }
    }
    auto found = all.find(stream);
    if (found != all.end()) found->second.size += payload.size();
  }
  if (all.empty()) return std::nullopt;
  return absl::c_max_element(
             all,
             [](const auto &a, const auto &b) {
               return std::pair(a.second.is_surely_video, a.second.size) <
                      std::pair(b.second.is_surely_video, b.second.size);
             })
      ->first;
}

// One of the parts, as it is written.
class Part {
 public:
  explicit Part(const bedrock::FileDescriptor &file) : file_(file) {}

  void Add(std::span<const uint8_t> bytes) {
    waiting_.insert(waiting_.end(), bytes.begin(), bytes.end());
  }
  size_t waiting() const { return waiting_.size(); }
  uint64_t written() const { return written_; }
  absl::Status Write() {
    RETURN_IF_ERROR(WriteBytes(file_, written_, waiting_));
    written_ += waiting_.size();
    waiting_.clear();
    return absl::OkStatus();
  }

 private:
  const bedrock::FileDescriptor &file_;
  std::vector<uint8_t> waiting_;
  uint64_t written_ = 0;
};

// Takes the first bytes of `left` that are no packet, up to the next one.
size_t OthersIn(const Shape &shape, std::span<const uint8_t> left) {
  for (size_t i = 1; i + shape.packet_bytes() <= left.size(); ++i) {
    if (HasPackets(shape.time_bytes, left.subspan(i)) &&
        ReadPacket(shape, left.subspan(i, shape.packet_bytes())).has_value()) {
      return i;
    }
  }
  return left.size();
}

class TransportRebuilder : public ChunkRebuilder {
 public:
  TransportRebuilder(const Shape &shape,
                     std::shared_ptr<const ChunkTable> table,
                     std::shared_ptr<const Bytes> video)
      : shape_(shape), table_(std::move(table)), video_(std::move(video)) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    const Chunk &chunk = table_->chunks()[index];
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(index));
    Decoder decoder = {.left = record};
    uint64_t video_offset = decoder.ShortNumber();
    uint64_t video_size = decoder.ShortNumber();
    if (!decoder.ok || chunk.packed_size > kMostChunk ||
        !InRange(video_->size(), video_offset, video_size) ||
        video_size > chunk.packed_size ||
        chunk.contents_size > chunk.packed_size) {
      return Damaged();
    }
    ASSIGN_OR_RETURN(std::vector<uint8_t> video_bytes,
                     ReadPart(*video_, video_offset, video_size));
    ASSIGN_OR_RETURN(std::vector<uint8_t> rest_bytes,
                     ReadPart(table_->contents(), chunk.contents_offset,
                              chunk.contents_size));
    std::span<const uint8_t> video = video_bytes;
    std::span<const uint8_t> rest = rest_bytes;
    HeaderCoder coder(shape_, bedrock::BlobOf(decoder.left));
    std::vector<uint8_t> made;
    while (made.size() < chunk.packed_size) {
      uint64_t left = chunk.packed_size - made.size();
      if (!coder.IsPacket(false)) {
        uint32_t count = coder.Others(0);
        if (count == 0 || count > left || count > rest.size()) return Damaged();
        made.insert(made.end(), rest.begin(), rest.begin() + count);
        rest = rest.subspan(count);
        continue;
      }
      Packet packet;
      if (!coder.Code(packet) || shape_.packet_bytes() > left) return Damaged();
      std::span<uint8_t> bytes =
          std::span(packet.bytes).first(shape_.packet_bytes());
      std::span<uint8_t> payload = bytes.subspan(packet.header_bytes);
      std::span<const uint8_t> &part =
          coder.IsVideo(bytes.subspan(shape_.time_bytes)) ? video : rest;
      if (packet.is_filled) {
        std::ranges::fill(payload, uint8_t{0xFF});
      } else if (payload.size() > part.size()) {
        return Damaged();
      } else {
        std::ranges::copy(part.first(payload.size()), payload.begin());
        part = part.subspan(payload.size());
      }
      made.insert(made.end(), bytes.begin(), bytes.end());
    }
    if (!video.empty() || !rest.empty()) return Damaged();
    return made;
  }

 private:
  const Shape shape_;
  std::shared_ptr<const ChunkTable> table_;
  std::shared_ptr<const Bytes> video_;
};

class TransportStreamMaker : public Function {
 public:
  std::string_view name() const override { return "transport-stream"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (!parameters.empty() || inputs.size() != 3) return Damaged();
    ASSIGN_OR_RETURN(
        std::shared_ptr<const ChunkTable> table,
        ChunkTable::Open(std::move(inputs[1]), std::move(inputs[2])));
    Decoder decoder = {.left = table->file_record()};
    uint64_t time_bytes = decoder.ShortNumber();
    uint64_t video_stream = decoder.ShortNumber();
    if (!decoder.ok || !decoder.left.empty() ||
        (time_bytes != 0 && time_bytes != kTimeBytes) ||
        video_stream >= kStreams) {
      return Damaged();
    }
    Shape shape = {.time_bytes = time_bytes,
                   .video_stream = static_cast<uint32_t>(video_stream)};
    return RebuiltChunks(table,
                         std::make_unique<TransportRebuilder>(
                             shape, table, std::move(inputs[0])),
                         kept_);
  }

 private:
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(kMostKept);
};

}  // namespace

absl::StatusOr<bool> IsTransportStream(const Bytes &file) {
  ASSIGN_OR_RETURN(std::optional<size_t> time_bytes, TimeBytesOf(file));
  return time_bytes.has_value();
}

absl::StatusOr<bool> WriteTransportParts(
    const TransportPackOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &video_file,
    const bedrock::FileDescriptor &rest_file,
    const bedrock::FileDescriptor &record_file) {
  ASSIGN_OR_RETURN(std::optional<size_t> time_bytes, TimeBytesOf(file));
  if (!time_bytes.has_value()) return false;
  ASSIGN_OR_RETURN(std::optional<uint32_t> video_stream,
                   VideoOf(file, *time_bytes));
  if (!video_stream.has_value()) return false;
  const Shape shape = {.time_bytes = *time_bytes,
                       .video_stream = *video_stream};
  Part video(video_file);
  Part rest(rest_file);
  ChunkTableWriter table(record_file);
  size_t most = std::clamp<size_t>(options.chunk_packets, 1,
                                   kMostChunk / shape.packet_bytes()) *
                shape.packet_bytes();
  for (uint64_t offset = 0; offset < file.size();) {
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes, ReadPart(file, offset, most));
    bool is_last = offset + bytes.size() == file.size();
    HeaderCoder coder(shape);
    std::span<const uint8_t> left = bytes;
    while (!left.empty()) {
      if (left.size() >= shape.packet_bytes()) {
        std::span<const uint8_t> next = left.first(shape.packet_bytes());
        std::optional<Packet> packet = ReadPacket(shape, next);
        if (packet.has_value()) {
          coder.IsPacket(true);
          coder.Code(*packet);
          if (!packet->is_filled) {
            Part &part =
                coder.IsVideo(next.subspan(shape.time_bytes)) ? video : rest;
            part.Add(next.subspan(packet->header_bytes));
          }
          left = left.subspan(next.size());
          continue;
        }
      } else if (!is_last) {
        // The packet goes on behind these bytes.
        break;
      }
      size_t others = OthersIn(shape, left);
      coder.IsPacket(false);
      coder.Others(static_cast<uint32_t>(others));
      rest.Add(left.first(others));
      left = left.subspan(others);
    }
    std::span<const uint8_t> done =
        std::span<const uint8_t>(bytes).first(bytes.size() - left.size());
    std::string record;
    AppendShortNumber(record, video.written());
    AppendShortNumber(record, video.waiting());
    std::vector<uint8_t> headers = coder.Finish();
    record.append(headers.begin(), headers.end());
    RETURN_IF_ERROR(table.Add(rest.written(), rest.waiting(), done, record));
    RETURN_IF_ERROR(video.Write());
    RETURN_IF_ERROR(rest.Write());
    offset += done.size();
  }
  std::string file_record;
  AppendShortNumber(file_record, shape.time_bytes);
  AppendShortNumber(file_record, shape.video_stream);
  RETURN_IF_ERROR(table.Finish(file_record).status());
  return true;
}

std::shared_ptr<const Function> TransportStreamFunction() {
  return std::make_shared<TransportStreamMaker>();
}

}  // namespace refold

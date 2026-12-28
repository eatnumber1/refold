// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/program_stream_pack.h"

#include <algorithm>
#include <array>
#include <bit>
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
#include "refold/shared_blocks.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

// The fourth byte of what begins with 0, 0, 1. All from kSystem on are packets,
// which say how long they are.
constexpr uint8_t kPack = 0xBA;
constexpr uint8_t kSystem = 0xBB;
constexpr std::array<uint8_t, 4> kPackBegins = {0, 0, 1, kPack};
// The id of a packet and how many bytes come after these.
constexpr size_t kPacketBegin = 6;
// With 9 bytes that each has and up to 255 more.
constexpr size_t kMostHeader = 9 + 255;
constexpr size_t kMostPacket = kPacketBegin + 0xFFFF;
// How much may lie before the first pack.
constexpr uint64_t kMostBefore = 4096;
// How much of a file is looked at to find its video.
constexpr uint64_t kMostLook = uint64_t{8} << 20;
// How many packs and packets have to follow each other to be believed.
constexpr size_t kFewestUnits = 8;
// The most that the chunks keep in memory after they were made.
constexpr uint64_t kMostKept = uint64_t{32} << 20;
constexpr uint32_t kTableBits = 16;
// A chunk is made in memory, so one that says to be longer is damaged.
constexpr size_t kMostChunk = size_t{1} << 26;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of a program stream");
}

bool IsVideo(uint8_t id) { return (id & 0xF0) == 0xE0; }

// Whether the packets with this id have no more of a header than how long they
// are (ISO/IEC 13818-1, 2.4.3.7).
bool IsPlain(uint8_t id) {
  constexpr auto kPlain =
      std::to_array<uint8_t>({0xBC, 0xBE, 0xBF, 0xF0, 0xF1, 0xF2, 0xF8, 0xFF});
  return absl::c_linear_search(kPlain, id);
}

size_t LengthOf(std::span<const uint8_t> packet) {
  return static_cast<size_t>(packet[4]) << 8 | packet[5];
}

// How many bytes the header of a pack or packet has, as far as its first bytes
// `have` say. If it is more than they are, that many more may say more. 0 if
// they are the beginning of neither.
size_t HeaderNeeds(std::span<const uint8_t> have) {
  size_t size = have.size();
  uint8_t id = have[3];
  if (id == kPack) {
    if (size < 5) return 5;
    if ((have[4] & 0xF0) == 0x20) return 12;
    if ((have[4] & 0xC0) != 0x40) return 0;
    return size < 14 ? 14 : 14 + (have[13] & 7);
  }
  if (id < kSystem) return 0;
  if (size < kPacketBegin) return kPacketBegin;
  size_t all = kPacketBegin + LengthOf(have);
  if (id == kSystem && all <= kMostHeader) return all;
  if (id == kSystem || IsPlain(id)) return kPacketBegin;
  size_t next = kPacketBegin;
  if (next == all) return all;
  if (size == next) return next + 1;
  if ((have[next] & 0xC0) == 0x80) {
    if (size < 9) return std::min<size_t>(all, 9);
    return std::min<size_t>(all, 9 + have[8]);
  }
  // As in the older standard: up to 16 bytes that say nothing, how much a
  // player keeps, and one or two times or a byte that says that there is none.
  while (have[next] == 0xFF && next < kPacketBegin + 16) {
    ++next;
    if (next == all) return all;
    if (size == next) return next + 1;
  }
  if ((have[next] & 0xC0) == 0x40) {
    next += 2;
    if (next >= all) return all;
    if (size <= next) return next + 1;
  }
  uint32_t times = have[next] >> 4;
  return std::min(all, next + (times == 2 ? 5 : times == 3 ? 10 : 1));
}

// A pack's header, or a packet.
struct Unit {
  std::array<uint8_t, kMostHeader> header = {0, 0, 1};
  size_t header_bytes = 0;
  size_t payload_bytes = 0;
  // Whether there is a payload and each of its bytes is 0xFF. Then no part has
  // it.
  bool is_filled = false;

  uint8_t id() const { return header[3]; }
};

// The one that `bytes` begin with. nullopt if they begin with none, or not with
// all of it.
std::optional<Unit> ReadUnit(std::span<const uint8_t> bytes) {
  if (bytes.size() < 4 || bytes[0] != 0 || bytes[1] != 0 || bytes[2] != 1) {
    return std::nullopt;
  }
  size_t size = 4;
  for (size_t needs = HeaderNeeds(bytes.first(size)); needs != size;
       needs = HeaderNeeds(bytes.first(size))) {
    if (needs == 0 || needs > bytes.size()) return std::nullopt;
    size = needs;
  }
  Unit unit;
  unit.header_bytes = size;
  std::ranges::copy(bytes.first(size), unit.header.begin());
  if (unit.id() == kPack) return unit;
  size_t all = kPacketBegin + LengthOf(bytes);
  if (all > bytes.size()) return std::nullopt;
  unit.payload_bytes = all - size;
  unit.is_filled =
      all != size && absl::c_all_of(bytes.subspan(size, all - size),
                                    [](uint8_t byte) { return byte == 0xFF; });
  return unit;
}

// The time in the header of a pack: 33 bits that count 90,000 a second, and 9
// that count to 300 between two of them. Four bits between those are 1.
constexpr size_t kTimeBytes = 6;
constexpr uint64_t kTimeSteps = 300;
constexpr uint64_t kTimeOnes = 0x4400'0400'0401;

uint64_t BytesOfTime(uint64_t time) {
  uint64_t base = time / kTimeSteps;
  return kTimeOnes | (base >> 30 & 7) << 43 | (base >> 15 & 0x7FFF) << 27 |
         (base & 0x7FFF) << 11 | time % kTimeSteps << 1;
}
// nullopt if they are not what BytesOfTime makes.
std::optional<uint64_t> TimeOf(std::span<const uint8_t, kTimeBytes> bytes) {
  uint64_t all = 0;
  for (uint8_t byte : bytes) all = all << 8 | byte;
  uint64_t base =
      (all >> 43 & 7) << 30 | (all >> 27 & 0x7FFF) << 15 | (all >> 11 & 0x7FFF);
  uint64_t time = base * kTimeSteps + (all >> 1 & 0x1FF);
  if (BytesOfTime(time) != all) return std::nullopt;
  return time;
}

// Codes the headers, one after another. One class writes and reads, as
// ChoiceCoder does: each method returns what was given to the one that wrote.
class HeaderCoder {
 public:
  HeaderCoder() : coder_(kTableBits) {}
  explicit HeaderCoder(std::span<const uint8_t> record)
      : coder_(kTableBits, record) {}

  std::vector<uint8_t> Finish() { return coder_.Finish(); }

  // Whether a pack or packet comes next, and no other bytes.
  bool IsUnit(bool value) { return Bit(value, kIsUnit, 0); }
  // How many other bytes.
  uint32_t Others(uint32_t value) { return coder_.Number(value, kOthers, 0); }

  // False if there is no such unit, which only a damaged record says.
  bool Code(Unit &unit) {
    uint8_t id = Id(unit.id());
    unit.header[3] = id;
    Known &known = known_[id];
    size_t size = 4;
    bool has_time = false;
    std::span time = std::span(unit.header).subspan<4, kTimeBytes>();
    if (id == kPack) {
      place_ = 0;
      has_time = Time(time);
      if (has_time) size += kTimeBytes;
    }
    while (true) {
      size_t needs = HeaderNeeds(std::span(unit.header).first(size));
      if (needs == size) break;
      if (needs == 0) return false;
      if (id != kPack && size == 4) {
        Length(known, id, std::span(unit.header).subspan<4, 2>());
      } else {
        CodeBytes(coder_, std::span(unit.header).subspan(size, needs - size),
                  std::span(known.header).subspan(size), kHeader,
                  id * 512U + static_cast<uint32_t>(size));
      }
      size = needs;
    }
    // The next one is foreseen from it all the same.
    if (id == kPack && !has_time) time_ = TimeOf(time).value_or(0);
    unit.header_bytes = size;
    unit.payload_bytes = 0;
    if (id != kPack) {
      unit.payload_bytes = kPacketBegin + LengthOf(unit.header) - size;
    }
    if (unit.payload_bytes != 0) {
      unit.is_filled = Bit(unit.is_filled, kIsFilled, id);
    }
    place_ += static_cast<uint32_t>(size + unit.payload_bytes);
    return true;
  }

 private:
  enum Kind : uint32_t {
    kIsUnit,
    // Each number takes two.
    kOthers,
    kId = kOthers + 2,
    kIsTime,
    kTimeSame,
    kTimeBefore,
    kTimeSign,
    kTimeSize,
    kEndHigh = kTimeSize + 2,
    kEndLow,
    kHeader,
    kIsFilled,
    kEndOfKinds,
  };
  static_assert(kEndOfKinds <= ChoiceCoder::kKinds);

  // What the last one with an id had.
  struct Known {
    std::array<uint8_t, kMostHeader> header = {};
    uint32_t length = 0;
  };

  bool Bit(bool value, uint32_t kind, uint32_t context) {
    return coder_.Bit(value, kind, std::span(&context, 1));
  }

  uint8_t Id(uint8_t value) {
    // Which come after the last three, and in a pack that is as full as the
    // last one was.
    uint32_t is_full = place_ == last_end_ ? 1 : 0;
    uint8_t id = CodeByte(
        coder_, value, kId,
        {(last_ids_ & 0xFF) << 1 | is_full, (last_ids_ & 0xFFFF) << 1 | is_full,
         (last_ids_ & 0xFFFFFF) * 0x9E3779B1U ^ is_full});
    last_ids_ = last_ids_ << 8 | id;
    return id;
  }

  // Most packets go up to where the last ones did, counted from the header of
  // the pack, or are as long as the last one of their stream.
  void Length(Known &known, uint8_t id, std::span<uint8_t, 2> bytes) {
    uint32_t begin = place_ + static_cast<uint32_t>(kPacketBegin);
    uint32_t end =
        (begin + (static_cast<uint32_t>(bytes[0]) << 8 | bytes[1])) & 0xFFFF;
    uint32_t same = (begin + known.length) & 0xFFFF;
    auto code = [&](uint32_t value, uint32_t kind, uint32_t before) {
      return CodeByte(
          coder_, value, kind,
          {(last_end_ << 8 | before) * 2, (same << 8 | before) * 2 + 1,
           (static_cast<uint32_t>(id) << 8 | before)});
    };
    uint32_t high = code(end >> 8, kEndHigh, 0);
    end = high << 8 | code(end & 0xFF, kEndLow, high);
    last_end_ = end;
    known.length = (end - begin) & 0xFFFF;
    bytes[0] = static_cast<uint8_t>(known.length >> 8);
    bytes[1] = static_cast<uint8_t>(known.length);
  }

  // The time goes on by much the same from pack to pack, or as before the last
  // one. False if `bytes` are none, or too far from what is foreseen: then
  // nothing but that is coded.
  bool Time(std::span<uint8_t, kTimeBytes> bytes) {
    constexpr uint64_t kFar = uint64_t{1} << 32;
    std::optional<uint64_t> time;
    if (!coder_.reads()) time = TimeOf(bytes);
    uint64_t foreseen = time_ + steps_[0];
    uint64_t value = time.value_or(0);
    bool is_less = value < foreseen;
    uint64_t far = is_less ? foreseen - value - 1 : value - foreseen;
    if (!Bit(time.has_value() && value >= time_ && far < kFar, kIsTime, 0)) {
      return false;
    }
    uint64_t step = value - time_;
    if (TimeBit(step == steps_[0], kTimeSame)) {
      step = steps_[0];
      last_steps_ = last_steps_ << 2;
    } else if (TimeBit(step == steps_[1], kTimeBefore)) {
      step = steps_[1];
      std::swap(steps_[0], steps_[1]);
      last_steps_ = last_steps_ << 2 | 1;
    } else {
      is_less = TimeBit(is_less, kTimeSign);
      far =
          coder_.Number(static_cast<uint32_t>(far), kTimeSize, is_less ? 1 : 0);
      step = is_less ? steps_[0] - far - 1 : steps_[0] + far;
      steps_ = {step, steps_[0]};
      last_steps_ = last_steps_ << 2 | 2;
    }
    time_ += step;
    uint64_t all = BytesOfTime(time_);
    for (size_t i = 0; i < kTimeBytes; ++i) {
      bytes[i] = static_cast<uint8_t>(all >> (8 * (kTimeBytes - 1 - i)));
    }
    return true;
  }
  bool TimeBit(bool value, uint32_t kind) {
    // How the last 2, 6 and 16 went on.
    std::array<uint32_t, 3> contexts = {last_steps_ & 0xF, last_steps_ & 0xFFF,
                                        last_steps_};
    return coder_.Bit(value, kind, contexts);
  }

  ChoiceCoder coder_;
  std::array<Known, 256> known_ = {};
  uint32_t last_ids_ = 0;
  // How far the next one is from the header of its pack, and where the last
  // packet ended, of which the lowest 16 bits.
  uint32_t place_ = 0;
  uint32_t last_end_ = 0;
  uint64_t time_ = 0;
  // By how much the time went on, the last first, and in which of the ways, two
  // bits for each pack.
  std::array<uint64_t, 2> steps_ = {};
  uint32_t last_steps_ = 0;
};

// Whether kFewestUnits follow each other from the start of `bytes`, or as many
// as there are up to the end.
bool HasUnits(std::span<const uint8_t> bytes, bool is_end) {
  for (size_t i = 0; i < kFewestUnits; ++i) {
    if (is_end && i != 0 && bytes.empty()) return true;
    std::optional<Unit> unit = ReadUnit(bytes);
    if (!unit.has_value()) return false;
    bytes = bytes.subspan(unit->header_bytes + unit->payload_bytes);
  }
  return true;
}

// How many bytes come before the next pack, at least one. Without one it is all
// of them.
size_t OthersIn(std::span<const uint8_t> bytes) {
  auto next = std::ranges::search(bytes.subspan(1), kPackBegins);
  return static_cast<size_t>(next.begin() - bytes.begin());
}

// The video with the most bytes. nullopt if this is no program stream, or none
// with video.
absl::StatusOr<std::optional<uint8_t>> VideoOf(const Bytes &file) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> begin,
                   ReadPart(file, 0, kMostBefore + kFewestUnits * kMostPacket));
  std::span<const uint8_t> left = begin;
  bool is_end = begin.size() == file.size();
  while (left.size() < 4 || !std::ranges::equal(left.first(4), kPackBegins) ||
         !HasUnits(left, is_end)) {
    if (left.empty()) return std::nullopt;
    left = left.subspan(OthersIn(left));
    if (begin.size() - left.size() > kMostBefore) return std::nullopt;
  }
  uint64_t offset = begin.size() - left.size();
  ASSIGN_OR_RETURN(begin, ReadPart(file, offset, kMostLook));
  std::array<uint64_t, 256> sizes = {};
  left = begin;
  while (!left.empty()) {
    std::optional<Unit> unit = ReadUnit(left);
    if (!unit.has_value()) {
      left = left.subspan(OthersIn(left));
      continue;
    }
    if (IsVideo(unit->id())) sizes[unit->id()] += unit->payload_bytes;
    left = left.subspan(unit->header_bytes + unit->payload_bytes);
  }
  auto most = std::ranges::max_element(sizes);
  if (*most == 0) return std::nullopt;
  return static_cast<uint8_t>(most - sizes.begin());
}

class ProgramStreamRebuilder : public ChunkRebuilder {
 public:
  ProgramStreamRebuilder(uint8_t video_id,
                         std::shared_ptr<const ChunkTable> table,
                         std::shared_ptr<const Bytes> video)
      : video_id_(video_id),
        table_(std::move(table)),
        video_(std::move(video)) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_->ChunkAt(index));
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(chunk));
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
    HeaderCoder coder(bedrock::BlobOf(decoder.left));
    std::vector<uint8_t> made;
    // False if the part has not so many bytes.
    auto take = [&made](std::span<const uint8_t> &part, size_t count) {
      if (count > part.size()) return false;
      std::ranges::copy(part.first(count), std::back_inserter(made));
      part = part.subspan(count);
      return true;
    };
    while (made.size() < chunk.packed_size) {
      uint64_t left = chunk.packed_size - made.size();
      if (!coder.IsUnit(false)) {
        uint32_t count = coder.Others(0);
        if (count == 0 || count > left || !take(rest, count)) return Damaged();
        continue;
      }
      Unit unit;
      if (!coder.Code(unit) || unit.header_bytes + unit.payload_bytes > left) {
        return Damaged();
      }
      std::ranges::copy(std::span(unit.header).first(unit.header_bytes),
                        std::back_inserter(made));
      if (unit.is_filled) {
        made.resize(made.size() + unit.payload_bytes, 0xFF);
      } else if (!take(unit.id() == video_id_ ? video : rest,
                       unit.payload_bytes)) {
        return Damaged();
      }
    }
    if (!video.empty() || !rest.empty()) return Damaged();
    return made;
  }

 private:
  const uint8_t video_id_;
  std::shared_ptr<const ChunkTable> table_;
  std::shared_ptr<const Bytes> video_;
};

class ProgramStreamMaker : public Function {
 public:
  std::string_view name() const override { return "program-stream"; }
  uint32_t version() const override { return 2; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (!parameters.empty() || inputs.size() != 3) return Damaged();
    ASSIGN_OR_RETURN(
        std::shared_ptr<const ChunkTable> table,
        ChunkTable::Open(std::move(inputs[1]), std::move(inputs[2])));
    if (table->file_record().size() != 1) return Damaged();
    uint8_t video_id = static_cast<uint8_t>(table->file_record()[0]);
    if (!IsVideo(video_id)) return Damaged();
    return RebuiltChunks(table,
                         std::make_unique<ProgramStreamRebuilder>(
                             video_id, table, std::move(inputs[0])),
                         kept_);
  }

 private:
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(kMostKept);
};

}  // namespace

absl::StatusOr<bool> WriteProgramStreamParts(
    const ProgramStreamPackOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &video_file,
    const bedrock::FileDescriptor &rest_file,
    const bedrock::FileDescriptor &record_file) {
  ASSIGN_OR_RETURN(std::optional<uint8_t> video_id, VideoOf(file));
  if (!video_id.has_value()) return false;
  PartWriter video(video_file);
  PartWriter rest(rest_file);
  ChunkTableWriter table(record_file);
  size_t usual =
      std::clamp<size_t>(options.usual_chunk, 1, kMostChunk - kMostPacket);
  for (uint64_t offset = 0; offset < file.size();) {
    // So all of the last packet is there.
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadPart(file, offset, usual + kMostPacket));
    HeaderCoder coder;
    std::span<const uint8_t> left = bytes;
    while (!left.empty() && bytes.size() - left.size() < usual) {
      std::optional<Unit> unit = ReadUnit(left);
      coder.IsUnit(unit.has_value());
      if (!unit.has_value()) {
        size_t others = OthersIn(left);
        coder.Others(static_cast<uint32_t>(others));
        rest.Add(left.first(others));
        left = left.subspan(others);
        continue;
      }
      coder.Code(*unit);
      if (!unit->is_filled) {
        (unit->id() == video_id ? video : rest)
            .Add(left.subspan(unit->header_bytes, unit->payload_bytes));
      }
      left = left.subspan(unit->header_bytes + unit->payload_bytes);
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
  std::string file_record(1, static_cast<char>(*video_id));
  RETURN_IF_ERROR(table.Finish(file_record).status());
  return true;
}

std::shared_ptr<const Function> ProgramStreamFunction() {
  return std::make_shared<ProgramStreamMaker>();
}

}  // namespace refold

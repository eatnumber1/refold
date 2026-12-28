// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_functions.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_7z.h"
#include "refold/block_decoder.h"
#include "refold/byte_source.h"
#include "refold/checkpoints.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/libarchive_reader.h"
#include "refold/rar3_decoder.h"
#include "refold/rar5_decoder.h"
#include "refold/rar_decoder.h"
#include "refold/spool.h"
#include "refold/stream_reader.h"

namespace refold {
namespace {

// As many as 7-Zip allows, and then opening one cannot take the whole stack.
constexpr size_t kMostCoders = 32;
constexpr uint64_t kPacked = 0;
constexpr uint64_t kFromCoder = 1;

absl::Status Damaged() {
  return absl::DataLossError("a damaged recipe for a part of an archive");
}

class Slicer : public Function {
 public:
  std::string_view name() const override { return "slice"; }
  uint32_t version() const override { return 1; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t offset = decoder.Number();
    uint64_t size = decoder.Number();
    if (!decoder.ok || !decoder.left.empty() || inputs.size() != 1) {
      return Damaged();
    }
    return Slice(*inputs[0], offset, size);
  }
};

void AppendCoder(std::string &out, const Block &block, const Coder &coder) {
  AppendNumber(out, static_cast<uint64_t>(coder.method));
  AppendText(out, std::string(coder.props.begin(), coder.props.end()));
  AppendNumber(out, coder.unpacked_size);
  AppendNumber(out, coder.inputs.size());
  for (size_t index : coder.inputs) {
    const CoderInput &input = block.inputs[index];
    if (input.coder.has_value()) {
      AppendNumber(out, kFromCoder);
      AppendCoder(out, block, block.coders[*input.coder]);
    } else {
      AppendNumber(out, kPacked);
      AppendNumber(out, input.offset);
      AppendNumber(out, input.size);
    }
  }
}

// Adds the coder to the block, and all that it reads. Its index there.
absl::StatusOr<size_t> TakeCoder(Decoder &decoder, Block &block) {
  size_t index = block.coders.size();
  if (index == kMostCoders) return Damaged();
  block.coders.emplace_back();
  Coder coder;
  coder.method = static_cast<Method>(decoder.Number32());
  std::string_view props = decoder.Text();
  coder.props.assign(props.begin(), props.end());
  coder.unpacked_size = decoder.Number();
  uint64_t inputs = decoder.Number();
  if (!decoder.ok || inputs > kMostCoders) return Damaged();
  for (uint64_t i = 0; i < inputs; ++i) {
    CoderInput input;
    switch (decoder.Number()) {
      case kPacked:
        input.offset = decoder.Number();
        input.size = decoder.Number();
        block.packed_size += input.size;
        break;
      case kFromCoder: {
        ASSIGN_OR_RETURN(input.coder, TakeCoder(decoder, block));
        break;
      }
      default:
        return Damaged();
    }
    coder.inputs.push_back(block.inputs.size());
    block.inputs.push_back(input);
  }
  block.coders[index] = std::move(coder);
  return index;
}

// The first `size` bytes of the block.
struct PackedBlock {
  uint64_t size = 0;
  Block block;
};

absl::StatusOr<PackedBlock> TakeBlock(std::string_view parameters) {
  Decoder decoder = {.left = parameters};
  PackedBlock packed = {.size = decoder.Number(), .block = {}};
  ASSIGN_OR_RETURN(packed.block.main_coder, TakeCoder(decoder, packed.block));
  if (!decoder.ok || !decoder.left.empty() ||
      packed.size > packed.block.unpacked_size()) {
    return Damaged();
  }
  return packed;
}

class Unpacker : public Function {
 public:
  explicit Unpacker(std::string directory) : directory_(std::move(directory)) {}

  std::string_view name() const override { return "unpack"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 1) return Damaged();
    ASSIGN_OR_RETURN(PackedBlock packed, TakeBlock(parameters));
    return Spool(directory_, packed.size,
                 [&archive = *inputs[0], block = std::move(packed.block)] {
                   return OpenBlock(archive, block);
                 });
  }

 private:
  std::string directory_;
};

// Counts the bytes that one thread reads of `bytes`, which must outlive it.
class CountedBytes : public Bytes {
 public:
  explicit CountedBytes(const Bytes &bytes) : bytes_(bytes) {}

  uint64_t size() const override { return bytes_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    count_ += out.size();
    return bytes_.ReadAt(offset, out);
  }
  uint64_t count() const { return count_; }

 private:
  const Bytes &bytes_;
  mutable uint64_t count_ = 0;
};

class CheckpointedUnpacker : public Function {
 public:
  explicit CheckpointedUnpacker(std::string directory)
      : directory_(std::move(directory)) {}

  std::string_view name() const override { return "unpack"; }
  uint32_t version() const override { return 2; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2) return Damaged();
    ASSIGN_OR_RETURN(PackedBlock packed, TakeBlock(parameters));
    return OpenWithCheckpoints(
        directory_,
        [&archive = *inputs[0], block = std::move(packed.block)] {
          return OpenBlock(archive, block, Checkpoints::kYes);
        },
        *inputs[1], packed.size);
  }

 private:
  std::string directory_;
};

void AppendPart(std::string &out, const GatheredPart &part) {
  AppendNumber(out, part.input);
  AppendNumber(out, part.offset);
  AppendNumber(out, part.size);
}

absl::StatusOr<std::unique_ptr<const Bytes>> TakePart(Decoder &decoder,
                                                      Inputs inputs) {
  uint64_t input = decoder.Number();
  uint64_t offset = decoder.Number();
  uint64_t size = decoder.Number();
  if (!decoder.ok || input >= inputs.size()) return Damaged();
  return Slice(*inputs[input], offset, size);
}

class Gatherer : public Function {
 public:
  std::string_view name() const override { return "gather"; }
  uint32_t version() const override { return 1; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    Decoder decoder = {.left = parameters};
    std::vector<std::unique_ptr<const Bytes>> parts;
    while (decoder.ok && !decoder.left.empty()) {
      if (parts.size() == kMostGatheredParts) return Damaged();
      ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> part,
                       TakePart(decoder, inputs));
      parts.push_back(std::move(part));
    }
    if (!decoder.ok) return Damaged();
    return Join(std::move(parts));
  }
};

class ShortGatherer : public Function {
 public:
  std::string_view name() const override { return "gather"; }
  uint32_t version() const override { return 2; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    Decoder decoder = {.left = parameters};
    std::vector<std::unique_ptr<const Bytes>> parts;
    std::vector<uint64_t> ends(inputs.size());
    while (!decoder.left.empty()) {
      if (parts.size() == kMostGatheredParts) return Damaged();
      uint64_t input = decoder.ShortNumber();
      if (!decoder.ok || input >= inputs.size()) return Damaged();
      uint64_t &end = ends[input];
      uint64_t begin = decoder.Place(end);
      uint64_t size = decoder.ShortNumber();
      ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> part,
                       Slice(*inputs[input], begin, size));
      parts.push_back(std::move(part));
      end = begin + size;
    }
    if (!decoder.ok) return Damaged();
    return Join(std::move(parts));
  }
};

// The contents of the members of a rar archive, one after another.
class RarSource : public ByteSource {
 public:
  // The volumes must outlive it.
  explicit RarSource(Inputs volumes) {
    for (const Bytes *volume : volumes) {
      sources_.push_back(std::make_unique<BytesSource>(*volume));
    }
  }

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (out.empty()) return 0;
    if (reader_ == nullptr) {
      std::vector<ByteSource *absl_nonnull> sources;
      for (const auto &source : sources_) sources.push_back(source.get());
      ASSIGN_OR_RETURN(reader_, LibarchiveReader::Create(
                                    sources, StreamFormat::kRar, never_));
    }
    while (left_ == 0) {
      ASSIGN_OR_RETURN(std::optional<StreamEntry> entry, reader_->Next());
      if (!entry.has_value()) return 0;
      if (entry->regular) left_ = entry->size;
    }
    ASSIGN_OR_RETURN(size_t count,
                     reader_->Read(out.first(static_cast<size_t>(
                         std::min<uint64_t>(out.size(), left_)))));
    // It would be taken for the next member's.
    if (count == 0) return absl::DataLossError("A rar member is too short");
    left_ -= count;
    return count;
  }

 private:
  std::vector<std::unique_ptr<BytesSource>> sources_;
  // Nothing sets it.
  bedrock::TerminationFlag never_;
  std::unique_ptr<LibarchiveReader> reader_;
  // Of the member.
  uint64_t left_ = 0;
};

class Unrarer : public Function {
 public:
  explicit Unrarer(std::string directory) : directory_(std::move(directory)) {}

  std::string_view name() const override { return "unrar"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t size = decoder.Number();
    uint64_t header_end = decoder.Number();
    uint64_t member = decoder.Number();
    if (!decoder.ok || !decoder.left.empty() || inputs.empty() ||
        member > inputs[0]->size()) {
      return Damaged();
    }
    // As if the archive began with the member.
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> header,
                     Slice(*inputs[0], 0, header_end));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> rest,
                     Slice(*inputs[0], member, inputs[0]->size() - member));
    std::vector<std::unique_ptr<const Bytes>> parts;
    parts.push_back(std::move(header));
    parts.push_back(std::move(rest));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> first,
                     Join(std::move(parts)));
    std::vector<const Bytes *absl_nonnull> volumes(inputs.begin(),
                                                   inputs.end());
    volumes[0] = first.get();
    return Spool(directory_, size,
                 [kept = std::move(first), all = std::move(volumes)] {
                   return std::make_unique<RarSource>(all);
                 });
  }

 private:
  std::string directory_;
};

constexpr uint64_t kStoredMember = 0;
constexpr uint64_t kPackedMember = 1;
constexpr uint64_t kSolidMember = 2;

struct PackedMember {
  uint64_t size = 0;
  uint64_t kind = kStoredMember;
  std::unique_ptr<const Bytes> packed;
};

// The contents of the members, one after another.
class MembersSource : public ByteSource {
 public:
  // `decoder` is a new one. `members` must outlive it.
  MembersSource(const std::vector<PackedMember> &members,
                std::unique_ptr<RarDecoder> decoder)
      : members_(members), decoder_(std::move(decoder)) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (out.empty()) return 0;
    while (left_ == 0) {
      if (next_ == members_.size()) return 0;
      // One without contents has no part in what is solid.
      if (members_[next_].size == 0) {
        ++next_;
        continue;
      }
      RETURN_IF_ERROR(Begin());
    }
    out = out.first(static_cast<size_t>(std::min<uint64_t>(out.size(), left_)));
    ASSIGN_OR_RETURN(size_t count, is_stored_ && packed_.has_value()
                                       ? packed_->Read(out)
                                       : decoder_->Read(out));
    // It would be taken for the next member's.
    if (count == 0) return absl::DataLossError("A rar member is too short");
    left_ -= count;
    return count;
  }

  absl::Status Save(std::string &state, size_t & /*unread*/) override {
    AppendNumber(state, next_);
    AppendNumber(state, left_);
    AppendNumber(state, packed_.has_value() ? 1 : 0);
    size_t unread = 0;
    if (packed_.has_value() && is_stored_) {
      RETURN_IF_ERROR(packed_->Save(state, unread));
    }
    // Also within a stored one, as those behind it may need it.
    return decoder_->Save(state);
  }

  absl::Status SaveNeeded(std::string &needed) override {
    return decoder_->SaveNeeded(needed);
  }

  absl::Status Restore(Decoder &state, Decoder &needed) override {
    uint64_t next = state.Number();
    left_ = state.Number();
    bool has_begun = state.Number() != 0;
    if (!state.ok || next > members_.size() || (has_begun && next == 0) ||
        (!has_begun && left_ != 0)) {
      return Damaged();
    }
    next_ = static_cast<size_t>(next);
    if (has_begun) {
      BytesSource &packed = Open(members_[next_ - 1]);
      if (!is_stored_) return decoder_->Restore(packed, state, needed);
      RETURN_IF_ERROR(packed.Restore(state, needed));
    }
    return decoder_->Restore(nothing_, state, needed);
  }

  // Also within a stored one, behind which the model may be used again.
  Forgets forgets() const override { return decoder_->forgets(); }

  // About how long a processor core took to make `unpacked` bytes of `packed`.
  double Seconds(uint64_t packed, uint64_t unpacked) const {
    return decoder_->Seconds(packed, unpacked);
  }

 private:
  // The next member.
  absl::Status Begin() {
    if (packed_.has_value() && !is_stored_) {
      // What is behind its last byte may be for the next one.
      std::array<uint8_t, 1> end{};
      ASSIGN_OR_RETURN(size_t count, decoder_->Read(end));
      if (count > 0) return absl::DataLossError("A rar member is too long");
    }
    const PackedMember &member = members_[next_++];
    left_ = member.size;
    BytesSource &packed = Open(member);
    if (!is_stored_) {
      decoder_->Begin(packed, member.size, member.kind == kSolidMember);
    }
    return absl::OkStatus();
  }

  // What a decoder reads that is not within a member.
  class Nothing : public ByteSource {
   public:
    absl::StatusOr<size_t> Read(std::span<uint8_t> /*out*/) override {
      return 0;
    }
  };

  BytesSource &Open(const PackedMember &member) {
    is_stored_ = member.kind == kStoredMember;
    return packed_.emplace(*member.packed);
  }

  const std::vector<PackedMember> &members_;
  size_t next_ = 0;
  // Of the member before next_.
  std::optional<BytesSource> packed_;
  bool is_stored_ = false;
  uint64_t left_ = 0;
  Nothing nothing_;
  const std::unique_ptr<RarDecoder> decoder_;
};

enum class RarFormat : uint8_t { kRar3, kRar5 };

struct RarPack {
  uint64_t size = 0;
  RarFormat format = RarFormat::kRar3;
  // Of kRar5.
  uint64_t dictionary = 0;
  std::vector<PackedMember> members;

  // It must outlive what this gives.
  std::unique_ptr<MembersSource> Open() const {
    std::unique_ptr<RarDecoder> decoder;
    if (format == RarFormat::kRar5) {
      decoder = std::make_unique<Rar5Decoder>(dictionary);
    } else {
      decoder = std::make_unique<Rar3Decoder>();
    }
    return std::make_unique<MembersSource>(members, std::move(decoder));
  }
};

// The volumes must outlive it.
absl::StatusOr<RarPack> OpenRarPack(RarFormat format,
                                    std::string_view parameters,
                                    Inputs volumes) {
  Decoder decoder = {.left = parameters};
  RarPack pack = {.size = decoder.Number(), .format = format, .members = {}};
  if (format == RarFormat::kRar5) pack.dictionary = decoder.Number();
  if (pack.dictionary > kMostRar5Dictionary) return Damaged();
  uint64_t parts_left = kMostGatheredParts;
  while (decoder.ok && !decoder.left.empty()) {
    PackedMember member = {
        .size = decoder.Number(), .kind = decoder.Number(), .packed = nullptr};
    uint64_t count = decoder.Number();
    // One without contents may have none.
    uint64_t counted = std::max<uint64_t>(count, 1);
    if (!decoder.ok || member.kind > kSolidMember || counted > parts_left) {
      return Damaged();
    }
    parts_left -= counted;
    std::vector<std::unique_ptr<const Bytes>> parts;
    for (uint64_t i = 0; i < count; ++i) {
      ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> part,
                       TakePart(decoder, volumes));
      parts.push_back(std::move(part));
    }
    ASSIGN_OR_RETURN(member.packed, Join(std::move(parts)));
    pack.members.push_back(std::move(member));
  }
  if (!decoder.ok) return Damaged();
  return pack;
}

// Without checkpoints.
class MembersUnrarer : public Function {
 public:
  MembersUnrarer(RarFormat format, std::string directory)
      : format_(format), directory_(std::move(directory)) {}

  std::string_view name() const override {
    return format_ == RarFormat::kRar5 ? "unrar" : "unrar4";
  }
  uint32_t version() const override {
    return format_ == RarFormat::kRar5 ? 2 : 1;
  }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    ASSIGN_OR_RETURN(RarPack pack, OpenRarPack(format_, parameters, inputs));
    uint64_t size = pack.size;
    return Spool(directory_, size,
                 [kept = std::move(pack)] { return kept.Open(); });
  }

 private:
  const RarFormat format_;
  const std::string directory_;
};

class CheckpointedUnrarer : public Function {
 public:
  CheckpointedUnrarer(RarFormat format, std::string directory)
      : format_(format), directory_(std::move(directory)) {}

  std::string_view name() const override {
    return format_ == RarFormat::kRar5 ? "unrar" : "unrar4";
  }
  uint32_t version() const override {
    return format_ == RarFormat::kRar5 ? 3 : 2;
  }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.empty()) return Damaged();
    ASSIGN_OR_RETURN(
        RarPack pack,
        OpenRarPack(format_, parameters, inputs.first(inputs.size() - 1)));
    uint64_t size = pack.size;
    return OpenWithCheckpoints(
        directory_, [kept = std::move(pack)] { return kept.Open(); },
        *inputs.back(), size);
  }

 private:
  const RarFormat format_;
  const std::string directory_;
};

absl::StatusOr<std::vector<uint64_t>> WriteUnrarCheckpoints(
    RarFormat format, std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out) {
  std::vector<std::unique_ptr<const CountedBytes>> counted;
  std::vector<const Bytes *absl_nonnull> volumes;
  for (const Bytes *input : inputs) {
    counted.push_back(std::make_unique<const CountedBytes>(*input));
    volumes.push_back(counted.back().get());
  }
  ASSIGN_OR_RETURN(RarPack pack, OpenRarPack(format, parameters, volumes));
  std::unique_ptr<MembersSource> source = pack.Open();
  auto seconds = [&](uint64_t unpacked) {
    uint64_t packed = 0;
    for (const auto &input : counted) packed += input->count();
    return source->Seconds(packed, unpacked);
  };
  return WriteCheckpoints(*source, pack.size, spacing, seconds, out);
}

void AppendRarMembers(std::string &parameters,
                      std::span<const PackedRarMember> members) {
  for (const PackedRarMember &member : members) {
    AppendNumber(parameters, member.size);
    AppendNumber(parameters, member.is_stored ? kStoredMember
                             : member.solid   ? kSolidMember
                                              : kPackedMember);
    AppendNumber(parameters, member.parts.size());
    for (const GatheredPart &part : member.parts) AppendPart(parameters, part);
  }
}

}  // namespace

std::unique_ptr<const Function> SliceFunction() {
  return std::make_unique<Slicer>();
}

std::string SliceParameters(uint64_t offset, uint64_t size) {
  std::string parameters;
  AppendNumber(parameters, offset);
  AppendNumber(parameters, size);
  return parameters;
}

std::unique_ptr<const Function> UnpackFunction(std::string directory) {
  return std::make_unique<Unpacker>(std::move(directory));
}

std::unique_ptr<const Function> CheckpointedUnpackFunction(
    std::string directory) {
  return std::make_unique<CheckpointedUnpacker>(std::move(directory));
}

absl::StatusOr<std::vector<uint64_t>> WriteUnpackCheckpoints(
    std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out) {
  if (inputs.size() != 1) return Damaged();
  ASSIGN_OR_RETURN(PackedBlock packed, TakeBlock(parameters));
  CountedBytes counted(*inputs[0]);
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source,
                   OpenBlock(counted, packed.block, Checkpoints::kYes));
  auto seconds = [&](uint64_t unpacked) {
    return DecodeSeconds(packed.block, counted.count(), unpacked);
  };
  return WriteCheckpoints(*source, packed.size, spacing, seconds, out);
}

std::unique_ptr<const Function> ShortGatherFunction() {
  return std::make_unique<ShortGatherer>();
}

std::string ShortGatherParameters(std::span<const GatheredPart> parts) {
  std::string parameters;
  // By input.
  std::vector<uint64_t> ends;
  for (const GatheredPart &part : parts) {
    ends.resize(std::max(ends.size(), part.input + 1));
    uint64_t &end = ends[part.input];
    AppendShortNumber(parameters, part.input);
    AppendDistance(parameters, end, part.offset);
    AppendShortNumber(parameters, part.size);
    end = part.offset + part.size;
  }
  return parameters;
}

std::unique_ptr<const Function> GatherFunction() {
  return std::make_unique<Gatherer>();
}

std::string GatherParameters(std::span<const GatheredPart> parts) {
  std::string parameters;
  for (const GatheredPart &part : parts) AppendPart(parameters, part);
  return parameters;
}

std::unique_ptr<const Function> UnrarFunction(std::string directory) {
  return std::make_unique<Unrarer>(std::move(directory));
}

std::string UnrarParameters(uint64_t size, uint64_t header_end,
                            uint64_t member) {
  std::string parameters;
  AppendNumber(parameters, size);
  AppendNumber(parameters, header_end);
  AppendNumber(parameters, member);
  return parameters;
}

std::unique_ptr<const Function> Unrar4Function(std::string directory) {
  return std::make_unique<MembersUnrarer>(RarFormat::kRar3,
                                          std::move(directory));
}

std::unique_ptr<const Function> CheckpointedUnrar4Function(
    std::string directory) {
  return std::make_unique<CheckpointedUnrarer>(RarFormat::kRar3,
                                               std::move(directory));
}

absl::StatusOr<std::vector<uint64_t>> WriteUnrar4Checkpoints(
    std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out) {
  return WriteUnrarCheckpoints(RarFormat::kRar3, parameters, inputs, spacing,
                               out);
}

double MostUnrar4Seconds(uint64_t packed, uint64_t unpacked) {
  return Rar3Seconds(packed, unpacked, packed, unpacked);
}

std::string Unrar4Parameters(uint64_t size,
                             std::span<const PackedRarMember> members) {
  std::string parameters;
  AppendNumber(parameters, size);
  AppendRarMembers(parameters, members);
  return parameters;
}

std::unique_ptr<const Function> Unrar5Function(std::string directory) {
  return std::make_unique<MembersUnrarer>(RarFormat::kRar5,
                                          std::move(directory));
}

std::unique_ptr<const Function> CheckpointedUnrar5Function(
    std::string directory) {
  return std::make_unique<CheckpointedUnrarer>(RarFormat::kRar5,
                                               std::move(directory));
}

absl::StatusOr<std::vector<uint64_t>> WriteUnrar5Checkpoints(
    std::string_view parameters, Inputs inputs,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out) {
  return WriteUnrarCheckpoints(RarFormat::kRar5, parameters, inputs, spacing,
                               out);
}

double Unrar5Seconds(uint64_t packed, uint64_t unpacked) {
  return Rar5Seconds(packed, unpacked);
}

std::string Unrar5Parameters(uint64_t size, uint64_t dictionary,
                             std::span<const PackedRarMember> members) {
  std::string parameters;
  AppendNumber(parameters, size);
  // Nothing lies farther back.
  AppendNumber(parameters, std::min(size, dictionary));
  AppendRarMembers(parameters, members);
  return parameters;
}

std::string UnpackParameters(const Block &block, uint64_t size) {
  std::string parameters;
  AppendNumber(parameters, size);
  AppendCoder(parameters, block, block.coders[block.main_coder]);
  return parameters;
}

}  // namespace refold

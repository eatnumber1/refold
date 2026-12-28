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

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t offset = decoder.Number();
    uint64_t size = decoder.Number();
    if (!decoder.ok || !decoder.left.empty() || inputs.size() != 1) {
      return Damaged();
    }
    return Slice(std::move(inputs[0]), offset, size);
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

class Unpacker : public Function {
 public:
  explicit Unpacker(std::string directory) : directory_(std::move(directory)) {}

  std::string_view name() const override { return "unpack"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t size = decoder.Number();
    Block block;
    ASSIGN_OR_RETURN(block.main_coder, TakeCoder(decoder, block));
    if (!decoder.ok || !decoder.left.empty() || inputs.size() != 1 ||
        size > block.unpacked_size()) {
      return Damaged();
    }
    return Spool(directory_, size,
                 [archive = std::move(inputs[0]), unpacked = std::move(block)] {
                   return OpenBlock(*archive, unpacked);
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

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t size = decoder.Number();
    Block block;
    ASSIGN_OR_RETURN(block.main_coder, TakeCoder(decoder, block));
    if (!decoder.ok || !decoder.left.empty() || inputs.size() != 2 ||
        size > block.unpacked_size()) {
      return Damaged();
    }
    return OpenWithCheckpoints(
        directory_,
        [archive = std::move(inputs[0]), unpacked = std::move(block)] {
          return OpenBlock(*archive, unpacked, Checkpoints::kYes);
        },
        std::move(inputs[1]), size);
  }

 private:
  std::string directory_;
};

void AppendPart(std::string &out, const GatheredPart &part) {
  AppendNumber(out, part.input);
  AppendNumber(out, part.offset);
  AppendNumber(out, part.size);
}

absl::StatusOr<std::shared_ptr<const Bytes>> TakePart(
    Decoder &decoder, const std::vector<std::shared_ptr<const Bytes>> &inputs) {
  uint64_t input = decoder.Number();
  uint64_t offset = decoder.Number();
  uint64_t size = decoder.Number();
  if (!decoder.ok || input >= inputs.size()) return Damaged();
  return Slice(inputs[input], offset, size);
}

class Gatherer : public Function {
 public:
  std::string_view name() const override { return "gather"; }
  uint32_t version() const override { return 1; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    std::vector<std::shared_ptr<const Bytes>> parts;
    while (decoder.ok && !decoder.left.empty()) {
      ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> part,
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

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    std::vector<std::shared_ptr<const Bytes>> parts;
    std::vector<uint64_t> ends(inputs.size());
    while (!decoder.left.empty()) {
      uint64_t input = decoder.ShortNumber();
      if (!decoder.ok || input >= inputs.size()) return Damaged();
      uint64_t &end = ends[input];
      uint64_t begin = decoder.Place(end);
      uint64_t size = decoder.ShortNumber();
      ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> part,
                       Slice(inputs[input], begin, size));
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
  explicit RarSource(std::vector<std::shared_ptr<const Bytes>> volumes)
      : volumes_(std::move(volumes)) {
    for (const std::shared_ptr<const Bytes> &volume : volumes_) {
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
  std::vector<std::shared_ptr<const Bytes>> volumes_;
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

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t size = decoder.Number();
    uint64_t header_end = decoder.Number();
    uint64_t member = decoder.Number();
    if (!decoder.ok || !decoder.left.empty() || inputs.empty() ||
        member > inputs[0]->size()) {
      return Damaged();
    }
    // As if the archive began with the member.
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> header,
                     Slice(inputs[0], 0, header_end));
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> rest,
                     Slice(inputs[0], member, inputs[0]->size() - member));
    ASSIGN_OR_RETURN(inputs[0], Join({std::move(header), std::move(rest)}));
    return Spool(directory_, size, [volumes = std::move(inputs)] {
      return std::make_unique<RarSource>(volumes);
    });
  }

 private:
  std::string directory_;
};

constexpr uint64_t kStoredMember = 0;
constexpr uint64_t kPackedMember = 1;
constexpr uint64_t kSolidMember = 2;

struct Rar4Member {
  uint64_t size = 0;
  uint64_t kind = kStoredMember;
  std::shared_ptr<const Bytes> packed;
};

// The contents of the members, one after another.
class Rar4Source : public ByteSource {
 public:
  explicit Rar4Source(std::vector<Rar4Member> members)
      : members_(std::move(members)) {}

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
    ASSIGN_OR_RETURN(size_t count,
                     is_stored_ ? packed_->Read(out) : decoder_.Read(out));
    // It would be taken for the next member's.
    if (count == 0) return absl::DataLossError("A rar member is too short");
    left_ -= count;
    return count;
  }

 private:
  // The next member.
  absl::Status Begin() {
    if (packed_.has_value() && !is_stored_) {
      // What is behind its last byte may be for the next one.
      std::array<uint8_t, 1> end{};
      ASSIGN_OR_RETURN(size_t count, decoder_.Read(end));
      if (count > 0) return absl::DataLossError("A rar member is too long");
    }
    const Rar4Member &member = members_[next_++];
    left_ = member.size;
    is_stored_ = member.kind == kStoredMember;
    packed_.emplace(*member.packed);
    if (!is_stored_) {
      decoder_.Begin(*packed_, member.size, member.kind == kSolidMember);
    }
    return absl::OkStatus();
  }

  std::vector<Rar4Member> members_;
  size_t next_ = 0;
  // Of the member before next_.
  std::optional<BytesSource> packed_;
  bool is_stored_ = false;
  uint64_t left_ = 0;
  Rar3Decoder decoder_;
};

class Unrarer4 : public Function {
 public:
  explicit Unrarer4(std::string directory) : directory_(std::move(directory)) {}

  std::string_view name() const override { return "unrar4"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    Decoder decoder = {.left = parameters};
    uint64_t size = decoder.Number();
    std::vector<Rar4Member> members;
    while (decoder.ok && !decoder.left.empty()) {
      Rar4Member member = {.size = decoder.Number(),
                           .kind = decoder.Number(),
                           .packed = nullptr};
      uint64_t count = decoder.Number();
      if (!decoder.ok || member.kind > kSolidMember) return Damaged();
      std::vector<std::shared_ptr<const Bytes>> parts;
      // Each takes some of the parameters, so there cannot be too many.
      for (uint64_t i = 0; i < count; ++i) {
        ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> part,
                         TakePart(decoder, inputs));
        parts.push_back(std::move(part));
      }
      ASSIGN_OR_RETURN(member.packed, Join(std::move(parts)));
      members.push_back(std::move(member));
    }
    if (!decoder.ok) return Damaged();
    return Spool(directory_, size, [packed = std::move(members)] {
      return std::make_unique<Rar4Source>(packed);
    });
  }

 private:
  std::string directory_;
};

}  // namespace

std::shared_ptr<const Function> SliceFunction() {
  return std::make_shared<Slicer>();
}

std::string SliceParameters(uint64_t offset, uint64_t size) {
  std::string parameters;
  AppendNumber(parameters, offset);
  AppendNumber(parameters, size);
  return parameters;
}

std::shared_ptr<const Function> UnpackFunction(std::string directory) {
  return std::make_shared<Unpacker>(std::move(directory));
}

std::shared_ptr<const Function> CheckpointedUnpackFunction(
    std::string directory) {
  return std::make_shared<CheckpointedUnpacker>(std::move(directory));
}

absl::StatusOr<std::vector<uint64_t>> WriteBlockCheckpoints(
    const Bytes &archive, const Block &block, uint64_t size,
    const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out) {
  CountedBytes counted(archive);
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source,
                   OpenBlock(counted, block, Checkpoints::kYes));
  auto seconds = [&](uint64_t unpacked) {
    return DecodeSeconds(block, counted.count(), unpacked);
  };
  return WriteCheckpoints(*source, size, spacing, seconds, out);
}

std::shared_ptr<const Function> ShortGatherFunction() {
  return std::make_shared<ShortGatherer>();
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

std::shared_ptr<const Function> GatherFunction() {
  return std::make_shared<Gatherer>();
}

std::string GatherParameters(std::span<const GatheredPart> parts) {
  std::string parameters;
  for (const GatheredPart &part : parts) AppendPart(parameters, part);
  return parameters;
}

std::shared_ptr<const Function> UnrarFunction(std::string directory) {
  return std::make_shared<Unrarer>(std::move(directory));
}

std::string UnrarParameters(uint64_t size, uint64_t header_end,
                            uint64_t member) {
  std::string parameters;
  AppendNumber(parameters, size);
  AppendNumber(parameters, header_end);
  AppendNumber(parameters, member);
  return parameters;
}

std::shared_ptr<const Function> Unrar4Function(std::string directory) {
  return std::make_shared<Unrarer4>(std::move(directory));
}

std::string Unrar4Parameters(uint64_t size,
                             std::span<const PackedRarMember> members) {
  std::string parameters;
  AppendNumber(parameters, size);
  for (const PackedRarMember &member : members) {
    AppendNumber(parameters, member.size);
    AppendNumber(parameters, member.is_stored ? kStoredMember
                             : member.solid   ? kSolidMember
                                              : kPackedMember);
    AppendNumber(parameters, member.parts.size());
    for (const GatheredPart &part : member.parts) AppendPart(parameters, part);
  }
  return parameters;
}

std::string UnpackParameters(const Block &block, uint64_t size) {
  std::string parameters;
  AppendNumber(parameters, size);
  AppendCoder(parameters, block, block.coders[block.main_coder]);
  return parameters;
}

}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_pack.h"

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

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "refold/bit_coder.h"
#include "refold/branch_step.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/general_model.h"
#include "refold/in_order.h"
#include "refold/shared_blocks.h"
#include "ringwork/co.h"
#include "ringwork/status_macros.h"

namespace refold {
namespace {

constexpr size_t kContextBytes = GeneralModel::kMostContexts / 8;
// Before the bytes of a chunk: how many it makes and how many it has, in 8
// bytes each, the code, the bits of the table, and the contexts.
constexpr size_t kHeaderBytes = 8 + 8 + 1 + 1 + kContextBytes;

absl::Status Damaged() { return absl::DataLossError("A damaged deep pack"); }

template <size_t kSize, class Step>
void StepAll(BranchForm form, std::span<uint8_t> bytes, Step step) {
  size_t at = 0;
  while (bytes.size() - at >= kSize) {
    at += step(form, static_cast<uint32_t>(at),
               bytes.subspan(at).template first<kSize>());
  }
}

void ChangeBranches(BranchCode code, BranchForm form,
                    std::span<uint8_t> bytes) {
  switch (code) {
    case BranchCode::kNone:
      break;
    case BranchCode::kX86:
      StepAll<5>(form, bytes, StepX86Branch);
      break;
    case BranchCode::kPowerPc:
      StepAll<4>(form, bytes, StepPowerPcBranch);
      break;
  }
}

GeneralModel MakeModel(const GeneralSettings &settings, size_t size) {
  GeneralModel::Options options;
  std::span<const GeneralContext> contexts = GeneralContexts();
  for (size_t i = 0; i < contexts.size(); ++i) {
    if (settings.contexts[i]) options.contexts.push_back(contexts[i]);
  }
  options.table_bits = settings.table_bits;
  options.size = size;
  return GeneralModel(options);
}

struct ChunkHeader {
  uint64_t size = 0;
  uint64_t packed_size = 0;
  GeneralSettings settings;
};

std::string Encode(const ChunkHeader &header) {
  std::string out;
  AppendNumber(out, header.size);
  AppendNumber(out, header.packed_size);
  out += static_cast<char>(header.settings.code);
  out += static_cast<char>(header.settings.table_bits);
  for (size_t i = 0; i < kContextBytes; ++i) {
    uint32_t byte = 0;
    for (size_t bit = 0; bit < 8; ++bit) {
      byte |= uint32_t{header.settings.contexts[8 * i + bit]} << bit;
    }
    out += static_cast<char>(byte);
  }
  return out;
}

// Whether a chunk may be packed with these.
bool CanBeRead(const GeneralSettings &settings) {
  return settings.table_bits >= GeneralModel::kFewestTableBits &&
         settings.table_bits <= GeneralModel::kMostTableBits &&
         settings.contexts.any() &&
         (settings.contexts >> GeneralContexts().size()).none();
}

// kDataLoss for what Encode does not write.
absl::StatusOr<ChunkHeader> DecodeHeader(std::string_view bytes) {
  Decoder decoder = {.left = bytes};
  ChunkHeader header;
  header.size = decoder.Number();
  header.packed_size = decoder.Number();
  std::string_view rest = decoder.Bytes(2 + kContextBytes);
  if (!decoder.ok || !decoder.left.empty()) return Damaged();
  auto code = static_cast<uint8_t>(rest[0]);
  header.settings.table_bits = static_cast<uint8_t>(rest[1]);
  for (size_t i = 0; i < GeneralModel::kMostContexts; ++i) {
    auto byte = static_cast<uint8_t>(rest[2 + i / 8]);
    header.settings.contexts[i] = (byte >> (i % 8) & 1) != 0;
  }
  if (header.size == 0 || header.size > GeneralPackOptions::kMostChunk ||
      code >= kBranchCodes || !CanBeRead(header.settings)) {
    return Damaged();
  }
  header.settings.code = static_cast<BranchCode>(code);
  return header;
}

// Pieces from all over `bytes`, of `size` bytes together.
std::vector<uint8_t> Sample(std::span<const uint8_t> bytes, size_t size) {
  if (bytes.size() <= size) return {bytes.begin(), bytes.end()};
  constexpr size_t kPieces = 4;
  // Machine code and records often lie at multiples of this.
  constexpr size_t kGrain = 4096;
  size_t piece = std::max(size / kPieces / kGrain, size_t{1}) * kGrain;
  std::vector<uint8_t> sample;
  for (size_t i = 0; i < kPieces; ++i) {
    size_t at = bytes.size() / kPieces * i / kGrain * kGrain;
    std::span<const uint8_t> rest = bytes.subspan(at);
    rest = rest.first(std::min(piece, rest.size()));
    sample.insert(sample.end(), rest.begin(), rest.end());
  }
  return sample;
}

class Output {
 public:
  explicit Output(const bedrock::FileDescriptor &file) : file_(file) {}

  absl::Status Write(std::span<const uint8_t> data) {
    while (!data.empty()) {
      ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                         file_, data.data(), data.size(),
                                         static_cast<off_t>(size_)));
      size_ += count;
      data = data.subspan(count);
    }
    return absl::OkStatus();
  }
  uint64_t size() const { return size_; }

 private:
  const bedrock::FileDescriptor &file_;
  uint64_t size_ = 0;
};

// About what PackGeneral takes besides its bytes.
uint64_t MemoryFor(const GeneralSettings &settings) {
  // Of GeneralModel::Options::table_bits.
  constexpr uint64_t kForEachPlace = 64;
  return kForEachPlace << settings.table_bits;
}

// For PackInOrder.
class GeneralPacker {
 public:
  struct Part {
    std::vector<uint8_t> bytes;
    GeneralSettings settings = {};
    std::vector<uint8_t> packed = {};
  };

  GeneralPacker(Computing &computing, const Bytes &bytes,
                const GeneralPackOptions &options,
                const bedrock::FileDescriptor &out)
      : computing_(computing), bytes_(bytes), options_(options), output_(out) {}

  absl::StatusOr<std::optional<Part>> Read() {
    if (offset_ == bytes_.size()) return std::nullopt;
    uint64_t most =
        std::clamp(options_.chunk, size_t{1}, GeneralPackOptions::kMostChunk);
    Part part;
    part.bytes.resize(std::min(most, bytes_.size() - offset_));
    RETURN_IF_ERROR(bytes_.ReadAt(offset_, part.bytes));
    offset_ += part.bytes.size();
    return part;
  }

  co::Co<absl::Status> Pack(Part &part) {
    CO_RETURN_IF_ERROR(co_await ChooseSettings(part));
    co_return co_await computing_.Pack(MemoryFor(part.settings), [&] {
      part.packed = PackGeneral(part.bytes, part.settings);
    });
  }

  absl::Status Write(Part &part) {
    RETURN_IF_ERROR(
        output_.Write(bedrock::BlobOf(Encode({.size = part.bytes.size(),
                                              .packed_size = part.packed.size(),
                                              .settings = part.settings}))));
    return output_.Write(part.packed);
  }

  uint64_t size() const { return output_.size(); }

 private:
  co::Co<absl::Status> ChooseSettings(Part &part) {
    if (options_.settings.has_value()) {
      part.settings = *options_.settings;
      co_return absl::OkStatus();
    }
    std::vector<uint8_t> sample = Sample(part.bytes, options_.sample);
    // They are to take no more memory together than the chunk does.
    uint32_t table_bits =
        options_.most_table_bits - std::min(options_.most_table_bits, 2U);
    auto settings = [&](size_t code) {
      return UsualGeneralSettings(static_cast<BranchCode>(code), sample.size(),
                                  table_bits);
    };
    std::array<size_t, kBranchCodes> sizes = {};
    CO_RETURN_IF_ERROR(co_await computing_.PackEach(
        MemoryFor(settings(0)), sizes.size(), [&](size_t code) {
          sizes[code] = PackGeneral(sample, settings(code)).size();
        }));
    auto best = std::ranges::min_element(sizes) - sizes.begin();
    part.settings =
        UsualGeneralSettings(static_cast<BranchCode>(best), part.bytes.size(),
                             options_.most_table_bits);
    co_return absl::OkStatus();
  }

  Computing &computing_;
  const Bytes &bytes_;
  const GeneralPackOptions &options_;
  uint64_t offset_ = 0;
  Output output_;
};

struct PackedChunk {
  ChunkHeader header;
  // Where its bytes are in the file, and what they make in the object.
  uint64_t packed_at = 0;
  uint64_t at = 0;
};

class UnpackedGeneral : public Bytes {
 public:
  UnpackedGeneral(const Bytes &file, std::vector<PackedChunk> chunks,
                  uint64_t size, SharedBlocks &blocks)
      : file_(file),
        chunks_(std::move(chunks)),
        size_(size),
        blocks_(blocks),
        owner_(blocks_.NewOwner()) {}
  ~UnpackedGeneral() override { blocks_.Drop(owner_); }

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    // As Join reads its parts, which is proven (refold/core/proof).
    JoinedRead read = {.offset = offset, .left = out.size()};
    while (read.left != 0) {
      auto chunk =
          std::ranges::upper_bound(chunks_, read.offset, {}, &PackedChunk::at) -
          1;
      auto index = static_cast<uint64_t>(chunk - chunks_.begin());
      JoinedRead::Turn turn =
          read.Step(chunk->at, chunk->at + chunk->header.size);
      std::span<uint8_t> part = out.first(turn.count);
      if (!blocks_.Read(owner_, index, turn.from, part)) {
        std::vector<uint8_t> packed(chunk->header.packed_size);
        RETURN_IF_ERROR(file_.ReadAt(chunk->packed_at, packed));
        std::vector<uint8_t> block =
            UnpackGeneral(packed, chunk->header.size, chunk->header.settings);
        std::ranges::copy(
            std::span<const uint8_t>(block).subspan(turn.from, part.size()),
            part.begin());
        blocks_.Keep(owner_, index, std::move(block));
      }
      out = out.subspan(turn.count);
    }
    return absl::OkStatus();
  }

 private:
  const Bytes &file_;
  std::vector<PackedChunk> chunks_;
  uint64_t size_;
  SharedBlocks &blocks_;
  uint64_t owner_;
};

class GeneralDeepPack : public Function {
 public:
  std::string_view name() const override { return "general-deep-pack"; }
  uint32_t version() const override { return 1; }
  // The chunks that were made last.
  bool keeps_work() const override { return true; }
  bool is_deep() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) {
      return absl::DataLossError("a damaged recipe for a deep pack");
    }
    const Bytes &file = *inputs[0];
    std::vector<PackedChunk> chunks;
    uint64_t at = 0;
    uint64_t size = 0;
    while (at != file.size()) {
      std::array<uint8_t, kHeaderBytes> bytes;
      if (file.size() - at < bytes.size()) return Damaged();
      RETURN_IF_ERROR(file.ReadAt(at, bytes));
      at += bytes.size();
      ASSIGN_OR_RETURN(ChunkHeader header,
                       DecodeHeader(std::string(bytes.begin(), bytes.end())));
      if (header.packed_size > file.size() - at) return Damaged();
      chunks.push_back({.header = header, .packed_at = at, .at = size});
      at += header.packed_size;
      size += header.size;
    }
    return std::make_unique<UnpackedGeneral>(file, std::move(chunks), size,
                                             blocks_);
  }

 private:
  // Room for several chunks of the usual size: a file may be made from some
  // objects in turn, and each chunk takes hours to make.
  static constexpr uint64_t kMostKept = uint64_t{1} << 30;
  mutable SharedBlocks blocks_{kMostKept};
};

}  // namespace

std::vector<uint8_t> PackGeneral(std::span<const uint8_t> bytes,
                                 const GeneralSettings &settings) {
  std::vector<uint8_t> changed;
  if (settings.code != BranchCode::kNone) {
    changed.assign(bytes.begin(), bytes.end());
    ChangeBranches(settings.code, BranchForm::kPlace, changed);
    bytes = changed;
  }
  GeneralModel model = MakeModel(settings, bytes.size());
  BitCoder coder;
  for (uint8_t byte : bytes) {
    for (int i = 7; i >= 0; --i) {
      bool bit = (byte >> i & 1) != 0;
      coder.Code(bit, model.Foresee());
      model.Learn(bit);
    }
  }
  return coder.Finish();
}

std::vector<uint8_t> UnpackGeneral(std::span<const uint8_t> packed, size_t size,
                                   const GeneralSettings &settings) {
  GeneralModel model = MakeModel(settings, size);
  BitCoder coder(packed);
  while (model.bytes().size() < size) {
    model.Learn(coder.Code(false, model.Foresee()));
  }
  std::vector<uint8_t> bytes = model.Take();
  ChangeBranches(settings.code, BranchForm::kDistance, bytes);
  return bytes;
}

absl::StatusOr<uint64_t> WriteGeneralPack(Computing &computing,
                                          const Bytes &bytes,
                                          const GeneralPackOptions &options,
                                          const bedrock::FileDescriptor &out) {
  if (options.settings.has_value() && !CanBeRead(*options.settings)) {
    return absl::InvalidArgumentError("Settings that no deep pack may have");
  }
  GeneralPacker packer(computing, bytes, options, out);
  // A chunk and its model may take most of the memory.
  RETURN_IF_ERROR(PackInOrder(computing, /*at_a_time=*/1, packer));
  return packer.size();
}

std::unique_ptr<const Function> GeneralDeepPackFunction() {
  return std::make_unique<GeneralDeepPack>();
}

}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_pack.h"

#include <sys/types.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/bit_coder.h"
#include "refold/branch_step.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/general_model.h"
#include "refold/shared_blocks.h"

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

GeneralSettings ChooseSettings(std::span<const uint8_t> bytes,
                               const GeneralPackOptions &options) {
  if (options.settings.has_value()) return *options.settings;
  std::vector<uint8_t> sample = Sample(bytes, options.sample);
  // They run side by side, and are to take no more memory together than the
  // chunk does.
  uint32_t table_bits =
      options.most_table_bits - std::min(options.most_table_bits, 2U);
  std::array<size_t, kBranchCodes> sizes;
  {
    std::vector<std::jthread> threads;
    for (size_t i = 0; i < sizes.size(); ++i) {
      threads.emplace_back([&, i] {
        sizes[i] =
            PackGeneral(sample, UsualGeneralSettings(static_cast<BranchCode>(i),
                                                     sample.size(), table_bits))
                .size();
      });
    }
  }
  auto best = std::ranges::min_element(sizes) - sizes.begin();
  return UsualGeneralSettings(static_cast<BranchCode>(best), bytes.size(),
                              options.most_table_bits);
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

struct PackedChunk {
  ChunkHeader header;
  // Where its bytes are in the file, and what they make in the object.
  uint64_t packed_at = 0;
  uint64_t at = 0;
};

class UnpackedGeneral : public Bytes {
 public:
  UnpackedGeneral(std::shared_ptr<const Bytes> file,
                  std::vector<PackedChunk> chunks, uint64_t size,
                  std::shared_ptr<SharedBlocks> blocks)
      : file_(std::move(file)),
        chunks_(std::move(chunks)),
        size_(size),
        blocks_(std::move(blocks)),
        owner_(blocks_->NewOwner()) {}
  ~UnpackedGeneral() override { blocks_->Drop(owner_); }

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
      SharedBlocks::Block block = blocks_->Find(owner_, index);
      if (block == nullptr) {
        std::vector<uint8_t> packed(chunk->header.packed_size);
        RETURN_IF_ERROR(file_->ReadAt(chunk->packed_at, packed));
        block = std::make_shared<const std::vector<uint8_t>>(
            UnpackGeneral(packed, chunk->header.size, chunk->header.settings));
        blocks_->Keep(owner_, index, block);
      }
      JoinedRead::Turn turn =
          read.Step(chunk->at, chunk->at + chunk->header.size);
      std::ranges::copy(
          std::span<const uint8_t>(*block).subspan(turn.from, turn.count),
          out.begin());
      out = out.subspan(turn.count);
    }
    return absl::OkStatus();
  }

 private:
  std::shared_ptr<const Bytes> file_;
  std::vector<PackedChunk> chunks_;
  uint64_t size_;
  std::shared_ptr<SharedBlocks> blocks_;
  uint64_t owner_;
};

class GeneralDeepPack : public Function {
 public:
  std::string_view name() const override { return "general-deep-pack"; }
  uint32_t version() const override { return 1; }
  // The chunks that were made last.
  bool keeps_work() const override { return true; }
  bool is_deep() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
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
    return std::make_shared<UnpackedGeneral>(std::move(inputs[0]),
                                             std::move(chunks), size, blocks_);
  }

 private:
  // Room for several chunks of the usual size: a file may be made from some
  // objects in turn, and each chunk takes hours to make.
  static constexpr uint64_t kMostKept = uint64_t{1} << 30;
  std::shared_ptr<SharedBlocks> blocks_ =
      std::make_shared<SharedBlocks>(kMostKept);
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

absl::StatusOr<uint64_t> WriteGeneralPack(const Bytes &bytes,
                                          const GeneralPackOptions &options,
                                          const bedrock::FileDescriptor &out) {
  if (options.settings.has_value() && !CanBeRead(*options.settings)) {
    return absl::InvalidArgumentError("Settings that no deep pack may have");
  }
  Output output(out);
  size_t most =
      std::clamp(options.chunk, size_t{1}, GeneralPackOptions::kMostChunk);
  std::vector<uint8_t> chunk;
  for (uint64_t offset = 0; offset != bytes.size(); offset += chunk.size()) {
    chunk.resize(std::min<uint64_t>(most, bytes.size() - offset));
    RETURN_IF_ERROR(bytes.ReadAt(offset, chunk));
    GeneralSettings settings = ChooseSettings(chunk, options);
    std::vector<uint8_t> packed = PackGeneral(chunk, settings);
    RETURN_IF_ERROR(
        output.Write(bedrock::BlobOf(Encode({.size = chunk.size(),
                                             .packed_size = packed.size(),
                                             .settings = settings}))));
    RETURN_IF_ERROR(output.Write(packed));
  }
  return output.size();
}

std::shared_ptr<const Function> GeneralDeepPackFunction() {
  return std::make_shared<GeneralDeepPack>();
}

}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_functions.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/archive_7z.h"
#include "refold/block_decoder.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/spool.h"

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

std::string UnpackParameters(const Block &block, uint64_t size) {
  std::string parameters;
  AppendNumber(parameters, size);
  AppendCoder(parameters, block, block.coders[block.main_coder]);
  return parameters;
}

}  // namespace refold

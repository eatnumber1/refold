// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/block_decoder.h"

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

#include "absl/algorithm/container.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Bcj2.h"
#include "lzma_sdk/Bra.h"
#include "lzma_sdk/Delta.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/deflate_source.h"
#include "refold/lzma_source.h"
#include "refold/sdk.h"

namespace refold {
namespace {

constexpr size_t kBuffer = size_t{64} * 1024;

uint32_t LoadLittleEndian32(std::span<const uint8_t, 4> bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 |
         uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

class PpmdSource : public ByteSource {
 public:
  static absl::StatusOr<std::unique_ptr<ByteSource>> Create(
      PpmdProps props, uint64_t size, std::unique_ptr<ByteSource> packed) {
    std::unique_ptr<PpmdSource> source(new PpmdSource(size, std::move(packed)));
    if (!Ppmd7_Alloc(&source->model_, props.memory, SdkAllocator())) {
      return absl::ResourceExhaustedError(absl::StrCat(
          "No memory for a PPMd model of ", props.memory, " bytes"));
    }
    Ppmd7_Init(&source->model_, props.order);
    source->model_.rc.dec.Stream = &source->input_.interface;
    bool started = Ppmd7z_RangeDec_Init(&source->model_.rc.dec);
    RETURN_IF_ERROR(source->input_.status);
    if (!started) {
      return absl::DataLossError("Damaged start of a PPMd stream");
    }
    return source;
  }

  ~PpmdSource() override { Ppmd7_Free(&model_, SdkAllocator()); }

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    out = out.first(static_cast<size_t>(std::min<uint64_t>(out.size(), left_)));
    for (uint8_t &byte : out) {
      int symbol = Ppmd7z_DecodeSymbol(&model_);
      if (symbol < 0) return absl::DataLossError("Damaged PPMd stream");
      byte = static_cast<uint8_t>(symbol);
    }
    RETURN_IF_ERROR(input_.status);
    left_ -= out.size();
    return out.size();
  }

 private:
  // The packed bytes as the SDK reads them, one at a time.
  struct Input {
    // First, so that the SDK's pointer to it is a pointer to the whole.
    IByteIn interface;
    std::unique_ptr<ByteSource> packed;
    std::vector<uint8_t> buffer;
    size_t next = 0;
    size_t end = 0;
    // The SDK has no way to say that there are no more bytes.
    absl::Status status;
  };

  PpmdSource(uint64_t size, std::unique_ptr<ByteSource> packed)
      : left_(size),
        input_({.interface = {.Read = &ReadByte},
                .packed = std::move(packed),
                .buffer = std::vector<uint8_t>(kBuffer),
                .status = {}}) {
    Ppmd7_Construct(&model_);
  }

  static Byte ReadByte(IByteInPtr interface) {
    Input &input = *reinterpret_cast<Input *>(const_cast<IByteIn *>(interface));
    if (input.next == input.end) {
      if (!input.status.ok()) return 0;
      absl::StatusOr<size_t> count = input.packed->Read(input.buffer);
      input.status = count.status();
      if (!count.ok()) return 0;
      if (*count == 0) {
        input.status = absl::DataLossError("The PPMd stream ends too early");
        return 0;
      }
      input.next = 0;
      input.end = *count;
    }
    return input.buffer[input.next++];
  }

  uint64_t left_;
  Input input_;
  CPpmd7 model_;
};

// Undoes a filter in place. It converts the front of what it is given and
// returns how much that was: less than all where an instruction may go on in
// bytes that it has not seen.
using Filter = absl::AnyInvocable<size_t(std::span<uint8_t>)>;

class FilterSource : public ByteSource {
 public:
  FilterSource(Filter filter, std::unique_ptr<ByteSource> input)
      : filter_(std::move(filter)),
        input_(std::move(input)),
        buffer_(kBuffer) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (next_ == converted_) RETURN_IF_ERROR(Convert());
    size_t count = std::min(out.size(), converted_ - next_);
    absl::c_copy(std::span(buffer_).subspan(next_, count), out.begin());
    next_ += count;
    return count;
  }

 private:
  // Every converted byte is delivered: moves the rest to the front, fills up
  // and converts again.
  absl::Status Convert() {
    std::span<uint8_t> buffer = buffer_;
    size_t kept = filled_ - converted_;
    std::ranges::copy(buffer.subspan(converted_, kept), buffer.begin());
    ASSIGN_OR_RETURN(size_t count, ReadUpTo(*input_, buffer.subspan(kept)));
    filled_ = kept + count;
    next_ = 0;
    converted_ = filter_(buffer.first(filled_));
    // The end of the stream cuts an instruction: the encoder left it alone.
    if (converted_ == 0) converted_ = filled_;
    return absl::OkStatus();
  }

  Filter filter_;
  std::unique_ptr<ByteSource> input_;
  std::vector<uint8_t> buffer_;
  // [next_, converted_) is to be delivered, [converted_, filled_) to be
  // converted.
  size_t next_ = 0;
  size_t converted_ = 0;
  size_t filled_ = 0;
};

// `convert` is one of the SDK's converters: given data and the address of its
// first byte, it returns the end of what it converted.
template <typename Convert>
Filter BranchFilter(Convert convert, uint32_t start) {
  return [convert, address = start](std::span<uint8_t> data) mutable {
    size_t count = static_cast<size_t>(
        convert(data.data(), data.size(), address) - data.data());
    address += static_cast<uint32_t>(count);
    return count;
  };
}

absl::StatusOr<Filter> FilterOf(const Coder &coder) {
  std::span<const uint8_t> props = coder.props;
  if (coder.method == Method::kDelta && props.size() == 1) {
    unsigned distance = unsigned{props[0]} + 1;
    std::array<Byte, DELTA_STATE_SIZE> state{};
    return [state, distance](std::span<uint8_t> data) mutable {
      Delta_Decode(state.data(), distance, data.data(), data.size());
      return data.size();
    };
  }
  // Only these two may start at another address than 0.
  bool may_start =
      coder.method == Method::kArm64 || coder.method == Method::kRiscv;
  absl::Status unsupported = absl::UnimplementedError(
      absl::StrCat("Method ", MethodName(coder.method), " with ", props.size(),
                   " bytes of properties is not supported"));
  uint32_t start = 0;
  if (may_start && props.size() == 4) {
    start = LoadLittleEndian32(props.first<4>());
  } else if (!props.empty()) {
    return unsupported;
  }
  switch (coder.method) {
    case Method::kX86:
      return BranchFilter(
          [state = UInt32{Z7_BRANCH_CONV_ST_X86_STATE_INIT_VAL}](
              Byte *data, SizeT size, UInt32 address) mutable {
            return z7_BranchConvSt_X86_Dec(data, size, address, &state);
          },
          start);
    case Method::kArm64:
      return BranchFilter(z7_BranchConv_ARM64_Dec, start);
    case Method::kArm:
      return BranchFilter(z7_BranchConv_ARM_Dec, start);
    case Method::kArmThumb:
      return BranchFilter(z7_BranchConv_ARMT_Dec, start);
    case Method::kPowerPc:
      return BranchFilter(z7_BranchConv_PPC_Dec, start);
    case Method::kSparc:
      return BranchFilter(z7_BranchConv_SPARC_Dec, start);
    case Method::kIa64:
      return BranchFilter(z7_BranchConv_IA64_Dec, start);
    case Method::kRiscv:
      return BranchFilter(z7_BranchConv_RISCV_Dec, start);
    case Method::kCopy:
    case Method::kDelta:
    case Method::kLzma2:
    case Method::kLzma:
    case Method::kBcj2:
    case Method::kPpmd:
    case Method::kDeflate:
    case Method::kDeflate64:
    case Method::kBzip2:
    case Method::kAes:
      break;
  }
  return unsupported;
}

// Joins the four streams that BCJ2 splits x86 code into: the code, the targets
// of its calls and of its jumps, and which of them were taken out.
class Bcj2Source : public ByteSource {
 public:
  using Inputs = std::array<std::unique_ptr<ByteSource>, BCJ2_NUM_STREAMS>;

  Bcj2Source(uint64_t size, Inputs inputs)
      : left_(size), inputs_(std::move(inputs)) {
    absl::c_fill(buffers_, std::vector<uint8_t>(kBuffer));
    Bcj2Dec_Init(&decoder_);
  }

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    out = out.first(static_cast<size_t>(std::min<uint64_t>(out.size(), left_)));
    decoder_.dest = out.data();
    decoder_.destLim = std::to_address(out.end());
    while (decoder_.dest != decoder_.destLim) {
      RETURN_IF_ERROR(SdkStatus(Bcj2Dec_Decode(&decoder_), "BCJ2 stream"));
      // The state is the stream that the decoder is out of, if any.
      if (decoder_.state < BCJ2_NUM_STREAMS &&
          decoder_.dest != decoder_.destLim) {
        RETURN_IF_ERROR(Refill(decoder_.state));
      }
    }
    left_ -= out.size();
    return out.size();
  }

 private:
  absl::Status Refill(size_t stream) {
    std::span<uint8_t> buffer = buffers_[stream];
    ASSIGN_OR_RETURN(size_t count, ReadUpTo(*inputs_[stream], buffer));
    // The targets are 4 bytes each, and the decoder takes only whole ones.
    if (BCJ2_IS_32BIT_STREAM(stream)) count -= count % 4;
    if (count == 0) {
      return absl::DataLossError(
          absl::StrCat("BCJ2 stream ", stream, " ends too early"));
    }
    std::span<const uint8_t> filled = buffer.first(count);
    std::span(decoder_.bufs)[stream] = filled.data();
    std::span(decoder_.lims)[stream] = std::to_address(filled.end());
    return absl::OkStatus();
  }

  uint64_t left_;
  Inputs inputs_;
  std::array<std::vector<uint8_t>, BCJ2_NUM_STREAMS> buffers_;
  CBcj2Dec decoder_{};
};

absl::StatusOr<std::unique_ptr<ByteSource>> OpenCoder(
    const Block &block, const Coder &coder, PackedOpener open_packed) {
  size_t expected = coder.method == Method::kBcj2 ? BCJ2_NUM_STREAMS : 1;
  if (coder.inputs.size() != expected) {
    return absl::UnimplementedError(
        absl::StrCat(MethodName(coder.method), " with ", coder.inputs.size(),
                     " input streams is not supported"));
  }
  std::array<std::unique_ptr<ByteSource>, BCJ2_NUM_STREAMS> inputs;
  for (size_t i = 0; i < expected; ++i) {
    ASSIGN_OR_RETURN(inputs[i], OpenInput(block, coder.inputs[i], open_packed));
  }
  if (coder.method == Method::kCopy) return std::move(inputs[0]);
  if (coder.method == Method::kBcj2) {
    return std::make_unique<Bcj2Source>(coder.unpacked_size, std::move(inputs));
  }
  if (coder.method == Method::kPpmd) {
    ASSIGN_OR_RETURN(PpmdProps props, ParsePpmdProps(coder.props));
    return PpmdSource::Create(props, coder.unpacked_size, std::move(inputs[0]));
  }
  if (std::optional<LzmaFormat> format = LzmaFormatOf(coder)) {
    return LzmaSource::Create(*format, coder.props, coder.unpacked_size,
                              std::move(inputs[0]));
  }
  if (coder.method == Method::kDeflate) {
    return OpenWithZlib(std::move(inputs[0]));
  }
  if (coder.method == Method::kDeflate64) {
    return std::make_unique<DeflateSource>(
        DeflateFormat::kDeflate64, coder.unpacked_size, std::move(inputs[0]));
  }
  ASSIGN_OR_RETURN(Filter filter, FilterOf(coder));
  return std::make_unique<FilterSource>(std::move(filter),
                                        std::move(inputs[0]));
}

}  // namespace

absl::StatusOr<PpmdProps> ParsePpmdProps(std::span<const uint8_t> props) {
  if (props.size() != 5) {
    return absl::UnimplementedError("PPMd properties: unknown form");
  }
  PpmdProps parsed = {.order = props[0],
                      .memory = LoadLittleEndian32(props.subspan<1, 4>())};
  if (parsed.order < PPMD7_MIN_ORDER || parsed.order > PPMD7_MAX_ORDER ||
      parsed.memory < PPMD7_MIN_MEM_SIZE ||
      parsed.memory > PPMD7_MAX_MEM_SIZE) {
    return absl::UnimplementedError("PPMd properties: out of range");
  }
  return parsed;
}

std::string MethodName(Method method) {
  switch (method) {
    case Method::kCopy:
      return "Copy";
    case Method::kDelta:
      return "Delta";
    case Method::kArm64:
      return "ARM64";
    case Method::kRiscv:
      return "RISCV";
    case Method::kLzma2:
      return "LZMA2";
    case Method::kLzma:
      return "LZMA";
    case Method::kX86:
      return "BCJ";
    case Method::kBcj2:
      return "BCJ2";
    case Method::kPowerPc:
      return "PPC";
    case Method::kIa64:
      return "IA64";
    case Method::kArm:
      return "ARM";
    case Method::kArmThumb:
      return "ARMT";
    case Method::kSparc:
      return "SPARC";
    case Method::kPpmd:
      return "PPMD";
    case Method::kDeflate:
      return "Deflate";
    case Method::kDeflate64:
      return "Deflate64";
    case Method::kBzip2:
      return "BZip2";
    case Method::kAes:
      return "7zAES";
  }
  // A header holds any number.
  return absl::StrCat("0x", absl::Hex(static_cast<uint32_t>(method)));
}

std::string MethodNames(const Block &block) {
  return absl::StrJoin(block.coders, " ",
                       [](std::string *out, const Coder &coder) {
                         absl::StrAppend(out, MethodName(coder.method));
                       });
}

std::optional<LzmaFormat> LzmaFormatOf(const Coder &coder) {
  if (coder.method == Method::kLzma) return LzmaFormat::kLzma;
  if (coder.method == Method::kLzma2) return LzmaFormat::kLzma2;
  return std::nullopt;
}

std::optional<DeflateFormat> DeflateFormatOf(const Coder &coder) {
  if (coder.method == Method::kDeflate) return DeflateFormat::kDeflate;
  if (coder.method == Method::kDeflate64) return DeflateFormat::kDeflate64;
  return std::nullopt;
}

absl::StatusOr<uint64_t> DecoderMemory(const Block &block) {
  uint64_t memory = 0;
  for (const Coder &coder : block.coders) {
    if (std::optional<LzmaFormat> format = LzmaFormatOf(coder)) {
      ASSIGN_OR_RETURN(uint64_t dictionary,
                       LzmaDictionarySize(*format, coder.props));
      memory += std::min(dictionary, coder.unpacked_size);
    }
    if (std::optional<DeflateFormat> format = DeflateFormatOf(coder)) {
      memory += DeflateWindow(*format);
    }
    if (coder.method == Method::kPpmd) {
      ASSIGN_OR_RETURN(PpmdProps props, ParsePpmdProps(coder.props));
      memory += props.memory;
    }
  }
  return memory;
}

absl::StatusOr<std::unique_ptr<ByteSource>> OpenInput(
    const Block &block, size_t index, PackedOpener open_packed) {
  const CoderInput &input = block.inputs[index];
  if (input.coder.has_value()) {
    return OpenCoder(block, block.coders[*input.coder], open_packed);
  }
  return open_packed(index);
}

absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(
    const Block &block, PackedOpener open_packed) {
  return OpenCoder(block, block.coders[block.main_coder], open_packed);
}

absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(const Bytes &file,
                                                      const Block &block) {
  return OpenBlock(block, [&](size_t index) {
    const CoderInput &input = block.inputs[index];
    return std::make_unique<BytesSource>(file, input.offset, input.size);
  });
}

absl::StatusOr<std::unique_ptr<ByteSource>> OpenBlock(
    const bedrock::FileDescriptor &file, const Block &block) {
  return OpenBlock(block, [&](size_t index) {
    const CoderInput &input = block.inputs[index];
    return std::make_unique<FileSource>(file, input.offset, input.size);
  });
}

}  // namespace refold

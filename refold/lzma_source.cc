// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lzma_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Lzma2Dec.h"
#include "lzma_sdk/LzmaDec.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/sdk.h"

namespace refold {
namespace {

constexpr size_t kInputBuffer = size_t{256} * 1024;

// kNumLitStates of the SDK's LzmaDec.c: the decoder is in a lower state just
// after a literal, and in this or a higher one just after a match.
constexpr uint32_t kFirstMatchState = 7;

// kMatchSpecLenStart of the SDK's LzmaDec.c: a lower CLzmaDec::remainLen is
// the rest of a match, and this or a higher one is a mark.
constexpr uint32_t kFirstRemainLenMark = 274;

// The control byte of an LZMA2 chunk (Lzma2Dec.c's table of them).
constexpr uint8_t kLzma2StoredResetDictionary = 0x01;
constexpr uint8_t kLzma2Compressed = 0x80;
constexpr uint8_t kLzma2ResetState = 0xA0;
constexpr uint8_t kLzma2ResetDictionary = 0xE0;

// LzmaDec.c's LzmaProps_GetNumProbs: 1984 probabilities, and 0x300 for each
// setting of the literal context.
constexpr uint64_t kBaseProbabilities = 1984;
constexpr uint64_t kLiteralProbabilities = 0x300;

// Range, code, four distances, the state and the rest of a match, 4 bytes
// each, and the positions in the packed and the unpacked stream, 8 bytes each.
constexpr uint64_t kRegisterBytes = 8 * 4 + 2 * 8;

}  // namespace

absl::StatusOr<uint64_t> LzmaDictionarySize(LzmaFormat format,
                                            std::span<const uint8_t> props) {
  switch (format) {
    case LzmaFormat::kLzma: {
      CLzmaProps decoded;
      RETURN_IF_ERROR(
          SdkStatus(LzmaProps_Decode(&decoded, props.data(),
                                     static_cast<unsigned>(props.size())),
                    "LZMA properties"));
      return decoded.dicSize;
    }
    case LzmaFormat::kLzma2: {
      // The size as Lzma2Dec.c's LZMA2_DIC_SIZE_FROM_PROP gives it.
      if (props.size() != 1 || props[0] > 40) {
        return absl::UnimplementedError("LZMA2 properties: unknown form");
      }
      uint32_t prop = props[0];
      if (prop == 40) return std::numeric_limits<uint32_t>::max();
      return uint64_t{2 | (prop & 1)} << (prop / 2 + 11);
    }
  }
}

LzmaSource::LzmaSource(LzmaFormat format, uint64_t size, size_t window,
                       std::unique_ptr<ByteSource> packed,
                       std::span<CheckpointMeter> meters)
    : format_(format),
      size_(size),
      packed_(std::move(packed)),
      meters_(meters),
      window_size_(window),
      window_(new (std::nothrow) uint8_t[window]),
      input_(kInputBuffer){Lzma2Dec_CONSTRUCT(&decoder_)}

      LzmaSource::~LzmaSource() {
  Lzma2Dec_FreeProbs(&decoder_, SdkAllocator());
}

absl::StatusOr<std::unique_ptr<LzmaSource>> LzmaSource::Create(
    LzmaFormat format, std::span<const uint8_t> props, uint64_t size,
    std::unique_ptr<ByteSource> packed, std::span<CheckpointMeter> meters) {
  ASSIGN_OR_RETURN(uint64_t dictionary, LzmaDictionarySize(format, props));
  size_t window =
      static_cast<size_t>(std::clamp<uint64_t>(size, 1, dictionary));
  std::unique_ptr<LzmaSource> source(
      new LzmaSource(format, size, window, std::move(packed), meters));
  if (source->window_ == nullptr) {
    return absl::ResourceExhaustedError(
        absl::StrCat("No memory for a dictionary of ", window, " bytes"));
  }
  CLzma2Dec &decoder = source->decoder_;
  if (format == LzmaFormat::kLzma) {
    RETURN_IF_ERROR(
        SdkStatus(LzmaDec_AllocateProbs(&decoder.decoder, props.data(),
                                        static_cast<unsigned>(props.size()),
                                        SdkAllocator()),
                  "LZMA decoder"));
    source->chunk_left_ = size;
  } else {
    RETURN_IF_ERROR(
        SdkStatus(Lzma2Dec_AllocateProbs(&decoder, props[0], SdkAllocator()),
                  "LZMA2 decoder"));
  }
  decoder.decoder.dic = source->window_.get();
  decoder.decoder.dicBufSize = window;
  // It sets up the LZMA decoder within, which is all that LZMA uses.
  Lzma2Dec_Init(&decoder);
  return source;
}

absl::StatusOr<size_t> LzmaSource::Read(std::span<uint8_t> out) {
  CLzmaDec &lzma = decoder_.decoder;
  if (lzma.dicPos == window_size_) lzma.dicPos = 0;
  size_t begin = lzma.dicPos;
  size_t count = static_cast<size_t>(std::min<uint64_t>(
      std::min(out.size(), window_size_ - begin), size_ - position_));
  RETURN_IF_ERROR(DecodeUpTo(begin + count));
  std::span<const uint8_t> window =
      bedrock::SpanOf(window_.get(), window_size_);
  absl::c_copy(window.subspan(begin, count), out.begin());
  return count;
}

absl::Status LzmaSource::DecodeUpTo(size_t limit) {
  while (decoder_.decoder.dicPos < limit) {
    if (chunk_left_ == 0) RETURN_IF_ERROR(NextChunk());
    ASSIGN_OR_RETURN(bool progress, Step(limit));
    if (progress) continue;
    if (input_begin_ < input_end_) {
      return absl::DataLossError("The LZMA stream has an early end mark");
    }
    RETURN_IF_ERROR(Refill());
  }
  return absl::OkStatus();
}

size_t LzmaSource::StepLimit() const {
  if (meters_.empty() || chunk_stored_) {
    return std::numeric_limits<size_t>::max();
  }
  uint32_t rest = decoder_.decoder.remainLen;
  return rest > 0 && rest < kFirstRemainLenMark ? rest : 1;
}

absl::StatusOr<bool> LzmaSource::Step(size_t limit) {
  CLzmaDec &lzma = decoder_.decoder;
  size_t begin = lzma.dicPos;
  size_t most = static_cast<size_t>(
      std::min<uint64_t>(std::min(limit - begin, StepLimit()), chunk_left_));
  uint32_t old_state = state_resets_ ? 0 : lzma.state;
  uint32_t old_rep0 = lzma.reps[0];
  // Read now: a literal may take the place of this byte in the window.
  uint8_t matched =
      !meters_.empty() && old_state >= kFirstMatchState ? MatchedByte() : 0;
  std::span<const uint8_t> packed = input();
  SizeT used = packed.size();
  ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
  SRes result =
      format_ == LzmaFormat::kLzma
          ? LzmaDec_DecodeToDic(&lzma, begin + most, packed.data(), &used,
                                LZMA_FINISH_ANY, &status)
          : Lzma2Dec_DecodeToDic(&decoder_, begin + most, packed.data(), &used,
                                 LZMA_FINISH_ANY, &status);
  RETURN_IF_ERROR(SdkStatus(result, "LZMA stream"));
  input_begin_ += used;
  size_t made = lzma.dicPos - begin;
  if (made > 0 && !chunk_stored_) {
    ReportReads(old_state, old_rep0, matched, made);
  }
  position_ += made;
  if (made > 0 && !chunk_stored_ && state_resets_) {
    // The symbol was decoded from fresh probabilities, and has changed them.
    for (CheckpointMeter &meter : meters_) {
      meter.OnState(position_, StateBytes(true));
    }
    state_resets_ = false;
  }
  chunk_left_ -= made;
  return made > 0 || used > 0;
}

uint8_t LzmaSource::MatchedByte() const {
  const CLzmaDec &lzma = decoder_.decoder;
  size_t distance = lzma.reps[0];
  size_t back = lzma.dicPos >= distance ? 0 : window_size_;
  return bedrock::SpanOf(window_.get(),
                         window_size_)[lzma.dicPos + back - distance];
}

void LzmaSource::ReportReads(uint32_t old_state, uint32_t old_rep0,
                             uint8_t matched, uint64_t made) {
  const CLzmaDec &lzma = decoder_.decoder;
  bool literal = lzma.state < kFirstMatchState;
  // A literal just after a match is decoded with the byte that the match
  // would have copied next; any other literal reads no dictionary.
  if (literal && old_state < kFirstMatchState) return;
  uint32_t distance = literal ? old_rep0 : lzma.reps[0];
  // What a match made is what it read.
  std::span<const uint8_t> bytes =
      literal ? std::span<const uint8_t>(&matched, 1)
              : bedrock::SpanOf(window_.get(), window_size_)
                    .subspan(lzma.dicPos - made, made);
  for (CheckpointMeter &meter : meters_) {
    meter.OnRead(position_, distance, bytes);
  }
}

absl::Status LzmaSource::NextChunk() {
  // The decoder leaves a chunk only when it is called again after its last
  // byte. It gets no input, so it stops before the next header.
  SizeT used = 0;
  ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
  RETURN_IF_ERROR(SdkStatus(
      Lzma2Dec_DecodeToDic(&decoder_, decoder_.decoder.dicPos + 1,
                           input().data(), &used, LZMA_FINISH_ANY, &status),
      "LZMA2 chunk"));
  while (true) {
    std::span<const uint8_t> packed = input();
    used = packed.size();
    int parsed = Lzma2Dec_Parse(&decoder_, 1, packed.data(), &used, 0);
    input_begin_ += used;
    switch (parsed) {
      case LZMA2_PARSE_STATUS_NEW_BLOCK:
        // Every stream begins with a dictionary reset, which is no news.
        if (position_ > 0) ++resets_.dictionary;
        resets_.longest_run =
            std::max(resets_.longest_run, position_ - run_begin_);
        run_begin_ = position_;
        break;
      case LZMA2_PARSE_STATUS_NEW_CHUNK:
        chunk_left_ = decoder_.unpackSize;
        chunk_stored_ = decoder_.control < kLzma2Compressed;
        // A compressed chunk that resets the state begins with fresh
        // probabilities, and so does the first one after a stored chunk that
        // resets the dictionary. Any other chunk may go on from the old ones.
        for (CheckpointMeter &meter : meters_) {
          if (decoder_.control == kLzma2StoredResetDictionary ||
              decoder_.control >= kLzma2ResetDictionary) {
            meter.OnDictionaryReset(position_, StateBytes(false));
          } else if (decoder_.control >= kLzma2ResetState) {
            meter.OnState(position_, StateBytes(false));
          }
        }
        if (decoder_.control >= kLzma2ResetState) {
          state_resets_ = true;
          if (decoder_.control < kLzma2ResetDictionary) ++resets_.state;
        }
        return absl::OkStatus();
      case LZMA_STATUS_NEEDS_MORE_INPUT:
        RETURN_IF_ERROR(Refill());
        break;
      default:
        return absl::DataLossError(
            absl::StrCat("The LZMA2 stream ends or is damaged at byte ",
                         position_, " of ", size_));
    }
  }
}

absl::Status LzmaSource::Refill() {
  ASSIGN_OR_RETURN(size_t count, packed_->Read(input_));
  if (count == 0) {
    return absl::DataLossError(absl::StrCat("The packed stream ends at byte ",
                                            position_, " of ", size_));
  }
  input_begin_ = 0;
  input_end_ = count;
  return absl::OkStatus();
}

Lzma2Resets LzmaSource::resets() const {
  Lzma2Resets resets = resets_;
  resets.longest_run = std::max(resets.longest_run, position_ - run_begin_);
  return resets;
}

uint64_t LzmaSource::StateBytes(bool probabilities) const {
  const CLzmaProps &prop = decoder_.decoder.prop;
  uint64_t count = probabilities ? kBaseProbabilities + (kLiteralProbabilities
                                                         << (prop.lc + prop.lp))
                                 : 0;
  return count * sizeof(CLzmaProb) + kRegisterBytes;
}

}  // namespace refold

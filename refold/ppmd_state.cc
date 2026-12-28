// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/ppmd_state.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/span_of.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/core/encoding.h"

namespace refold {
namespace {

std::span<Byte> MemoryOf(const CPpmd7 &model) {
  return bedrock::SpanOf(model.Base, size_t{model.AlignOffset} + model.Size);
}

// Where a pointer into the memory points, or 0 for a null one: nothing begins
// at the very front of the memory but the text, which has its own pointer.
uint64_t PlaceOf(const CPpmd7 &model, const void *absl_nullable pointer) {
  return pointer == nullptr
             ? 0
             : static_cast<uint64_t>(static_cast<const Byte *>(pointer) -
                                     model.Base);
}

// The memory in use: the text, the units that were taken from the back, and
// between two more stretches that are free.
struct Used {
  uint64_t text_end;
  uint64_t units_begin;
  uint64_t low_end;
  uint64_t high_begin;
};

// Of a plain struct or array of the model.
template <typename Table>
std::span<uint8_t> BytesOfTable(Table &table) {
  return bedrock::SpanOf(reinterpret_cast<uint8_t *>(&table), sizeof(table));
}

void AppendBytes(std::string &out, std::span<const uint8_t> bytes) {
  out.append(bytes.begin(), bytes.end());
}

// Calls `use` with each table that changes as the model learns.
template <typename Model, typename Use>
void ForEachTable(Model &model, Use use) {
  use(model.FreeList);
  use(model.DummySee);
  use(model.See);
  use(model.BinSumm);
}

}  // namespace

void ClearPpmdMemory(CPpmd7 &model) { std::ranges::fill(MemoryOf(model), 0); }

void SavePpmdModel(const CPpmd7 &model, std::string &state) {
  for (uint64_t number :
       {PlaceOf(model, model.MinContext), PlaceOf(model, model.MaxContext),
        PlaceOf(model, model.FoundState), uint64_t{model.OrderFall},
        uint64_t{model.InitEsc}, uint64_t{model.PrevSuccess},
        uint64_t{model.MaxOrder}, uint64_t{model.HiBitsFlag},
        uint64_t{static_cast<uint32_t>(model.RunLength)},
        uint64_t{static_cast<uint32_t>(model.InitRL)},
        uint64_t{model.GlueCount}, uint64_t{model.rc.dec.Range},
        uint64_t{model.rc.dec.Code}, uint64_t{model.rc.dec.Low}}) {
    AppendNumber(state, number);
  }
  // A copy, as BytesOfTable gives bytes that can be written.
  CPpmd7 tables = model;
  ForEachTable(tables,
               [&](auto &table) { AppendBytes(state, BytesOfTable(table)); });
  Used used = {.text_end = PlaceOf(model, model.Text),
               .units_begin = PlaceOf(model, model.UnitsStart),
               .low_end = PlaceOf(model, model.LoUnit),
               .high_begin = PlaceOf(model, model.HiUnit)};
  std::span<const Byte> memory = MemoryOf(model);
  for (uint64_t number :
       {used.text_end, used.units_begin, used.low_end, used.high_begin}) {
    AppendNumber(state, number);
  }
  AppendBytes(state, memory.first(used.text_end));
  AppendBytes(
      state, memory.subspan(used.units_begin, used.low_end - used.units_begin));
  AppendBytes(state, memory.subspan(used.high_begin));
}

absl::Status RestorePpmdModel(Decoder &state, CPpmd7 &model) {
  absl::Status damaged = absl::DataLossError("A damaged checkpoint of PPMd");
  std::span<Byte> memory = MemoryOf(model);
  std::array<uint64_t, 3> places;
  for (uint64_t &place : places) place = state.Number();
  for (unsigned *absl_nonnull number :
       {&model.OrderFall, &model.InitEsc, &model.PrevSuccess, &model.MaxOrder,
        &model.HiBitsFlag}) {
    *number = state.Number32();
  }
  model.RunLength = static_cast<Int32>(state.Number32());
  model.InitRL = static_cast<Int32>(state.Number32());
  model.GlueCount = state.Number32();
  model.rc.dec.Range = state.Number32();
  model.rc.dec.Code = state.Number32();
  model.rc.dec.Low = state.Number32();
  ForEachTable(model, [&](auto &table) {
    std::span<uint8_t> bytes = BytesOfTable(table);
    std::string_view saved = state.Bytes(bytes.size());
    std::ranges::copy(saved, bytes.begin());
  });
  Used used = {.text_end = state.Number(),
               .units_begin = state.Number(),
               .low_end = state.Number(),
               .high_begin = state.Number()};
  // The largest thing that a place is of.
  constexpr uint64_t kUnit = 12;
  if (!state.ok || used.text_end > used.units_begin ||
      used.units_begin > used.low_end || used.low_end > used.high_begin ||
      used.high_begin > memory.size() ||
      std::ranges::any_of(places, [&](uint64_t place) {
        return place > memory.size() - kUnit;
      })) {
    return damaged;
  }
  auto pointer_to = [&](uint64_t place) -> void *absl_nullable {
    return place == 0 ? nullptr : memory.subspan(place).data();
  };
  model.MinContext = static_cast<CPpmd7_Context *>(pointer_to(places[0]));
  model.MaxContext = static_cast<CPpmd7_Context *>(pointer_to(places[1]));
  model.FoundState = static_cast<CPpmd_State *>(pointer_to(places[2]));
  model.Text = memory.subspan(used.text_end).data();
  model.UnitsStart = memory.subspan(used.units_begin).data();
  model.LoUnit = memory.subspan(used.low_end).data();
  model.HiUnit = memory.subspan(used.high_begin).data();
  for (std::span<Byte> stretch :
       {memory.first(used.text_end),
        memory.subspan(used.units_begin, used.low_end - used.units_begin),
        memory.subspan(used.high_begin)}) {
    std::string_view saved = state.Bytes(stretch.size());
    std::ranges::copy(saved, stretch.begin());
  }
  return state.ok ? absl::OkStatus() : damaged;
}

}  // namespace refold

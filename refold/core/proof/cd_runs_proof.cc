// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The record of a CD image (refold/cd_runs.h).
//
// Claim: a record is read as the sectors that it was written of, however many
// they are, and each part of a sector is looked for where it was put.
//
// By induction over the sectors, and then over the runs. Proved, for every
// value that there can be:
// - A run that takes a sector has it as its last one, and has those before it
//   as it had them. One that does not take it stays as it is.
// - A run comes back from its numbers, if writer and reader expect the same
//   frame. They do at the start, where that is 0, and it depends on nothing
//   but the runs before.
// - The places in the streams after some sectors and then one more are those
//   after all of them. So the reader, which goes there in one step, finds what
//   a writer that goes sector by sector has put there.
// That an address comes back from its frame is tested for every address there
// is (cd_runs_test.cc), that a number comes back from its bytes is proven in
// short_number_proof.cc, and that a sector comes back from its parts in
// cd_sector_proof.cc.
//
// Taken for granted: the loops in cd_image_split.cc write and read the bytes in
// one order, and find the run of a sector or a place, which its tests show.
#include <cstddef>
#include <cstdint>
#include <optional>

#include "refold/cd_runs.h"
#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"

namespace refold {
namespace {

CdRunKind AnyKind() {
  uint8_t kind = AnyByte();
  Assume(kind <= static_cast<uint8_t>(CdRunKind::kMode2Form2NoEdc));
  return static_cast<CdRunKind>(kind);
}

// One that the image can have: a frame of a kind without any is 0.
CdRun AnyRun() {
  CdRun run = {.kind = AnyKind(), .count = AnyNumber(), .frame = AnyNumber()};
  Assume(run.count != 0 && run.count <= kMaxCdSectors);
  if (HasFrame(run.kind)) {
    Assume(run.frame < kCdFrames && run.count <= kCdFrames - run.frame);
  } else {
    Assume(run.frame == 0);
  }
  return run;
}

void ProveStep() {
  CdRun run = AnyRun();
  Assume(run.count < kMaxCdSectors);
  CdRun before = run;
  CdRunKind kind = AnyKind();
  uint64_t frame = AnyNumber();
  if (HasFrame(kind)) {
    Assume(frame < kCdFrames);
  } else {
    Assume(frame == 0);
  }
  bool taken = run.Step(kind, frame);
  Check(run.kind == before.kind && run.frame == before.frame, "step");
  Check(run.count == before.count + (taken ? 1 : 0), "step");
  if (!taken) return;
  Check(kind == run.kind, "step");
  if (HasFrame(kind)) {
    Check(frame == run.frame + before.count, "step");
    Check(run.count <= kCdFrames - run.frame, "step");
  }
  ReachedPart("reached_step");
}

void ProveCode() {
  CdRun run = AnyRun();
  uint64_t expected = AnyNumber();
  Assume(expected <= uint64_t{1} << 61);
  std::optional<CdRun> back = DecodeCdRun(CodeCdRun(run, expected), expected);
  Check(back.has_value(), "decodes");
  if (!back.has_value()) return;
  Check(back->kind == run.kind, "same");
  Check(back->count == run.count, "same");
  Check(back->frame == run.frame, "same");
  ReachedPart("reached_code");
}

// With `kind` known, so are the sizes that the count is multiplied by.
void ProvePlaces(CdRunKind kind) {
  uint64_t count = AnyNumber();
  Assume(count < kMaxCdSectors);
  CdStreamBytes start = {AnyNumber(), AnyNumber(), AnyNumber(), AnyNumber()};
  CdStreamBytes sector = BytesOfSector(kind);
  CdStreamBytes before = After(start, kind, count);
  CdStreamBytes after = After(start, kind, count + 1);
  for (size_t i = 0; i < kCdStreams; ++i) {
    Check(after[i] == before[i] + sector[i], "places");
  }
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  // Each is of values of its own.
  switch (uint8_t part = refold::AnyByte(); part) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
      refold::ProvePlaces(static_cast<refold::CdRunKind>(part));
      break;
    case 8:
      refold::ProveStep();
      break;
    default:
      refold::ProveCode();
  }
  return 0;
}

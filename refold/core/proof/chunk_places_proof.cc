// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The numbers in the table of chunks (refold/chunk_places.h).
//
// Claims, for tables of any length: every chunk comes back from its numbers;
// what is accepted lies in the files, whatever the numbers are; packed bytes
// have no gap; and the list has the place of each group. By induction over the
// chunks: writer and reader agree on where the one before ended, for any end.
//
// Taken for granted: chunk_table.cc writes and reads the numbers in one order,
// which its tests show, as crux runs no system call.
#include <cstdint>
#include <optional>

#include "refold/chunk_places.h"
#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"

namespace refold {
namespace {

// Contents are shorter, as DistanceOf needs.
constexpr uint64_t kMostContents = uint64_t{1} << 63;

ChunkEnds AnyEnds() {
  return {
      .packed = AnyNumber(), .contents = AnyNumber(), .records = AnyNumber()};
}

// What is accepted is there.
bool Invariant(const ChunkEnds &before, const ChunkEnds &most) {
  return before.packed <= most.packed && before.contents <= most.contents &&
         before.records <= most.records;
}

void ProveAccepted() {
  ChunkEnds before = AnyEnds();
  ChunkEnds most = AnyEnds();
  std::optional<ChunkPlaces> read = PlacesOf(before, most,
                                             {.distance = AnyNumber(),
                                              .contents_size = AnyNumber(),
                                              .packed_size = AnyNumber(),
                                              .record_size = AnyNumber()});
  if (!read.has_value()) return;
  ChunkEnds ends = EndsOf(*read);
  Check(read->packed_offset == before.packed, "no-gap");
  Check(ends.packed > before.packed, "no-gap");
  Check(read->contents_offset <= ends.contents, "inside");
  Check(read->record_offset == before.records, "inside");
  Check(ends.records >= before.records, "inside");
  Check(Invariant(ends, most), "inside");
  ReachedPart("reached_accepted");
}

void ProveSame() {
  ChunkEnds before = AnyEnds();
  ChunkEnds most = AnyEnds();
  Assume(most.contents < kMostContents);
  Assume(Invariant(before, most));
  // As the writer has it from the packer.
  ChunkPlaces chunk = {.packed_offset = before.packed,
                       .packed_size = AnyNumber(),
                       .contents_offset = AnyNumber(),
                       .contents_size = AnyNumber(),
                       .record_offset = before.records,
                       .record_size = AnyNumber()};
  Assume(chunk.packed_size != 0);
  Assume(chunk.packed_size <= most.packed - before.packed);
  Assume(chunk.record_size <= most.records - before.records);
  Assume(chunk.contents_offset <= most.contents);
  Assume(chunk.contents_size <= most.contents - chunk.contents_offset);

  std::optional<ChunkPlaces> back =
      PlacesOf(before, most, NumbersOf(before, chunk));
  Check(back.has_value(), "accepted");
  if (!back.has_value()) return;
  Check(back->packed_offset == chunk.packed_offset, "same");
  Check(back->packed_size == chunk.packed_size, "same");
  Check(back->contents_offset == chunk.contents_offset, "same");
  Check(back->contents_size == chunk.contents_size, "same");
  Check(back->record_offset == chunk.record_offset, "same");
  Check(back->record_size == chunk.record_size, "same");
  Reached();
}

void ProveLayout() {
  uint64_t count = AnyNumber();
  uint64_t records_end = AnyNumber();
  uint64_t list_end = AnyNumber();
  std::optional<ChunkTableLayout> layout =
      LayoutOfChunks(count, records_end, list_end);
  if (!layout.has_value()) return;
  Check(records_end <= layout->groups_end, "parts");
  Check(layout->groups_end <= list_end, "parts");
  // Each chunk is in a group, and each group has a chunk.
  Check((layout->groups == 0) == (count == 0), "groups");
  if (count == 0) return;
  Check((count - 1) / kGroupChunks == layout->groups - 1, "groups");

  uint64_t index = AnyNumber();
  Assume(index >= 1);
  Assume(index < layout->groups);
  uint64_t place = PlaceInList(*layout, index);
  Check(place >= layout->groups_end, "in-the-list");
  Check(place <= list_end, "in-the-list");
  Check(list_end - place >= kGroupPlaceBytes, "in-the-list");
  ReachedPart("reached_layout");
}

}  // namespace
}  // namespace refold

int main() {
  // Each is of values of its own.
  switch (refold::AnyByte()) {
    case 0:
      refold::ProveAccepted();
      break;
    case 1:
      refold::ProveSame();
      break;
    default:
      refold::ProveLayout();
  }
  return 0;
}

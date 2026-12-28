// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores files in a better form than their own (DESIGN.md, "Recompression").
#ifndef REFOLD_RECOMPRESS_H_
#define REFOLD_RECOMPRESS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/container_plan.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/packed_objects.h"
#include "refold/store.h"

namespace refold {

// Whether `path` is that of a sheet, by its name, for RecompressDisc.
bool NamesDisc(std::string_view path);

struct StoredFile {
  // In the directory of the sheet.
  std::string name;
  ObjectId id;
  uint64_t size = 0;
  // What the sheet calls it, if it names it with the extension of another kind
  // of audio file (FindOtherForms).
  std::string named_as;
};

struct StoredDisc {
  // The sheet, the files that it names, and that of its subchannel data. Each
  // is an object of the store.
  std::vector<StoredFile> files;
  // Those that it names and that are not there, as it writes them, each once.
  std::vector<std::string> missing;
  // How many bytes the stored objects have that the files are made from. Those
  // that the store had before are counted too. Of a part that something normal
  // needs, its form in the deep archive is counted, though the store keeps the
  // normal one.
  uint64_t stored_bytes = 0;
  // How many bytes of the files were made again from those objects and found to
  // be the same. The others are stored as they are.
  uint64_t rebuilt_bytes = 0;
};

struct RecompressOptions {
  // A directory with room for what is made, in files without a name.
  std::string scratch;
  // Whether to only say what would be stored. The files are made again and
  // compared all the same, from what is in `scratch`.
  bool dry_run = false;
  // As in Store::AddRoot, for each file. Only what stays in the deep archive
  // gets a form of it: a file that is there as normal, or that something normal
  // is made from, gets a normal one, and so do all files that are stored with
  // it. A dry run says what the files would take in this mode if they were not
  // there.
  std::optional<Mode> mode = {};
  // How many bytes an archive and those inside it may unpack to, for
  // RecompressContainer and RecompressRar. What would be more stays packed.
  // nullopt is MostUnpacked (scratch.h).
  std::optional<uint64_t> most_unpacked = {};
  // Knows what the file before this one was packed to, for a dry run: a store
  // knows it of all of its files, and what is known here takes room in
  // `scratch`. From NewPackedObjects, for RecompressContainer and
  // RecompressRar.
  std::shared_ptr<PackedObjects> packed = nullptr;
};

std::shared_ptr<PackedObjects> NewPackedObjects();

// Stores the CD image that the sheet at `sheet_path` (.cue, .gdi or .ccd)
// describes: its sectors as a CHD, or by what they hold (cd_image_split.h) if
// that is smaller, and the subchannel data of a CloneCD image
// in a form of its own. The sheet is kept as it is, and so is each part of a
// file that a CHD cannot have. A form that is not smaller than what it is of is
// not used. The store proves that each file comes back byte for byte before it
// takes any of their recipes; the files themselves stay where they are.
//
// A disc that is refused leaves nothing in the store. If the store itself
// fails, or a file changes meanwhile, what was stored of the disc until then is
// left over.
//
// kInvalidArgument for what is no such sheet, and the errors of PlanDisc for a
// disc that no CHD can have.
absl::StatusOr<StoredDisc> RecompressDisc(Store &store,
                                          const std::string &sheet_path,
                                          const RecompressOptions &options);

struct StoredContainer {
  ObjectId id;
  uint64_t size = 0;
  // How many bytes the objects have that the file is made from, with their
  // recipes. It is `size` if that would be no less: the file is stored as it is
  // then. As in StoredDisc, of the deep archive.
  uint64_t stored_bytes = 0;
  // Those that no recipe makes, and their sizes: files may share some.
  std::vector<std::pair<ObjectId, uint64_t>> kept;
  // How many bytes had to be packed: not what the store has packed already.
  uint64_t packed_bytes = 0;
  // Whether it was only packed as a whole.
  bool is_of_no_kind = false;
  ContainerFacts facts;
};

// Stores the zip archive, the GameCube disc or the video at `path`.
//
// Of an archive: what its members unpack to, each in the
// best form for what it is, and what it takes to make the same archive of that.
// CD images, GameCube discs, videos and archives inside it are stored as they
// are outside of one.
// Of a damaged archive, what cannot be unpacked is kept as it is.
//
// Of a disc, as an image or as a GCZ: see gamecube_plan.h. One that no plan can
// be made for is stored as it is.
//
// Of a video, its H.264 or H.265 slices are stored in less than they take, and
// all else as it is.
//
// The store proves that the file comes back byte for byte before it takes any
// recipe, and a dry run compares the same; the file itself stays where it is.
//
// kInvalidArgument for what is none of them, but for the deep archive that is
// packed as a whole.
absl::StatusOr<StoredContainer> RecompressContainer(
    Store &store, const std::string &path, const RecompressOptions &options);

// Whether the file at `path` begins as a rar archive does.
absl::StatusOr<bool> IsRar(const std::string &path);

struct StoredRar {
  // Its volumes in their order, or the one file.
  std::vector<StoredFile> volumes;
  // Of all of them, and otherwise as in StoredContainer.
  uint64_t size = 0;
  uint64_t stored_bytes = 0;
  std::vector<std::pair<ObjectId, uint64_t>> kept;
  uint64_t packed_bytes = 0;
  ContainerFacts facts;
};

// The same of a rar archive. If `path` is that of one of its volumes, the
// others are found beside it by their names, and all of them are stored. What
// RAR 5 packed stays packed.
//
// kInvalidArgument for what is no rar archive, and kNotFound if a volume is
// missing between two others.
absl::StatusOr<StoredRar> RecompressRar(Store &store, const std::string &path,
                                        const RecompressOptions &options);

}  // namespace refold

#endif  // REFOLD_RECOMPRESS_H_

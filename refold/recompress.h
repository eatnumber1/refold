// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores files in a better form than their own (DESIGN.md, "Recompression").
#ifndef REFOLD_RECOMPRESS_H_
#define REFOLD_RECOMPRESS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/container_plan.h"
#include "refold/core/recipe.h"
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
  // that the store had before are counted too.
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
  // How many bytes an archive and those inside it may unpack to, for
  // RecompressZip and RecompressRar. What would be more stays packed. nullopt
  // is 1 GiB and 100 times the size of the archive.
  std::optional<uint64_t> most_unpacked = {};
};

// Stores the CD image that the sheet at `sheet_path` (.cue, .gdi or .ccd)
// describes: its sectors as a CHD, and the subchannel data of a CloneCD image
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

struct StoredZip {
  ObjectId id;
  uint64_t size = 0;
  // How many bytes the objects have that the archive is made from, with their
  // recipes. It is `size` if that would be no less: the archive is stored as it
  // is then.
  uint64_t stored_bytes = 0;
  ContainerFacts facts;
};

// Stores the zip archive at `path`: what its members unpack to, each in the
// best form for what it is, and what it takes to make the same archive of that.
// CD images and archives inside it are stored as they are outside of one.
// Of a damaged archive, what cannot be unpacked is kept as it is. The store
// proves that the archive comes back byte for byte before it takes any recipe,
// and a dry run compares the same; the archive itself stays where it is.
//
// kInvalidArgument for what is no zip archive.
absl::StatusOr<StoredZip> RecompressZip(Store &store, const std::string &path,
                                        const RecompressOptions &options);

// Whether the file at `path` begins as a rar archive does.
absl::StatusOr<bool> IsRar(const std::string &path);

struct StoredRar {
  // Its volumes in their order, or the one file.
  std::vector<StoredFile> volumes;
  // Of all of them, and otherwise as in StoredZip.
  uint64_t size = 0;
  uint64_t stored_bytes = 0;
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

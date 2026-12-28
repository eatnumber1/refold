// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The better forms of the files of a CD image: which files a sheet means, what
// is stored in their place, and how each is made from that. The files may lie
// in a directory or in an archive.
#ifndef REFOLD_DISC_FORMS_H_
#define REFOLD_DISC_FORMS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/planner.h"

namespace refold {

struct DiscFile {
  std::shared_ptr<const Bytes> bytes;
  ObjectId id;
};

struct FormPiece {
  uint64_t size = 0;
  enum class Source : uint8_t {
    // The file itself: there is nothing better.
    kFile,
    // The image that `chd` has, from `offset` on.
    kChd,
    // All that `subchannel` unpacks to.
    kSubchannel,
    // Another object that has the image, from `offset` on (contents.h).
    kImage,
  };
  Source source = Source::kFile;
  uint64_t offset = 0;
};

struct DiscForms {
  // Null if there is none, or it is not smaller than what it would replace.
  std::shared_ptr<const Bytes> chd;
  std::shared_ptr<const Bytes> subchannel;
  // Whether what the CHD has is nothing but samples of sound.
  bool is_all_sound = false;
  // The files that are made from those two, by their index in the names, each
  // as pieces from its first byte to its last.
  absl::flat_hash_map<size_t, std::vector<FormPiece>> files;
  // Those that the sheet names and that are not there, as it writes them, each
  // once.
  std::vector<std::string> missing;
  // What the sheet calls a file, if it names it with the extension of another
  // kind of audio file (FindOtherForms).
  absl::flat_hash_map<size_t, std::string> named_as;
};

// Reads the sheet that is the file `sheet` of `names`, which are those of its
// directory, and the files that it names. `open` is called once for each file
// that is read, the sheet first and then the others in the order of the sheet.
// `make_file` gives an empty file to its argument and returns what that wrote.
//
// kInvalidArgument for what is no such sheet, and the errors of PlanDisc for a
// disc that no CHD can have.
using FileMaker =
    absl::FunctionRef<absl::StatusOr<std::shared_ptr<const Bytes>>(
        absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)>)>;
absl::StatusOr<DiscForms> MakeDiscForms(
    size_t sheet, std::span<const std::string> names,
    absl::FunctionRef<absl::StatusOr<DiscFile>(size_t)> open,
    FileMaker make_file);

// What the files are made from, once it is in objects.
struct DiscObjects {
  std::optional<ObjectId> chd;
  std::optional<ObjectId> subchannel;
  std::optional<ObjectId> image;
};
// How the store makes a piece from them. nullopt for one that is only the file
// itself.
std::optional<Making> MakingOf(const FormPiece &piece,
                               const DiscObjects &objects);

}  // namespace refold

#endif  // REFOLD_DISC_FORMS_H_

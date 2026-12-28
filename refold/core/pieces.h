// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A container as a list of pieces that covers it from the first byte to the
// last (DESIGN.md, "Damaged and partly unreadable containers"): what a format
// has to provide for that, and the check that nothing it says is taken on
// trust.
#ifndef REFOLD_CORE_PIECES_H_
#define REFOLD_CORE_PIECES_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

// What a function makes an object from.
using Inputs = std::span<const Bytes *absl_nonnull const>;

// A pure function from objects to an object: what a recipe names. One name and
// version stand for the same output for good; another output needs a new
// version, and the old one stays.
class Function {
 public:
  Function() = default;
  virtual ~Function();
  Function(const Function &) = delete;
  Function &operator=(const Function &) = delete;

  virtual std::string_view name() const = 0;
  virtual uint32_t version() const = 0;
  // `parameters` are bytes in a form of the function's own. They and the inputs
  // may be damaged: that is an error here or in a read, never a crash. The
  // function and the inputs must outlive what this gives, but the list of them
  // and the parameters need not.
  virtual absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const = 0;
  // Whether what Open gives does work that it keeps for later reads, so that
  // several readers should share one.
  virtual bool keeps_work() const { return false; }
  // Whether a read may take any time, so that only an object of the deep
  // archive may be made by it.
  virtual bool is_deep() const { return false; }
};

// Opens it, and keeps the function and the inputs as long as what was opened.
// For those that still share them too.
absl::StatusOr<std::shared_ptr<const Bytes>> OpenKeeping(
    std::shared_ptr<const Function> function, std::string_view parameters,
    std::vector<std::shared_ptr<const Bytes>> inputs);

// How a piece is made: `function` of the parameters and the inputs.
struct Derivation {
  std::shared_ptr<const Function> function;
  std::string parameters;
  std::vector<std::shared_ptr<const Bytes>> inputs;
};

struct Piece {
  uint64_t size = 0;
  // Without one the piece is raw: the container's own bytes are stored.
  std::optional<Derivation> derivation;
  // Of a raw piece, why it is raw, for the report.
  absl::Status reason;
};

// How much of a container the pieces so far cover: always its first bytes.
struct Coverage {
  uint64_t size = 0;
  uint64_t covered = 0;

  // The next piece, right after the ones before it. False, and nothing is
  // covered, for one that has no bytes or more than are left.
  bool Step(uint64_t piece);
};

// Finds in containers of one format what can be stored in a better form.
class Splitter {
 public:
  Splitter() = default;
  virtual ~Splitter();
  Splitter(const Splitter &) = delete;
  Splitter &operator=(const Splitter &) = delete;

  // Pieces for `container`, in its order from its first byte on, none empty and
  // none beyond its end. A derived one may turn out wrong and pieces at the end
  // may be missing: CheckPieces makes those parts raw. So damage is no error,
  // only a container that cannot be read is.
  virtual absl::StatusOr<std::vector<Piece>> Split(
      std::shared_ptr<const Bytes> container) const = 0;
};

// Makes of `proposed`, what a Splitter answered, pieces that cover `container`
// exactly and of which each derived one was opened, read and found to be the
// container's own bytes. The others are raw, and raw neighbours with one reason
// are one piece. kInternal for a piece that is empty or beyond the end. `room`
// is as in Compare.
absl::StatusOr<std::vector<Piece>> CheckPieces(
    const std::shared_ptr<const Bytes> &container, std::vector<Piece> proposed,
    std::span<uint8_t> room);

}  // namespace refold

#endif  // REFOLD_CORE_PIECES_H_

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Objects of each function of normal mode, made of fake data, to count what
// their reads cost (refold/testonly/read_cost.h).
#ifndef REFOLD_TESTONLY_COST_FORMS_H_
#define REFOLD_TESTONLY_COST_FORMS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/jpeg_writer.h"
#include "refold/store.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/read_cost.h"

namespace refold {

// What a recipe names beside its function.
struct Made {
  std::string parameters;
  std::vector<std::string> inputs;
};

// What still breaks the rule. A form may only move up in this list.
enum class Known : uint8_t {
  kConstant,
  // To open the object, its whole index is read.
  kOpenGrows,
  // A read makes all that is before it. Opening costs the same.
  kReadGrows,
  // Both.
  kBothGrow,
};

struct Form {
  // Of the test.
  std::string_view name;
  // The function's, and its version.
  std::string_view function;
  // Makes an object that is `times` the same, or nearly.
  absl::StatusOr<Made> (*make)(size_t times);
  // Makes one or a few of the largest chunks that refold writes, with contents
  // that are not easy. Null if those of `make` are as large.
  absl::StatusOr<Made> (*make_whole)() = nullptr;
  Known known = Known::kConstant;
  // Of one whose index is read as a whole to open it: how many entries it has
  // for each of the `times`, and how many it may have at most.
  struct Index {
    uint64_t entries = 0;
    uint64_t most = 0;
  };
  Index index = {};
  // What a binary search in the object, and not in memory, adds to a read of
  // one that is 8 times as large.
  Cost search = {};
  // How much a read of these may take, some tenths more than it does. Sound
  // takes about 2 s for 1,200, and what misses the caches more, as rar4-pack,
  // 6 s for 650. 0 only for what has none, as its reads grow.
  uint64_t most_million_steps = 0;
  // How long the slowest of the reads that read_work_test has takes on one core
  // of the reference machine (docs/performance.md), by the times of FormWorks.
  // refold/testonly/benchmark.h compares other machines with it. 0 for one that
  // was not measured, or that is over too soon for it.
  double reference_seconds = 0;

  friend void PrintTo(const Form &form, std::ostream *out) {
    *out << form.function;
  }
};

std::span<const Form> CostForms();

// An archive that is packed again from contents which are made by a function
// too. A chunk of it needs several of theirs.
struct FormOnForm {
  // Of the test.
  std::string_view name;
  // The functions, and their versions.
  std::string_view below;
  absl::StatusOr<Made> (*make_below)() = nullptr;
  std::string_view function;
  // The first input is `contents`.
  absl::StatusOr<Made> (*make)(std::string_view contents) = nullptr;
  uint64_t most_million_steps = 0;

  friend void PrintTo(const FormOnForm &form, std::ostream *out) {
    *out << form.name;
  }
};
std::span<const FormOnForm> CostFormsOnForms();

// What packs any contents, to look for those that take the most.
struct CostPacker {
  // Of the test.
  std::string_view name;
  // The function's, and its version.
  std::string_view function;
};
std::span<const CostPacker> CostPackers();
// kNotFound for contents that the format is not for.
absl::StatusOr<Made> PackWith(const CostPacker &packer,
                              std::string_view contents);
// This file, which has so many pictures, in jpeg-pack. kInternal if one is left
// as it is.
absl::StatusOr<Made> JpegPackOf(const std::string &file, size_t pictures,
                                const JpegPackOptions &options);
// This picture so many times, in jpeg-scans, whose first input is the file for
// JpegPackOf.
absl::StatusOr<Made> JpegScansOf(const FakeJpeg &picture, size_t times,
                                 const JpegPackOptions &options);

// As AllFunctions, but in this process, where the same work takes the same
// number of steps. read_cost_meter_test has a function in a process of its own,
// too.
Functions FunctionsHere();

// Its name and its version.
std::string NameOf(const Function &function);
// The one of FunctionsHere with this name and version, or null.
const Function *FindFunction(std::string_view name);

std::vector<std::unique_ptr<const Bytes>> InputsOf(const Made &made);

}  // namespace refold

#endif  // REFOLD_TESTONLY_COST_FORMS_H_

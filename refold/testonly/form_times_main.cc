// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How long a machine takes for a read of the largest chunks of each function,
// on the made-up objects of read_work_test:
//
//   form_times make DIRECTORY    makes the objects, once
//   form_times time DIRECTORY    prints the processor time of a read of each
//
// The second needs nothing but the directory, so it runs on any machine.
#include <time.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

// Of an object's size, as in read_work_test.
constexpr std::array kPlaces = {0.1, 0.3, 0.5, 0.7, 0.9};
// Other programs only make a run slower, so the fastest counts.
constexpr int kRuns = 5;

absl::Status Write(const std::string &path, std::string_view bytes) {
  std::ofstream file(path, std::ios::binary);
  file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  file.close();
  if (!file) return absl::InternalError(absl::StrCat("Cannot write ", path));
  return absl::OkStatus();
}

std::string Read(const std::string &path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

// `below` makes the first input, if there is one.
absl::Status Save(const std::string &path, const Made &made) {
  RETURN_IF_ERROR(Write(absl::StrCat(path, ".parameters"), made.parameters));
  for (size_t i = 0; i < made.inputs.size(); ++i) {
    RETURN_IF_ERROR(Write(absl::StrCat(path, ".", i), made.inputs[i]));
  }
  return absl::OkStatus();
}

Made Load(const std::string &path) {
  Made made = {.parameters = Read(absl::StrCat(path, ".parameters")),
               .inputs = {}};
  for (size_t i = 0; std::filesystem::exists(absl::StrCat(path, ".", i)); ++i) {
    made.inputs.push_back(Read(absl::StrCat(path, ".", i)));
  }
  return made;
}

absl::Status Make(const std::string &directory) {
  for (const Form &form : CostForms()) {
    if (form.most_million_steps == 0) continue;
    ASSIGN_OR_RETURN(Made made, form.make_whole == nullptr ? form.make(1)
                                                           : form.make_whole());
    RETURN_IF_ERROR(Save(absl::StrCat(directory, "/", form.name), made));
  }
  for (const FormOnForm &form : CostFormsOnForms()) {
    std::string path = absl::StrCat(directory, "/", form.name);
    ASSIGN_OR_RETURN(Made below, form.make_below());
    RETURN_IF_ERROR(Save(absl::StrCat(path, ".below"), below));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> contents,
                     OpenOwning(*FindFunction(form.below), below.parameters,
                                InputsOf(below)));
    ASSIGN_OR_RETURN(std::string bytes, ReadAll(*contents));
    ASSIGN_OR_RETURN(Made made, form.make(bytes));
    RETURN_IF_ERROR(Save(path, made));
  }
  return absl::OkStatus();
}

double ProcessorSeconds() {
  timespec now{};
  ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
  return static_cast<double>(now.tv_sec) +
         1e-9 * static_cast<double>(now.tv_nsec);
}

// Of a read of one byte at `place`, by new readers, which have nothing at hand.
absl::StatusOr<double> TimeRead(const Made &made, std::string_view function,
                                const Made &made_below, std::string_view below,
                                double place) {
  std::vector<std::unique_ptr<const Bytes>> inputs = InputsOf(made);
  double start = ProcessorSeconds();
  if (!below.empty()) {
    ASSIGN_OR_RETURN(inputs[0],
                     OpenOwning(*FindFunction(below), made_below.parameters,
                                InputsOf(made_below)));
  }
  ASSIGN_OR_RETURN(
      std::unique_ptr<const Bytes> object,
      OpenOwning(*FindFunction(function), made.parameters, std::move(inputs)));
  std::array<uint8_t, 1> out{};
  auto offset =
      static_cast<uint64_t>(static_cast<double>(object->size()) * place);
  RETURN_IF_ERROR(object->ReadAt(offset, out));
  return ProcessorSeconds() - start;
}

absl::Status Time(const std::string &directory, std::string_view name,
                  std::string_view function, std::string_view below) {
  std::string path = absl::StrCat(directory, "/", name);
  Made made = Load(path);
  Made made_below;
  if (!below.empty()) made_below = Load(absl::StrCat(path, ".below"));
  std::array<double, kPlaces.size()> seconds{};
  for (size_t i = 0; i < kPlaces.size(); ++i) {
    ASSIGN_OR_RETURN(seconds.at(i), TimeRead(made, function, made_below, below,
                                             kPlaces.at(i)));
  }
  auto slowest = std::ranges::max_element(seconds);
  double place = kPlaces.at(static_cast<size_t>(slowest - seconds.begin()));
  double fastest = *slowest;
  double last = *slowest;
  for (int run = 1; run < kRuns; ++run) {
    ASSIGN_OR_RETURN(double again,
                     TimeRead(made, function, made_below, below, place));
    fastest = std::min(fastest, again);
    last = std::max(last, again);
  }
  std::cout << absl::StrFormat("%-28s %-20s %8.3f s, %8.3f s at most\n", name,
                               function, fastest, last)
            << std::flush;
  return absl::OkStatus();
}

absl::Status TimeAll(const std::string &directory) {
  for (const Form &form : CostForms()) {
    if (form.most_million_steps == 0) continue;
    RETURN_IF_ERROR(Time(directory, form.name, form.function, ""));
  }
  for (const FormOnForm &form : CostFormsOnForms()) {
    RETURN_IF_ERROR(Time(directory, form.name, form.function, form.below));
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char **argv) {
  std::span<char *> given = bedrock::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(given.begin(), given.end());
  absl::Status status = absl::InvalidArgumentError(
      "usage: form_times make DIRECTORY, or form_times time DIRECTORY");
  if (args.size() == 3 && args[1] == "make") status = refold::Make(args[2]);
  if (args.size() == 3 && args[1] == "time") status = refold::TimeAll(args[2]);
  if (status.ok()) return 0;
  std::cerr << status << "\n";
  return 1;
}

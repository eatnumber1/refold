// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How long a machine takes for a read of the largest chunks of each function,
// on the made-up objects of read_work_test:
//
//   time_forms make DIRECTORY [NAME...]    makes the objects, once
//   time_forms time DIRECTORY [NAME...]    prints the processor time of a read
//                                          of each, and how long that took
//
// Of all, or of these.
//
// The second needs nothing but the directory, so it runs on any machine.
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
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
#include "refold/testonly/form_times.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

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

// Whether it is one of these, or there are none.
bool IsWanted(std::string_view name, std::span<const std::string> names) {
  return names.empty() || absl::c_linear_search(names, name);
}

absl::Status Make(const std::string &directory,
                  std::span<const std::string> names) {
  for (const Form &form : CostForms()) {
    if (form.most_million_steps == 0 || !IsWanted(form.name, names)) continue;
    ASSIGN_OR_RETURN(Made made, form.make_whole == nullptr ? form.make(1)
                                                           : form.make_whole());
    RETURN_IF_ERROR(Save(absl::StrCat(directory, "/", form.name), made));
  }
  for (const FormOnForm &form : CostFormsOnForms()) {
    if (!IsWanted(form.name, names)) continue;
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

absl::Status Time(const std::string &directory, std::string_view name,
                  std::string_view function, std::string_view below) {
  std::string path = absl::StrCat(directory, "/", name);
  Made made = Load(path);
  Made made_below;
  if (!below.empty()) made_below = Load(absl::StrCat(path, ".below"));
  ASSIGN_OR_RETURN(ReadSeconds seconds,
                   TimeReads(made, function, made_below, below));
  std::cout
      << absl::StrFormat(
             "%-28s %-20s processor %8.3f s, %8.3f s at most, real %8.3f s\n",
             name, function, seconds.processor.front(),
             seconds.processor.back(), seconds.real)
      << std::flush;
  return absl::OkStatus();
}

absl::Status TimeAll(const std::string &directory,
                     std::span<const std::string> names) {
  for (const Form &form : CostForms()) {
    if (form.most_million_steps == 0 || !IsWanted(form.name, names)) continue;
    RETURN_IF_ERROR(Time(directory, form.name, form.function, ""));
  }
  for (const FormOnForm &form : CostFormsOnForms()) {
    if (!IsWanted(form.name, names)) continue;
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
      "usage: time_forms make DIRECTORY [NAME...], "
      "or time_forms time DIRECTORY [NAME...]");
  if (args.size() >= 3) {
    std::span<const std::string> names = std::span(args).subspan(3);
    if (args[1] == "make") status = refold::Make(args[2], names);
    if (args[1] == "time") status = refold::TimeAll(args[2], names);
  }
  if (status.ok()) return 0;
  std::cerr << status << "\n";
  return 1;
}

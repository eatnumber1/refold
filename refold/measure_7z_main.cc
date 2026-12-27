// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// measure_7z: how large an index of checkpoints into the 7z archives of a
// collection would be, and what decoding their blocks whole costs. It only
// reads the archives. README.md says how to run it.

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_7z.h"
#include "refold/archive_paths.h"
#include "refold/measure.h"

ABSL_FLAG(std::vector<std::string>, spacing,
          std::vector<std::string>({"4MiB", "16MiB", "64MiB", "256MiB"}),
          "distances between checkpoints to measure, in unpacked bytes");
ABSL_FLAG(std::string, json, "",
          "a new file to write one line of JSON for each block to; it holds "
          "the archives' names, which the summary does not");

namespace refold {
namespace {

constexpr int kMeasuredAll = 0;
constexpr int kSomeNotMeasured = 1;
constexpr int kBadUsage = 2;

absl::StatusOr<std::vector<uint64_t>> ParseSpacings(
    std::span<const std::string> texts) {
  if (texts.empty()) return absl::InvalidArgumentError("--spacing is empty");
  std::vector<uint64_t> spacings;
  for (const std::string &text : texts) {
    ASSIGN_OR_RETURN(uint64_t spacing, ParseSize(text));
    // One spacing may be written in two ways, and is measured once.
    if (!absl::c_linear_search(spacings, spacing)) spacings.push_back(spacing);
  }
  return spacings;
}

// Measures archives one after another, and keeps the results.
class Run {
 public:
  Run(std::vector<uint64_t> spacings,
      std::optional<bedrock::FileDescriptor> json,
      const bedrock::TerminationFlag &stop)
      : spacings_(std::move(spacings)),
        json_(std::move(json)),
        stop_(stop),
        summary_(spacings_) {}

  // Fails only if a result cannot be written; an archive that cannot be
  // measured is a result.
  absl::Status Measure(const std::string &path) {
    absl::FPrintF(stderr, "%s\n", bedrock::EscapeBytes(path));
    summary_.AddArchive();
    absl::StatusOr<bedrock::FileDescriptor> file =
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, path, O_RDONLY);
    if (!file.ok()) return FailArchive(path, file.status());
    absl::StatusOr<Archive7z> archive = ReadArchive7z(*file);
    if (!archive.ok()) return FailArchive(path, archive.status());
    for (size_t i = 0; i < archive->blocks.size() && !stop_.IsSet(); ++i) {
      RETURN_IF_ERROR(MeasureOne(path, *file, i, archive->blocks[i]));
    }
    return absl::OkStatus();
  }

  // Something that was to be searched for archives could not be.
  void AddUnsearched(const absl::Status &status) {
    absl::FPrintF(stderr, "  not searched: %s\n", status.ToString());
    summary_.AddFailure(status);
    failed_ = true;
  }

  bool failed() const { return failed_; }
  const Summary &summary() const { return summary_; }

 private:
  absl::Status MeasureOne(std::string_view path,
                          const bedrock::FileDescriptor &file, size_t index,
                          const absl::StatusOr<Block> &block) {
    if (!block.ok()) {
      summary_.AddFailure(block.status());
      return Fail(block.status(), FailureJson(path, index, block.status()));
    }
    absl::StatusOr<BlockReport> report =
        MeasureBlock(file, *block, spacings_, stop_);
    // The block is not measured, but nothing is wrong with it.
    if (absl::IsCancelled(report.status())) return absl::OkStatus();
    if (!report.ok()) {
      summary_.AddFailure(*block, report.status());
      return Fail(report.status(), FailureJson(path, index, report.status()));
    }
    summary_.AddBlock(*report);
    return WriteJson(BlockJson(path, index, *report));
  }

  absl::Status FailArchive(std::string_view path, const absl::Status &status) {
    summary_.AddFailure(status);
    return Fail(status, FailureJson(path, status));
  }

  absl::Status Fail(const absl::Status &status, std::string_view json) {
    absl::FPrintF(stderr, "  not measured: %s\n", status.ToString());
    failed_ = true;
    return WriteJson(json);
  }

  absl::Status WriteJson(std::string_view line) {
    if (!json_.has_value()) return absl::OkStatus();
    std::string text = absl::StrCat(line, "\n");
    std::string_view rest = text;
    while (!rest.empty()) {
      ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::write(
                                         *json_, rest.data(), rest.size()));
      rest.remove_prefix(count);
    }
    return absl::OkStatus();
  }

  std::vector<uint64_t> spacings_;
  std::optional<bedrock::FileDescriptor> json_;
  const bedrock::TerminationFlag &stop_;
  Summary summary_;
  bool failed_ = false;
};

absl::StatusOr<std::optional<bedrock::FileDescriptor>> CreateJson(
    const std::string &path) {
  if (path.empty()) return std::nullopt;
  // O_EXCL: hours of an earlier run's results are not overwritten.
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                   O_WRONLY | O_CREAT | O_EXCL, 0644);
}

// Measures what `arguments` name until it is done or `stop` is set. Fails only
// if a result cannot be written.
absl::Status MeasureAll(std::span<char *const> arguments,
                        const bedrock::TerminationFlag &stop, Run &run) {
  for (std::string_view argument : arguments) {
    ArchivePaths found = FindArchives(argument, stop);
    for (const absl::Status &error : found.errors) run.AddUnsearched(error);
    for (const std::string &path : found.paths) {
      if (stop.IsSet()) return absl::OkStatus();
      RETURN_IF_ERROR(run.Measure(path));
    }
  }
  return absl::OkStatus();
}

bool Print(std::string_view text) {
  return absl::PrintF("%s", text) >= 0 && std::fflush(stdout) == 0;
}

int Main(std::span<char *const> arguments) {
  absl::StatusOr<std::vector<uint64_t>> spacings =
      ParseSpacings(absl::GetFlag(FLAGS_spacing));
  if (!spacings.ok() || arguments.empty()) {
    absl::FPrintF(stderr, "measure_7z: %s\n",
                  spacings.ok() ? "no archive or directory is named"
                                : spacings.status().ToString());
    return kBadUsage;
  }
  absl::StatusOr<std::optional<bedrock::FileDescriptor>> json =
      CreateJson(absl::GetFlag(FLAGS_json));
  if (!json.ok()) {
    absl::FPrintF(stderr, "measure_7z: --json: %s\n", json.status().ToString());
    return kBadUsage;
  }

  // Ctrl-C ends the run early with a summary of what was measured.
  bedrock::TerminationFlag stop;
  bedrock::TerminationSignals signals =
      bedrock::TerminationSignals::Install(stop);
  Run run(*std::move(spacings), *std::move(json), stop);
  // Whatever ends the run, what it has measured is printed: it may be hours.
  absl::Status measured = MeasureAll(arguments, stop, run);
  if (!measured.ok()) {
    absl::FPrintF(stderr, "measure_7z: --json: %s\n", measured.ToString());
  }
  bool stopped = stop.IsSet() || !measured.ok();
  if (!Print(absl::StrCat(
          run.summary().Markdown(),
          stopped ? "\nThe run was stopped before the end.\n" : ""))) {
    absl::FPrintF(stderr, "measure_7z: the summary could not be written\n");
    return kSomeNotMeasured;
  }
  return stopped || run.failed() ? kSomeNotMeasured : kMeasuredAll;
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  absl::SetProgramUsageMessage(
      "measures checkpoint indexes of 7z archives\n"
      "usage: measure_7z [--spacing=SIZE,...] [--json=FILE] "
      "ARCHIVE_OR_DIRECTORY...");
  std::vector<char *> arguments = absl::ParseCommandLine(argc, argv);
  return refold::Main(std::span<char *const>(arguments).subspan(1));
}

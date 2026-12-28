// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// measure_7z: what refold has to know of a collection of archives, in one
// pass over them: what decoding costs, how large indexes of checkpoints would
// be, and what the archives hold. It only reads them. README.md says how to run
// it.

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/escape.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_paths.h"
#include "refold/computing.h"
#include "refold/hash.h"
#include "refold/journal.h"
#include "refold/measure.h"
#include "refold/memory_budget.h"
#include "refold/summary.h"
#include "refold/survey.h"
#include "refold/survey_disc.h"

ABSL_FLAG(std::vector<std::string>, spacing,
          std::vector<std::string>({"4MiB", "16MiB", "32MiB", "64MiB", "128MiB",
                                    "256MiB", "1GiB"}),
          "distances between checkpoints to measure, in unpacked bytes");
ABSL_FLAG(std::string, json, "",
          "the file of the records, which hold the archives' names as the "
          "summary does not; a run goes on from what is in it");
ABSL_FLAG(std::string, paths_from, "",
          "a file of more archives and directories, each path ended by a NUL");
ABSL_FLAG(std::string, sets_from, "",
          "a file of rar archives in several volumes and of loose CD images: "
          "the path of each volume, or of each sheet and image, ended by a "
          "NUL, and each set of them by one more");
ABSL_FLAG(int, jobs, 1, "how many archives to measure at the same time");
ABSL_FLAG(std::string, memory, "4GiB",
          "about how much memory all the jobs may take together");
ABSL_FLAG(std::string, spool_dir, "/var/tmp",
          "where archives inside archives are unpacked to, in files without "
          "names");
ABSL_FLAG(std::string, spool_limit, "4GiB",
          "how much each job may unpack there at a time");

namespace refold {
namespace {

constexpr int kMeasuredAll = 0;
constexpr int kSomeNotMeasured = 1;
constexpr int kBadUsage = 2;

struct Settings {
  std::vector<uint64_t> spacings;
  uint64_t memory = 0;
  uint64_t spool_limit = 0;
  size_t jobs = 1;
  std::vector<std::string> paths;
  // The volumes of one archive each, or the files of one CD image.
  std::vector<std::vector<std::string>> sets;
};

std::string_view BaseName(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

// Whether `a` comes before `b`, with digits in them compared as numbers.
bool IsBefore(std::string_view a, std::string_view b) {
  auto take_number = [](std::string_view &text) {
    size_t zeros = std::min(text.find_first_not_of('0'), text.size());
    text.remove_prefix(zeros);
    size_t size = std::min(text.find_first_not_of("0123456789"), text.size());
    std::string_view number = text.substr(0, size);
    text.remove_prefix(size);
    return std::pair(number.size(), number);
  };
  while (!a.empty() && !b.empty()) {
    if (absl::ascii_isdigit(static_cast<unsigned char>(a.front())) &&
        absl::ascii_isdigit(static_cast<unsigned char>(b.front()))) {
      auto number = take_number(a);
      auto other = take_number(b);
      if (number != other) return number < other;
      continue;
    }
    if (a.front() != b.front()) return a.front() < b.front();
    a.remove_prefix(1);
    b.remove_prefix(1);
  }
  return a.size() < b.size();
}

absl::StatusOr<std::string> ReadText(const std::string &file) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor fd,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, file, O_RDONLY));
  return bedrock::ReadAll(fd);
}

absl::StatusOr<Settings> ReadSettings(std::span<char *const> arguments) {
  Settings settings;
  for (const std::string &text : absl::GetFlag(FLAGS_spacing)) {
    ASSIGN_OR_RETURN(uint64_t spacing, ParseSize(text));
    settings.spacings.push_back(spacing);
  }
  if (settings.spacings.empty()) {
    return absl::InvalidArgumentError("--spacing is empty");
  }
  // One spacing may be written in two ways, and is measured once.
  absl::c_sort(settings.spacings);
  auto repeated = std::ranges::unique(settings.spacings);
  settings.spacings.erase(repeated.begin(), repeated.end());
  ASSIGN_OR_RETURN(settings.memory, ParseSize(absl::GetFlag(FLAGS_memory)));
  ASSIGN_OR_RETURN(settings.spool_limit,
                   ParseSize(absl::GetFlag(FLAGS_spool_limit)));
  if (absl::GetFlag(FLAGS_jobs) < 1) {
    return absl::InvalidArgumentError("--jobs is less than 1");
  }
  settings.jobs = static_cast<size_t>(absl::GetFlag(FLAGS_jobs));
  settings.paths.assign(arguments.begin(), arguments.end());
  if (std::string file = absl::GetFlag(FLAGS_paths_from); !file.empty()) {
    ASSIGN_OR_RETURN(std::string text, ReadText(file));
    std::vector<std::string> more =
        absl::StrSplit(text, '\0', absl::SkipEmpty());
    settings.paths.insert(settings.paths.end(), more.begin(), more.end());
  }
  if (std::string file = absl::GetFlag(FLAGS_sets_from); !file.empty()) {
    ASSIGN_OR_RETURN(std::string text, ReadText(file));
    constexpr std::string_view kEnd("\0\0", 2);
    // Without it, a list of single paths would be taken for one archive.
    if (!absl::EndsWith(text, kEnd)) {
      return absl::InvalidArgumentError(
          "--sets_from does not end with two NULs");
    }
    for (std::string_view set : absl::StrSplit(text, kEnd, absl::SkipEmpty())) {
      std::vector<std::string> volumes =
          absl::StrSplit(set, '\0', absl::SkipEmpty());
      // Those of old versions are only told apart by their names. The
      // directories do not matter: they may be on different disks.
      absl::c_stable_sort(volumes,
                          [](const std::string &a, const std::string &b) {
                            if (IsBefore(BaseName(a), BaseName(b))) return true;
                            if (IsBefore(BaseName(b), BaseName(a)))
                              return false;
                            return a < b;
                          });
      auto twice = std::ranges::unique(volumes);
      volumes.erase(twice.begin(), twice.end());
      settings.sets.push_back(std::move(volumes));
    }
  }
  if (settings.paths.empty() && settings.sets.empty() &&
      absl::GetFlag(FLAGS_json).empty()) {
    return absl::InvalidArgumentError("no archive or directory is named");
  }
  return settings;
}

// Measures archives on several threads, and keeps the records.
class Run {
 public:
  // The arguments must outlive it.
  Run(const MeasureOptions &options, Journal &journal,
      bedrock::TerminationFlag &stop)
      : options_(options), journal_(journal), stop_(stop) {}

  // Until all the archives are done, `stop` is set, or a record cannot be
  // written, which is the error.
  absl::Status Measure(const Settings &settings) {
    std::vector<std::vector<std::string>> archives = settings.sets;
    // A volume that is also found by itself is not measured alone.
    absl::flat_hash_set<std::pair<uint64_t, uint64_t>> in_sets;
    auto identity = [](const std::string &path) {
      absl::StatusOr<struct stat> stat =
          bedrock::syscalls::fstatat(bedrock::DirFd::kCwd, path, 0);
      return stat.ok()
                 ? std::pair<uint64_t, uint64_t>(stat->st_dev, stat->st_ino)
                 : std::pair<uint64_t, uint64_t>();
    };
    for (const std::vector<std::string> &set : settings.sets) {
      for (const std::string &volume : set) in_sets.insert(identity(volume));
    }
    in_sets.erase(std::pair<uint64_t, uint64_t>());
    for (const std::string &path : settings.paths) {
      ArchivePaths found = FindArchives(path, stop_);
      for (std::string &one : found.paths) {
        if (!in_sets.empty() && in_sets.contains(identity(one))) continue;
        archives.push_back({std::move(one)});
      }
      for (const absl::Status &error : found.errors) {
        RETURN_IF_ERROR(journal_.AddFailure(bedrock::EscapeBytes(path),
                                            FailureRecord(error)));
      }
      if (found.errors.empty()) {
        RETURN_IF_ERROR(journal_.ClearFailure(bedrock::EscapeBytes(path)));
      }
    }
    std::atomic<size_t> next = 0;
    std::atomic<size_t> done = 0;
    auto work = [&]() {
      while (!stop_.IsSet()) {
        size_t index = next.fetch_add(1);
        if (index >= archives.size()) return;
        absl::Status status =
            MeasureOne(archives[index], index < settings.sets.size());
        if (absl::IsCancelled(status)) return;
        if (!status.ok()) {
          absl::MutexLock lock(mutex_);
          status_.Update(status);
          stop_.Set();
          return;
        }
        // Without the name: this goes where the summary goes.
        absl::FPrintF(stderr, "%d of %d archives\n", done.fetch_add(1) + 1,
                      archives.size());
      }
    };
    ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing,
                     Computing::Create(settings.jobs));
    RETURN_IF_ERROR(computing->Run(computing->PackEach(
        /*memory=*/0, settings.jobs, [&](size_t) { work(); })));
    absl::MutexLock lock(mutex_);
    return status_;
  }

 private:
  // The archive goes by the name of its first volume, but not by that alone:
  // the volume may have a record of its own.
  absl::Status MeasureOne(std::span<const std::string> volumes, bool is_set) {
    FileVersion version = {.path = bedrock::EscapeBytes(volumes.front())};
    if (volumes.size() > 1) {
      absl::StrAppend(&version.path, " and ", volumes.size() - 1,
                      " more volumes");
    }
    bool is_disc = is_set && absl::c_any_of(volumes, [](std::string_view path) {
                     return IsNamedLikeDiscFile(BaseName(path));
                   });
    if (is_disc) {
      // One image may be in several sets, each with another sheet.
      Blake3 paths;
      for (const std::string &path : volumes) {
        paths.Update(bedrock::BlobOf(path));
        paths.Update(bedrock::BlobOf(std::string_view("\0", 1)));
      }
      absl::StrAppend(&version.path, " (", paths.Hex(), ")");
    }
    auto add_failure = [&](const absl::Status &status) {
      Json record = FailureRecord(status);
      if (is_disc) record["format"] = kLooseFormat;
      return journal_.AddFailure(version.path, record);
    };
    std::vector<bedrock::FileDescriptor> files;
    for (const std::string &path : volumes) {
      absl::StatusOr<bedrock::FileDescriptor> file =
          // Without O_NONBLOCK, a FIFO would keep it waiting for a writer.
          bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                    O_RDONLY | O_NONBLOCK);
      if (!file.ok()) {
        return add_failure(file.status());
      }
      ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(*file));
      if (!S_ISREG(stat.st_mode)) {
        return add_failure(absl::InvalidArgumentError("Not a regular file"));
      }
      version.size += static_cast<uint64_t>(stat.st_size);
      int64_t modified_ns =
          absl::ToInt64Nanoseconds(absl::DurationFromTimespec(stat.st_mtim));
      version.modified_ns = files.empty()
                                ? modified_ns
                                : std::max(version.modified_ns, modified_ns);
      files.push_back(*std::move(file));
    }
    std::vector<const bedrock::FileDescriptor *> pointers;
    for (const bedrock::FileDescriptor &file : files) pointers.push_back(&file);
    if (journal_.IsFinished(version)) return absl::OkStatus();
    auto find_block = [&](size_t block) {
      absl::StatusOr<Json> found = journal_.FindBlock(version, block);
      bedrock::LogIfFailed(found, "A block is measured again");
      return found.value_or(Json());
    };
    auto on_block = [&](size_t block, const Json &one) {
      return journal_.AddBlock(version, block, one);
    };
    SurveyCallbacks callbacks = {.find_block = find_block,
                                 .on_block = on_block};
    if (is_disc) {
      std::vector<SurveyedDiscFile> loose;
      for (size_t i = 0; i < volumes.size(); ++i) {
        std::string_view name = BaseName(volumes[i]);
        loose.push_back(
            {.directory = volumes[i].substr(0, volumes[i].size() - name.size()),
             .name = std::string(name),
             .file = pointers[i]});
      }
      ASSIGN_OR_RETURN(Json record, SurveyDisc(loose, options_, callbacks));
      return journal_.AddArchive(version, record);
    }
    ASSIGN_OR_RETURN(Json record, SurveyVolumes(pointers, options_, callbacks));
    return journal_.AddArchive(version, record);
  }

  const MeasureOptions &options_;
  Journal &journal_;
  bedrock::TerminationFlag &stop_;
  absl::Mutex mutex_;
  absl::Status status_ ABSL_GUARDED_BY(mutex_);
};

// A block may hold thousands of archives, whose copies are all open until the
// block is finished. If this fails, the copies past the limit do, and are
// counted as not measured.
void AllowManyFiles() {
  constexpr int kOpenFiles = RLIMIT_NOFILE;
  absl::StatusOr<struct rlimit> limit =
      bedrock::syscalls::getrlimit(kOpenFiles);
  if (!limit.ok()) {
    bedrock::LogIfFailed(limit, "Some archives may not be measured");
    return;
  }
  limit->rlim_cur = limit->rlim_max;
  bedrock::LogIfFailed(bedrock::syscalls::setrlimit(kOpenFiles, *limit),
                       "Some archives may not be measured");
}

bool Print(std::string_view text) {
  return absl::PrintF("%s", text) >= 0 && std::fflush(stdout) == 0;
}

int Main(std::span<char *const> arguments) {
  absl::StatusOr<Settings> settings = ReadSettings(arguments);
  if (!settings.ok()) {
    absl::FPrintF(stderr, "measure_7z: %s\n", settings.status().ToString());
    return kBadUsage;
  }
  std::string spool_directory = absl::GetFlag(FLAGS_spool_dir);
  absl::StatusOr<std::unique_ptr<Journal>> journal = Journal::Open(
      absl::GetFlag(FLAGS_json), spool_directory, settings->spacings);
  if (!journal.ok()) {
    absl::FPrintF(stderr, "measure_7z: the records: %s\n",
                  journal.status().ToString());
    return kBadUsage;
  }

  AllowManyFiles();

  // Ctrl-C ends the run early with a summary of what was measured.
  bedrock::TerminationFlag stop;
  bedrock::TerminationSignals signals =
      bedrock::TerminationSignals::Install(stop);
  MemoryBudget memory(settings->memory);
  MeasureOptions options = {
      .spacings = settings->spacings,
      .spool = {.directory = spool_directory, .limit = settings->spool_limit},
      .memory = &memory,
      .stop = &stop};
  Run run(options, **journal, stop);
  // Whatever ends the run, what it has measured is printed: it may be hours.
  absl::Status measured = run.Measure(*settings);
  if (!measured.ok()) {
    absl::FPrintF(stderr, "measure_7z: the records: %s\n", measured.ToString());
  }

  Summary summary(settings->spacings);
  absl::Status added = (*journal)->ForEachArchive(
      [&](const Json &archive) { summary.AddArchive(archive); },
      [&](const Json &block) { summary.AddBlock(block); });
  if (!added.ok()) {
    absl::FPrintF(stderr, "measure_7z: the records: %s\n", added.ToString());
    return kSomeNotMeasured;
  }
  if (!Print(absl::StrCat(
          summary.Markdown(),
          stop.IsSet() ? "\nThe run was stopped before the end.\n" : ""))) {
    absl::FPrintF(stderr, "measure_7z: the summary could not be written\n");
    return kSomeNotMeasured;
  }
  return stop.IsSet() || !summary.is_complete() ? kSomeNotMeasured
                                                : kMeasuredAll;
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  absl::SetProgramUsageMessage(
      "surveys 7z, zip, rar and tar archives and loose CD images\n"
      "usage: measure_7z [--json=FILE] [--paths_from=FILE] [--jobs=N] "
      "[--sets_from=FILE] [--memory=SIZE] [--spacing=SIZE,...] "
      "[ARCHIVE_OR_DIRECTORY...]");
  std::vector<char *> arguments = absl::ParseCommandLine(argc, argv);
  return refold::Main(std::span<char *const>(arguments).subspan(1));
}

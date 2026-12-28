// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// measure_packing: how small each way to pack makes each kind of file on
// GameCube discs. It only reads the discs. What it writes may leave the machine
// that has them: it names neither them nor their files, only the short ends of
// the files' names, and rounds the sizes.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "nlohmann/json.hpp"
#include "refold/clocks.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"
#include "refold/gamecube_files.h"
#include "refold/gcz.h"
#include "refold/opened_objects.h"
#include "refold/packing_ways.h"

ABSL_FLAG(int, jobs, 1, "how many packers to run at a time, of 1 GB each");
ABSL_FLAG(int, sample, 64, "how many MiB of each kind to pack, of 4 to 64");
ABSL_FLAG(int, least, 4,
          "how many MiB of a kind there have to be, or it is left out");

namespace refold {
namespace {

absl::StatusOr<std::unique_ptr<const Bytes>> OpenImage(
    const std::string &path) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                   OpenFile(bedrock::DirFd::kCwd, path));
  absl::StatusOr<std::unique_ptr<const Bytes>> image = OpenGczImage(*file);
  if (absl::IsInvalidArgument(image.status())) return file;
  RETURN_IF_ERROR(image.status());
  OpenedObjects opened;
  opened.Add(std::move(file));
  return OpenedObjects::Join(*std::move(image), std::move(opened));
}

absl::Status Print(const nlohmann::ordered_json &line) {
  static absl::NoDestructor<absl::Mutex> mutex;
  absl::MutexLock lock(*mutex);
  if (absl::PrintF("%s\n", line.dump()) < 0 || std::fflush(stdout) != 0) {
    return absl::DataLossError("the results could not be written");
  }
  return absl::OkStatus();
}

absl::Status MeasureKind(size_t disc, const FilesOfAKind &kind) {
  if (kind.size < static_cast<uint64_t>(absl::GetFlag(FLAGS_least)) << 20) {
    return absl::OkStatus();
  }
  std::vector<uint8_t> sample(kind.sample->size());
  RETURN_IF_ERROR(kind.sample->ReadAt(0, sample));
  nlohmann::ordered_json about = {{"disc", disc},
                                  {"kind", kind.kind},
                                  {"mib", kind.size >> 20},
                                  {"sample_mib", sample.size() >> 20}};

  std::span<const PackingWay> ways = PackingWays();
  std::vector<absl::Status> results(ways.size());
  std::atomic<size_t> next = 0;
  auto pack = [&](const PackingWay &way) -> absl::Status {
    ASSIGN_OR_RETURN(Clocks before, ReadClocks());
    ASSIGN_OR_RETURN(uint64_t packed, way.packed_size(sample));
    nlohmann::ordered_json line = about;
    line["way"] = way.name;
    line["packed_percent"] = std::round(1e4 * static_cast<double>(packed) /
                                        static_cast<double>(sample.size())) /
                             100;
    ASSIGN_OR_RETURN(Clocks after, ReadClocks());
    line["cpu_seconds"] = absl::ToInt64Seconds((after - before).cpu);
    return Print(line);
  };
  {
    std::vector<std::jthread> workers;
    for (int i = 0; i < std::max(1, absl::GetFlag(FLAGS_jobs)); ++i) {
      workers.emplace_back([&] {
        for (size_t way = next++; way < ways.size(); way = next++) {
          results[way] = pack(ways[way]);
        }
      });
    }
  }
  for (const absl::Status &result : results) RETURN_IF_ERROR(result);
  return absl::OkStatus();
}

absl::Status MeasureDisc(size_t disc, const std::string &path) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> image, OpenImage(path));
  ASSIGN_OR_RETURN(
      std::vector<FilesOfAKind> kinds,
      SortGameCubeFiles(
          *image, static_cast<uint64_t>(absl::GetFlag(FLAGS_sample)) << 20));
  for (const FilesOfAKind &kind : kinds) {
    RETURN_IF_ERROR(MeasureKind(disc, kind));
  }
  return absl::OkStatus();
}

int Main(std::span<char *const> paths) {
  int sample = absl::GetFlag(FLAGS_sample);
  if (paths.empty() || sample < 4 || sample > 64) {
    absl::FPrintF(stderr, "%s\n", absl::ProgramUsageMessage());
    return 2;
  }
  int result = 0;
  for (size_t i = 0; i < paths.size(); ++i) {
    absl::Status status = MeasureDisc(i, paths[i]);
    if (status.ok()) continue;
    // The message may have the path.
    absl::FPrintF(stderr, "disc %d: %s\n", i,
                  absl::StatusCodeToString(status.code()));
    result = 1;
  }
  return result;
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  absl::SetProgramUsageMessage(
      "says how small each way to pack makes the files of GameCube discs\n"
      "usage: measure_packing [--jobs=N] [--sample=MIB] [--least=MIB] "
      "ISO_OR_GCZ...");
  std::vector<char *> arguments = absl::ParseCommandLine(argc, argv);
  return refold::Main(std::span<char *const>(arguments).subspan(1));
}

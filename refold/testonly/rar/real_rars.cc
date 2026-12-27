// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar/real_rars.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/rar_archive.h"
#include "refold/testonly/rar3_files.h"

namespace refold {
namespace {

constexpr std::string_view kDirectory = "refold/testonly/rar";

std::vector<std::string> Sorted(const std::string &directory,
                                std::string_view prefix) {
  std::vector<std::string> names;
  for (const auto &entry : std::filesystem::directory_iterator(directory)) {
    std::string name = entry.path().filename().string();
    if (absl::StartsWith(name, prefix)) names.push_back(name);
  }
  std::ranges::sort(names);
  return names;
}

}  // namespace

std::vector<std::string> RealRars() {
  return Sorted(std::string(kDirectory), "rar_");
}

std::vector<std::string> VolumesOfRealRar(std::string_view name) {
  std::string directory = absl::StrCat(kDirectory, "/", name);
  std::vector<std::string> paths = Sorted(directory, name);
  for (std::string &path : paths) path = absl::StrCat(directory, "/", path);
  return paths;
}

absl::StatusOr<std::vector<Rar3File>> FilesOfRealRar(std::string_view name) {
  std::vector<std::string> volumes;
  std::vector<std::shared_ptr<const Bytes>> bytes;
  std::vector<const Bytes *> pointers;
  for (const std::string &path : VolumesOfRealRar(name)) {
    ASSIGN_OR_RETURN(std::string volume, bedrock::ReadFileToString(path));
    volumes.push_back(volume);
    bytes.push_back(InMemory(volume));
    pointers.push_back(bytes.back().get());
  }
  ASSIGN_OR_RETURN(RarArchive archive, ReadRarArchive(pointers));
  std::vector<Rar3File> files;
  for (const RarMember &member : archive.members) {
    if (member.method == 0) continue;
    Rar3File file;
    file.solid = member.solid;
    ASSIGN_OR_RETURN(file.contents, bedrock::ReadFileToString(absl::StrCat(
                                        kDirectory, "/", member.name)));
    for (const RarMember::Part &part : member.parts) {
      file.packed += volumes[part.volume].substr(part.offset, part.size);
    }
    files.push_back(file);
  }
  return files;
}

}  // namespace refold

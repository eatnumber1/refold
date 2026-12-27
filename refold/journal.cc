// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/journal.h"

#include <fcntl.h>
#include <sys/file.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "nlohmann/json.hpp"
#include "refold/byte_source.h"
#include "refold/survey.h"

namespace refold {
namespace {

// The first line: another number is another form of the lines.
constexpr std::string_view kVersionField = "refold_survey";
constexpr uint64_t kVersion = 1;

// Null for what is no JSON.
Json Parse(std::string_view text) {
  Json json = Json::parse(text, nullptr, /*allow_exceptions=*/false);
  return json.is_object() ? json : Json();
}

// Until the file is closed, by a crash too. bedrock has no flock(2).
absl::Status LockWhole(const bedrock::FileDescriptor &file) {
  if (flock(bedrock::FdAccess::Get(file), LOCK_EX | LOCK_NB) == 0) {
    return absl::OkStatus();
  }
  if (errno == EWOULDBLOCK) {
    return absl::FailedPreconditionError("Another run is writing the file");
  }
  return bedrock::ErrnoToStatus(errno, "flock");
}

Json LineOf(const FileVersion &file) {
  return {{"path", file.path},
          {"size", file.size},
          {"modified_ns", file.modified_ns}};
}

}  // namespace

absl::StatusOr<std::unique_ptr<Journal>> Journal::Open(
    const std::string &path, const std::string &directory,
    std::span<const uint64_t> spacings) {
  // The names in it are the owner's business alone.
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      path.empty()
          ? bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory,
                                      O_TMPFILE | O_RDWR | O_APPEND, 0600)
          : bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                      O_RDWR | O_CREAT | O_APPEND, 0600));
  RETURN_IF_ERROR(LockWhole(file));
  std::unique_ptr<Journal> journal(new Journal(std::move(file)));
  RETURN_IF_ERROR(journal->Load(spacings));
  return journal;
}

absl::Status Journal::Load(std::span<const uint64_t> spacings) {
  Json header = {{kVersionField, kVersion},
                 {"spacings", std::vector(spacings.begin(), spacings.end())}};
  std::string line;
  uint64_t line_begin = 0;
  bool first = true;
  auto end_line = [&]() -> absl::Status {
    Json json = Parse(line);
    if (first && json != header) {
      return absl::FailedPreconditionError(
          "The file is not the JSON of a survey with these spacings");
    }
    if (!first) {
      absl::MutexLock lock(mutex_);
      Learn(json, {.offset = line_begin, .length = line.size()});
    }
    first = false;
    line_begin += line.size() + 1;
    line.clear();
    return absl::OkStatus();
  };
  std::vector<char> buffer(size_t{1} << 20);
  uint64_t offset = 0;
  while (true) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pread(
                                       file_, buffer.data(), buffer.size(),
                                       static_cast<off_t>(offset)));
    if (count == 0) break;
    offset += count;
    std::string_view rest(buffer.data(), count);
    while (true) {
      size_t newline = rest.find('\n');
      line.append(rest.substr(0, newline));
      if (newline == std::string_view::npos) break;
      RETURN_IF_ERROR(end_line());
      rest.remove_prefix(newline + 1);
    }
  }
  if (first && !line.empty()) {
    return absl::FailedPreconditionError("The file is not a survey's JSON");
  }
  if (!line.empty()) {
    RETURN_IF_ERROR(
        bedrock::syscalls::ftruncate(file_, static_cast<off_t>(line_begin)));
  }
  {
    absl::MutexLock lock(mutex_);
    end_ = line_begin;
  }
  return first ? Append(header) : absl::OkStatus();
}

void Journal::Learn(const Json &line, Line place) {
  auto path = line.find("path");
  if (auto failure = line.find("failure");
      failure != line.end() && path != line.end() && path->is_string()) {
    std::string name = path->get<std::string>();
    Entry &entry = entries_[name];
    entry.failure = failure->is_null() ? Line() : place;
    // A directory has nothing else.
    if (failure->is_null() && entry.archive.length == 0 &&
        entry.blocks.empty()) {
      entries_.erase(name);
    }
    return;
  }
  auto modified = line.find("modified_ns");
  if (path == line.end() || !path->is_string() || modified == line.end() ||
      !modified->is_number_integer()) {
    return;
  }
  Entry &entry = entries_[path->get<std::string>()];
  uint64_t size = NumberIn(line, "size");
  int64_t modified_ns = modified->get<int64_t>();
  if (entry.size != size || entry.modified_ns != modified_ns) {
    entry = Entry();
    entry.size = size;
    entry.modified_ns = modified_ns;
  }
  if (auto archive = line.find("archive"); archive != line.end()) {
    entry.archive = place;
    // The reason was the word of versions that knew no other format.
    auto reason = archive->find("reason");
    entry.retry = Has(*archive, "retry") ||
                  (reason != archive->end() && *reason == "not 7z");
    entry.failure = Line();
  } else {
    entry.blocks[NumberIn(line, "block")] = place;
  }
}

const Journal::Entry *absl_nullable Journal::Find(
    const FileVersion &file) const {
  auto found = entries_.find(file.path);
  if (found == entries_.end() || found->second.size != file.size ||
      found->second.modified_ns != file.modified_ns) {
    return nullptr;
  }
  return &found->second;
}

bool Journal::IsFinished(const FileVersion &file) const {
  absl::MutexLock lock(mutex_);
  const Entry *entry = Find(file);
  return entry != nullptr && entry->archive.length > 0 && !entry->retry;
}

absl::StatusOr<Json> Journal::FindBlock(const FileVersion &file,
                                        size_t block) const {
  Line place;
  {
    absl::MutexLock lock(mutex_);
    const Entry *entry = Find(file);
    if (entry == nullptr) return Json();
    auto found = entry->blocks.find(block);
    if (found == entry->blocks.end()) return Json();
    place = found->second;
  }
  ASSIGN_OR_RETURN(Json line, Read(place));
  Json &record = line["record"];
  return Has(record, "retry") ? Json() : std::move(record);
}

absl::Status Journal::AddBlock(const FileVersion &file, size_t block,
                               const Json &record) {
  Json line = LineOf(file);
  line["block"] = block;
  line["record"] = record;
  return Append(line);
}

absl::Status Journal::AddArchive(const FileVersion &file, const Json &record) {
  Json line = LineOf(file);
  line["archive"] = record;
  return Append(line);
}

absl::Status Journal::AddFailure(const std::string &path, const Json &record) {
  return Append({{"path", path}, {"failure", record}});
}

absl::Status Journal::ClearFailure(const std::string &path) {
  {
    absl::MutexLock lock(mutex_);
    auto found = entries_.find(path);
    if (found == entries_.end() || found->second.failure.length == 0) {
      return absl::OkStatus();
    }
  }
  return AddFailure(path, Json());
}

absl::Status Journal::Append(const Json &line) {
  // A failure's text may hold a name that is not UTF-8.
  std::string text = absl::StrCat(
      line.dump(-1, ' ', false, Json::error_handler_t::replace), "\n");
  absl::MutexLock lock(mutex_);
  RETURN_IF_ERROR(append_status_);
  std::string_view rest = text;
  while (!rest.empty()) {
    absl::StatusOr<size_t> count =
        bedrock::syscalls::write(file_, rest.data(), rest.size());
    if (!count.ok()) {
      append_status_ = count.status();
      return append_status_;
    }
    rest.remove_prefix(*count);
  }
  Learn(line, {.offset = end_, .length = text.size() - 1});
  end_ += text.size();
  return absl::OkStatus();
}

absl::StatusOr<Json> Journal::Read(Line place) const {
  std::vector<uint8_t> bytes(place.length);
  FileSource source(file_, place.offset, place.length);
  RETURN_IF_ERROR(ReadUpTo(source, bytes).status());
  Json line = Parse(std::string(bytes.begin(), bytes.end()));
  if (line.is_null()) {
    return absl::DataLossError("A record was changed by something else");
  }
  return line;
}

absl::Status Journal::ForEachArchive(
    absl::FunctionRef<void(const Json &archive)> on_archive,
    absl::FunctionRef<void(const Json &block)> on_block) const {
  absl::MutexLock lock(mutex_);
  for (const auto &[path, entry] : entries_) {
    Json archive;
    if (entry.archive.length > 0) {
      ASSIGN_OR_RETURN(Json line, Read(entry.archive));
      archive = std::move(line["archive"]);
    } else if (entry.failure.length > 0) {
      ASSIGN_OR_RETURN(Json line, Read(entry.failure));
      archive = std::move(line["failure"]);
    }
    on_archive(archive);
    for (const auto &[block, place] : entry.blocks) {
      ASSIGN_OR_RETURN(Json line, Read(place));
      on_block(line["record"]);
    }
  }
  return absl::OkStatus();
}

}  // namespace refold

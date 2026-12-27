// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/libarchive_reader.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "archive.h"
#include "archive_entry.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/clocks.h"

namespace refold {
namespace {

// One read of the file, as in measure.cc.
constexpr size_t kReadChunk = size_t{1} << 20;

}  // namespace

LibarchiveReader::LibarchiveReader(const bedrock::TerminationFlag &stop)
    : stop_(stop), buffer_(kReadChunk), archive_(archive_read_new()) {}

absl::StatusOr<std::unique_ptr<LibarchiveReader>> LibarchiveReader::Create(
    std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes,
    StreamFormat format, const bedrock::TerminationFlag &stop) {
  std::unique_ptr<LibarchiveReader> reader(new LibarchiveReader(stop));
  for (const bedrock::FileDescriptor *file : volumes) {
    reader->volumes_.push_back(
        {.reader = reader.get(), .file = file, .hash = {}});
  }
  RETURN_IF_ERROR(reader->Open(format));
  return reader;
}

absl::StatusOr<std::unique_ptr<LibarchiveReader>> LibarchiveReader::Create(
    ByteSource &source, StreamFormat format,
    const bedrock::TerminationFlag &stop) {
  const std::array kSources = {&source};
  return Create(std::span<ByteSource *absl_nonnull const>(kSources), format,
                stop);
}

absl::StatusOr<std::unique_ptr<LibarchiveReader>> LibarchiveReader::Create(
    std::span<ByteSource *absl_nonnull const> sources, StreamFormat format,
    const bedrock::TerminationFlag &stop) {
  std::unique_ptr<LibarchiveReader> reader(new LibarchiveReader(stop));
  for (ByteSource *source : sources) {
    reader->volumes_.push_back(
        {.reader = reader.get(), .source = source, .hash = {}});
  }
  RETURN_IF_ERROR(reader->Open(format));
  return reader;
}

absl::Status LibarchiveReader::Open(StreamFormat format) {
  struct archive *archive = archive_.get();
  if (archive == nullptr) {
    return absl::ResourceExhaustedError("No memory for libarchive");
  }
  if (format == StreamFormat::kRar) {
    archive_read_support_format_rar5(archive);
  } else {
    archive_read_support_format_tar(archive);
  }
  archive_read_set_read_callback(archive, &LibarchiveReader::OnRead);
  for (Volume &volume : volumes_) {
    if (archive_read_append_callback_data(archive, &volume) != ARCHIVE_OK) {
      return absl::ResourceExhaustedError("No memory for libarchive");
    }
  }
  // It reads the first header.
  if (int result = archive_read_open1(archive); result != ARCHIVE_OK) {
    return Error(result);
  }
  return absl::OkStatus();
}

la_ssize_t LibarchiveReader::OnRead(
    struct archive *absl_nonnull archive, void *absl_nonnull volume,
    const void *absl_nullable *absl_nonnull buffer) {
  Volume &from = *static_cast<Volume *>(volume);
  LibarchiveReader &reader = *from.reader;
  absl::StatusOr<size_t> count = reader.ReadVolume(from);
  if (!count.ok()) {
    reader.status_.Update(count.status());
    archive_set_error(archive, EIO, "A read failed");
    return ARCHIVE_FATAL;
  }
  *buffer = reader.buffer_.data();
  return static_cast<la_ssize_t>(*count);
}

absl::StatusOr<size_t> LibarchiveReader::ReadVolume(Volume &volume) {
  if (stop_.IsSet()) return absl::CancelledError("Stopped by a signal");
  size_t count = 0;
  if (volume.source != nullptr) {
    ASSIGN_OR_RETURN(count, volume.source->Read(buffer_));
  } else {
    ASSIGN_OR_RETURN(count, bedrock::syscalls::pread(
                                *volume.file, buffer_.data(), buffer_.size(),
                                static_cast<off_t>(volume.offset)));
  }
  volume.offset += count;
  if (count > 0) last_read_ = count;
  ASSIGN_OR_RETURN(Clocks begin, ReadClocks());
  volume.hash.Update(std::span(buffer_).first(count));
  ASSIGN_OR_RETURN(Clocks end, ReadClocks());
  hash_clocks_ += end - begin;
  return count;
}

absl::Status LibarchiveReader::Error(la_ssize_t result) {
  if (!status_.ok()) {
    can_go_on_ = false;
    return status_;
  }
  can_go_on_ = result == ARCHIVE_FAILED || result == ARCHIVE_WARN;
  const char *text = archive_error_string(archive_.get());
  // It gives none for a member of RAR 5 whose only extra record is one that it
  // does not know, such as that of encryption.
  std::string_view message = text == nullptr ? "Something unsupported" : text;
  std::string all = absl::StrCat("libarchive: ", message);
  // It has one number for all that is wrong with a file.
  bool is_damage =
      absl::StrContainsIgnoreCase(message, "Unsupported block header size");
  if ((!is_damage && absl::StrContainsIgnoreCase(message, "support")) ||
      absl::StrContainsIgnoreCase(message, "encrypt")) {
    return absl::UnimplementedError(all);
  }
  if (absl::StrContainsIgnoreCase(message, "memory")) {
    return absl::ResourceExhaustedError(all);
  }
  return absl::DataLossError(all);
}

absl::StatusOr<std::optional<StreamEntry>> LibarchiveReader::Next() {
  struct archive_entry *entry = nullptr;
  int result = archive_read_next_header(archive_.get(), &entry);
  if (result == ARCHIVE_EOF) return std::nullopt;
  // A warning is about a name or an attribute.
  if ((result != ARCHIVE_OK && result != ARCHIVE_WARN) || !status_.ok()) {
    return Error(result);
  }
  StreamEntry found;
  // Without a locale, only the raw form of any name is sure to be there.
  if (const char *name = archive_entry_pathname_utf8(entry); name != nullptr) {
    found.name = name;
  } else if (name = archive_entry_pathname(entry); name != nullptr) {
    found.name = name;
  }
  found.size = static_cast<uint64_t>(archive_entry_size(entry));
  auto type = archive_entry_filetype(entry);
  // Whatever else it claims to be, its contents are not passed over.
  found.link = type == AE_IFLNK || archive_entry_hardlink(entry) != nullptr;
  found.directory = type == AE_IFDIR && found.size == 0;
  found.regular = !found.link && (type == AE_IFREG || found.size > 0);
  if (int stored = archive_entry_sparse_reset(entry); stored > 0) {
    found.hole_bytes = found.size;
    la_int64_t offset = 0;
    la_int64_t length = 0;
    while (archive_entry_sparse_next(entry, &offset, &length) == ARCHIVE_OK) {
      found.hole_bytes -=
          std::min(found.hole_bytes, static_cast<uint64_t>(length));
    }
  }
  found.encrypted = archive_entry_is_encrypted(entry) != 0;
  found.modification_time = archive_entry_mtime_is_set(entry) != 0;
  found.attributes = archive_entry_perm(entry) != 0;
  return found;
}

absl::StatusOr<size_t> LibarchiveReader::Read(std::span<uint8_t> out) {
  la_ssize_t count = archive_read_data(archive_.get(), out.data(), out.size());
  if (count < 0) return Error(count);
  if (!status_.ok()) return Error(ARCHIVE_FATAL);
  return static_cast<size_t>(count);
}

absl::StatusOr<std::vector<std::string>> LibarchiveReader::HashVolumes() {
  RETURN_IF_ERROR(status_);
  auto count_rest = [this](std::span<const uint8_t> bytes) {
    bytes_after_end_ += static_cast<uint64_t>(
        absl::c_count_if(bytes, [](uint8_t byte) { return byte != 0; }));
  };
  uint64_t read = 0;
  for (const Volume &volume : volumes_) read += volume.offset;
  // What it did not take of its last read, which is still in the buffer.
  uint64_t taken = static_cast<uint64_t>(
      std::max<la_int64_t>(archive_filter_bytes(archive_.get(), 0), 0));
  size_t rest = static_cast<size_t>(
      std::min<uint64_t>(read - std::min(read, taken), last_read_));
  count_rest(std::span(buffer_).first(last_read_).last(rest));
  std::vector<std::string> hashes;
  for (Volume &volume : volumes_) {
    while (true) {
      ASSIGN_OR_RETURN(size_t count, ReadVolume(volume));
      if (count == 0) break;
      count_rest(std::span(buffer_).first(count));
    }
    hashes.push_back(volume.hash.Hex());
  }
  return hashes;
}

}  // namespace refold

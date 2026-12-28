// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_pool.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"

namespace refold {

class FilePool::PooledFile : public Bytes {
 public:
  PooledFile(FilePool &pool, uint64_t number, std::string path, ReadFrom from,
             uint64_t size, Check check)
      : pool_(pool),
        number_(number),
        path_(std::move(path)),
        from_(from),
        size_(size),
        check_(std::move(check)) {}
  ~PooledFile() override { pool_.Forget(number_); }
  PooledFile(const PooledFile &) = delete;
  PooledFile &operator=(const PooledFile &) = delete;

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;

 private:
  FilePool &pool_;
  uint64_t number_;
  std::string path_;
  ReadFrom from_;
  uint64_t size_;
  Check check_;
};

absl::Status FilePool::PooledFile::ReadAt(uint64_t offset,
                                          std::span<uint8_t> out) const {
  RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
  std::unique_ptr<const Bytes> file = pool_.Take(number_);
  if (file == nullptr) {
    ASSIGN_OR_RETURN(file, OpenFile(pool_.directory_, path_, from_));
    if (file->size() != size_) {
      return absl::DataLossError(absl::StrCat("A file changed its size from ",
                                              size_, " to ", file->size(),
                                              " while it was in use"));
    }
    if (check_ != nullptr) RETURN_IF_ERROR(check_());
  }
  absl::Status status = file->ReadAt(offset, out);
  pool_.PutBack(number_, std::move(file));
  return status;
}

absl::StatusOr<std::unique_ptr<const Bytes>> FilePool::Open(
    const std::string &path, ReadFrom from, Check check) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                   OpenFile(directory_, path, from));
  if (check != nullptr) RETURN_IF_ERROR(check());
  uint64_t number = 0;
  {
    absl::MutexLock lock(mutex_);
    number = next_number_++;
  }
  uint64_t size = file->size();
  PutBack(number, std::move(file));
  return std::make_unique<PooledFile>(*this, number, path, from, size,
                                      std::move(check));
}

std::unique_ptr<const Bytes> FilePool::Take(uint64_t number) {
  absl::MutexLock lock(mutex_);
  Places taken = TakeOut(number);
  return taken.empty() ? nullptr : std::move(taken.front().file);
}

void FilePool::PutBack(uint64_t number, std::unique_ptr<const Bytes> file) {
  // It is closed once the mutex is free.
  Places closed;
  absl::MutexLock lock(mutex_);
  // Another read of the same file may have opened it at the same time.
  closed = TakeOut(number);
  if (places_.size() >= open_files_ && !places_.empty()) {
    by_number_.erase(places_.back().number);
    closed.splice(closed.end(), places_, std::prev(places_.end()));
  }
  places_.push_front({.number = number, .file = std::move(file)});
  by_number_[number] = places_.begin();
}

void FilePool::Forget(uint64_t number) {
  Places closed;
  absl::MutexLock lock(mutex_);
  closed = TakeOut(number);
}

FilePool::Places FilePool::TakeOut(uint64_t number) {
  Places taken;
  auto found = by_number_.find(number);
  if (found == by_number_.end()) return taken;
  taken.splice(taken.end(), places_, found->second);
  by_number_.erase(found);
  return taken;
}

}  // namespace refold

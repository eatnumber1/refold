// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_pool.h"

#include <cstddef>
#include <cstdint>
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
  PooledFile(std::shared_ptr<FilePool> pool, uint64_t number, std::string path,
             ReadFrom from, uint64_t size, Check check)
      : pool_(std::move(pool)),
        number_(number),
        path_(std::move(path)),
        from_(from),
        size_(size),
        check_(std::move(check)) {}
  ~PooledFile() override { pool_->Forget(number_); }
  PooledFile(const PooledFile &) = delete;
  PooledFile &operator=(const PooledFile &) = delete;

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;

 private:
  std::shared_ptr<FilePool> pool_;
  uint64_t number_;
  std::string path_;
  ReadFrom from_;
  uint64_t size_;
  Check check_;
};

absl::Status FilePool::PooledFile::ReadAt(uint64_t offset,
                                          std::span<uint8_t> out) const {
  RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
  std::shared_ptr<const Bytes> file = pool_->Find(number_);
  if (file == nullptr) {
    ASSIGN_OR_RETURN(file, OpenFile(pool_->directory_, path_, from_));
    if (file->size() != size_) {
      return absl::DataLossError(absl::StrCat("A file changed its size from ",
                                              size_, " to ", file->size(),
                                              " while it was in use"));
    }
    if (check_ != nullptr) RETURN_IF_ERROR(check_());
    pool_->Keep(number_, file);
  }
  return file->ReadAt(offset, out);
}

std::shared_ptr<FilePool> FilePool::Create(bedrock::FileDescriptor directory,
                                           size_t open_files) {
  return std::shared_ptr<FilePool>(
      new FilePool(std::move(directory), open_files));
}

absl::StatusOr<std::shared_ptr<const Bytes>> FilePool::Open(
    const std::string &path, ReadFrom from, Check check) {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> file,
                   OpenFile(directory_, path, from));
  if (check != nullptr) RETURN_IF_ERROR(check());
  uint64_t number = 0;
  {
    absl::MutexLock lock(mutex_);
    number = next_number_++;
  }
  uint64_t size = file->size();
  Keep(number, std::move(file));
  return std::make_shared<PooledFile>(shared_from_this(), number, path, from,
                                      size, std::move(check));
}

std::shared_ptr<const Bytes> FilePool::Find(uint64_t number) {
  absl::MutexLock lock(mutex_);
  auto found = by_number_.find(number);
  if (found == by_number_.end()) return nullptr;
  places_.splice(places_.begin(), places_, found->second);
  return found->second->file;
}

void FilePool::Keep(uint64_t number, std::shared_ptr<const Bytes> file) {
  absl::MutexLock lock(mutex_);
  // Another read of the same file may have opened it at the same time.
  if (by_number_.contains(number)) return;
  if (places_.size() >= open_files_ && !places_.empty()) {
    by_number_.erase(places_.back().number);
    places_.pop_back();
  }
  places_.push_front({.number = number, .file = std::move(file)});
  by_number_[number] = places_.begin();
}

void FilePool::Forget(uint64_t number) {
  absl::MutexLock lock(mutex_);
  auto found = by_number_.find(number);
  if (found == by_number_.end()) return;
  places_.erase(found->second);
  by_number_.erase(found);
}

}  // namespace refold

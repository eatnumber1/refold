// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/read_ahead.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "bedrock/thread.h"
#include "refold/core/bytes.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

// Of parts that were made, for all objects together.
constexpr uint64_t kMostKept = uint64_t{128} << 20;
// What an object begins beside the part that is read. Those of several objects
// have room in what is kept, until somebody comes for them.
constexpr uint64_t kMostAhead = uint64_t{32} << 20;
// A larger part is read as it is asked for: whoever makes it keeps it, and here
// it would take the room of too many others.
constexpr uint64_t kMostPart = uint64_t{16} << 20;
// How many are asked for at a time.
constexpr size_t kPartsKnown = 1024;

absl::Status NoSense() {
  return absl::InternalError("The parts of an object make no sense");
}

}  // namespace

PartThreads::PartThreads(size_t count, uint64_t begins_after)
    : count_(count), begins_after_(begins_after), kept_(kMostKept) {}

PartThreads::~PartThreads() {
  std::vector<bedrock::Thread> threads;
  {
    absl::MutexLock lock(mutex_);
    ends_ = true;
    has_work_.SignalAll();
    threads.swap(threads_);
  }
}

void PartThreads::Forget(const std::shared_ptr<Part> &part) {
  auto place = absl::c_find(waiting_, part);
  if (place != waiting_.end()) waiting_.erase(place);
}

class ReadAheadBytes : public Bytes {
 public:
  using Part = PartThreads::Part;

  ReadAheadBytes(std::unique_ptr<const Bytes> source, PartThreads &threads,
                 std::function<void()> stop)
      : source_(std::move(source)),
        threads_(threads),
        stop_(std::move(stop)),
        owner_(threads_.kept_.NewOwner()) {}

  ~ReadAheadBytes() override;

  // Makes one that no longer waits, and keeps it. It lets go of the mutex for
  // that time.
  void Make(Part &part) const ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_);
  // One is done, and no read takes its bytes any more: they are kept.
  void Leave(Part &part) const ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_);

  uint64_t size() const override { return source_->size(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    const uint64_t kEnd = offset + out.size();
    // After an error nobody comes for the rest.
    absl::Cleanup no_need = [this, offset, kEnd] { NeedNone(offset, kEnd); };
    while (!out.empty()) {
      ASSIGN_OR_RETURN(std::vector<Place> places, PlacesFrom(offset));
      // How much of `out` comes from the first of them.
      size_t count = out.size();
      if (!places.empty()) {
        count = static_cast<size_t>(
            std::min<uint64_t>(count, places[0].end - offset));
      }
      if (places.empty() || places[0].size() > kMostPart) {
        absl::MutexLock lock(whole_);
        RETURN_IF_ERROR(source_->ReadAt(offset, out.first(count)));
      } else {
        RETURN_IF_ERROR(Get(offset, kEnd, places, out.first(count)));
      }
      offset += count;
      out = out.subspan(count);
    }
    return absl::OkStatus();
  }

 private:
  friend class PartThreads;

  struct Place {
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t size() const { return end - begin; }
  };

  // The part with `offset`, and as many of the next ones as may be made at the
  // same time. None if there are no parts.
  absl::StatusOr<std::vector<Place>> PlacesFrom(uint64_t offset) const {
    const size_t kCount = threads_.count_ + 1;
    {
      absl::MutexLock lock(threads_.mutex_);
      if (has_no_parts_) return std::vector<Place>();
      std::vector<Place> places = KnownFrom(offset, kCount);
      if (places.size() == kCount ||
          (!places.empty() && places.back().end == size())) {
        return places;
      }
    }
    ASSIGN_OR_RETURN(std::vector<uint64_t> ends,
                     source_->PartsFrom(offset, std::max(kPartsKnown, kCount)));
    if (!ends.empty() &&
        (ends.size() < 2 || ends[0] > offset || ends[1] <= offset ||
         ends.back() > size() ||
         absl::c_adjacent_find(ends, std::greater_equal<>()) != ends.end())) {
      return NoSense();
    }
    absl::MutexLock lock(threads_.mutex_);
    has_no_parts_ = ends.empty();
    ends_ = std::move(ends);
    return KnownFrom(offset, kCount);
  }

  std::vector<Place> KnownFrom(uint64_t offset, size_t most) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_) {
    std::vector<Place> places;
    auto end = absl::c_upper_bound(ends_, offset);
    if (end == ends_.begin()) return places;
    for (; end != ends_.end() && places.size() < most; ++end) {
      places.push_back({.begin = *std::prev(end), .end = *end});
    }
    return places;
  }

  // Fills `out` from `offset` in the first of `places`. Whoever wants it reads
  // up to `end`.
  absl::Status Get(uint64_t offset, uint64_t end, std::span<const Place> places,
                   std::span<uint8_t> out) const {
    const Place &place = places[0];
    absl::MutexLock lock(threads_.mutex_);
    bool goes_on = last_.begin <= offset && offset <= last_.end;
    if (!goes_on) {
      parts_in_a_row_ = 0;
      bytes_in_a_row_ = 0;
      GiveUpOthers();
    }
    if (last_.begin != place.begin || last_.end != place.end) {
      ++parts_in_a_row_;
      bytes_in_a_row_ += place.size();
      last_ = place;
    }
    std::shared_ptr<Part> part;
    std::optional<uint64_t> kept = threads_.kept_.SizeOf(owner_, place.begin);
    if (!kept.has_value()) part = Need(place);
    // Whoever makes the parts may say another thing each time.
    if (kept.value_or(part == nullptr ? 0 : part->size) != place.size()) {
      return NoSense();
    }
    PrepareNext(end, places.subspan(1));
    if (kept.has_value()) {
      // It is there still: this holds the mutex, without which none is kept.
      threads_.kept_.Read(owner_, place.begin, offset - place.begin, out);
      return absl::OkStatus();
    }

    ++part->readers;
    if (part->state == Part::State::kWaits) {
      threads_.Forget(part);
      Make(*part);
    }
    while (part->state != Part::State::kDone) {
      threads_.has_part_.Wait(&threads_.mutex_);
    }
    if (part->status.ok()) {
      absl::c_copy(
          std::span<const uint8_t>(part->data)
              .subspan(static_cast<size_t>(offset - place.begin), out.size()),
          out.begin());
    }
    absl::Status status = part->status;
    if (--part->readers == 0) Leave(*part);
    return status;
  }

  // Begins those that are read next: the ones before `end`, and after them the
  // more the longer somebody has read on.
  void PrepareNext(uint64_t end, std::span<const Place> places) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_) {
    uint64_t bytes = 0;
    // The first that is needed is to be the first of those that wait.
    std::vector<std::shared_ptr<Part>> needed;
    for (size_t i = 0; i < places.size(); ++i) {
      const Place &place = places[i];
      bytes += place.size();
      bool is_needed = place.begin < end;
      if (bytes > kMostAhead || place.size() > kMostPart ||
          (!is_needed && (i >= 2 * (parts_in_a_row_ - 1) ||
                          bytes_in_a_row_ < threads_.begins_after_)))
        break;
      if (threads_.kept_.SizeOf(owner_, place.begin).has_value()) continue;
      auto found = parts_.find(place.begin);
      if (found != parts_.end()) {
        found->second->is_needed |= is_needed;
        continue;
      }
      std::shared_ptr<Part> part = Add(place);
      part->is_needed = is_needed;
      if (is_needed) {
        needed.push_back(std::move(part));
      } else {
        threads_.waiting_.push_back(std::move(part));
      }
      StartThread();
    }
    threads_.waiting_.insert(threads_.waiting_.begin(), needed.begin(),
                             needed.end());
    threads_.has_work_.SignalAll();
  }

  void StartThread() const ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_) {
    PartThreads *threads = &threads_;
    if (threads->threads_.size() >= threads->count_) return;
    absl::StatusOr<bedrock::Thread> thread = bedrock::Thread::Start(
        {.name = "refold-part"}, [threads] { threads->Run(); });
    // Without it all is made too, by the others or by whoever reads.
    if (thread.ok()) threads->threads_.push_back(*std::move(thread));
  }

  std::shared_ptr<Part> Need(const Place &place) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_) {
    auto found = parts_.find(place.begin);
    std::shared_ptr<Part> part =
        found != parts_.end() ? found->second : Add(place);
    part->is_needed = true;
    return part;
  }

  std::shared_ptr<Part> Add(const Place &place) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_) {
    auto part = std::make_shared<Part>();
    part->owner = this;
    part->begin = place.begin;
    part->size = static_cast<size_t>(place.size());
    parts_[place.begin] = part;
    return part;
  }

  void NeedNone(uint64_t begin, uint64_t end) const {
    if (begin == end) return;
    absl::MutexLock lock(threads_.mutex_);
    for (auto place = parts_.lower_bound(begin);
         place != parts_.end() && place->first < end; ++place) {
      place->second->is_needed = false;
    }
  }

  // Somebody reads elsewhere, so nobody may come for what was read ahead.
  void GiveUpOthers() const ABSL_EXCLUSIVE_LOCKS_REQUIRED(threads_.mutex_) {
    std::erase_if(parts_, [&](const auto &place) {
      threads_.mutex_.AssertHeld();
      const std::shared_ptr<Part> &part = place.second;
      if (part->is_needed || part->state != Part::State::kWaits) return false;
      threads_.Forget(part);
      return true;
    });
  }

  const std::unique_ptr<const Bytes> source_;
  PartThreads &threads_;
  const std::function<void()> stop_;
  const uint64_t owner_;

  mutable bool has_no_parts_ ABSL_GUARDED_BY(threads_.mutex_) = false;
  // Where some of the parts begin, and where the last of those ends.
  mutable std::vector<uint64_t> ends_ ABSL_GUARDED_BY(threads_.mutex_);
  // By where they begin: those that wait or are being made.
  mutable std::map<uint64_t, std::shared_ptr<Part>> parts_
      ABSL_GUARDED_BY(threads_.mutex_);
  // The part that was read last, and how many were, one after the other.
  mutable Place last_ ABSL_GUARDED_BY(threads_.mutex_);
  mutable size_t parts_in_a_row_ ABSL_GUARDED_BY(threads_.mutex_) = 0;
  mutable uint64_t bytes_in_a_row_ ABSL_GUARDED_BY(threads_.mutex_) = 0;
  // Held to read what is no part.
  mutable absl::Mutex whole_;
};

ReadAheadBytes::~ReadAheadBytes() {
  {
    absl::MutexLock lock(threads_.mutex_);
    std::erase_if(parts_, [&](const auto &place) {
      threads_.mutex_.AssertHeld();
      threads_.Forget(place.second);
      return place.second->state == Part::State::kWaits;
    });
  }
  stop_();
  absl::MutexLock lock(threads_.mutex_);
  while (!parts_.empty()) threads_.has_part_.Wait(&threads_.mutex_);
  threads_.kept_.Drop(owner_);
}

void ReadAheadBytes::Make(Part &part) const {
  part.state = Part::State::kRuns;
  threads_.mutex_.unlock();
  // Nobody else looks at the bytes of a part that is made.
  part.data.resize(part.size);
  absl::Status status = source_->ReadAt(part.begin, part.data);
  threads_.mutex_.lock();
  part.state = Part::State::kDone;
  part.status = std::move(status);
  if (part.readers == 0) Leave(part);
  // The last, as the object may go once there is no part.
  threads_.has_part_.SignalAll();
}

void ReadAheadBytes::Leave(Part &part) const {
  if (part.status.ok()) {
    threads_.kept_.Keep(owner_, part.begin, std::move(part.data));
  }
  parts_.erase(part.begin);
}

void PartThreads::Run() {
  absl::MutexLock lock(mutex_);
  while (true) {
    while (waiting_.empty() && !ends_) has_work_.Wait(&mutex_);
    if (ends_) return;
    std::shared_ptr<Part> part = std::move(waiting_.front());
    waiting_.pop_front();
    // These are the threads of its owner.
    part->owner->threads_.mutex_.AssertHeld();
    part->owner->Make(*part);
  }
}

std::unique_ptr<const Bytes> ReadAhead(std::unique_ptr<const Bytes> source,
                                       PartThreads &threads,
                                       std::function<void()> stop) {
  return std::make_unique<ReadAheadBytes>(std::move(source), threads,
                                          std::move(stop));
}

}  // namespace refold

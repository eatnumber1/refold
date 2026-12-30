// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/isolated.h"

#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/function_set.h"
#include "refold/read_ahead.h"
#include "refold/starter.h"

namespace refold {
namespace {

using bedrock::FileDescriptor;

// Both sides have this much memory for each read. What a function asks for in
// one read can be made in several parts at the same time (refold/read_ahead.h).
constexpr size_t kMostBytes = size_t{16} << 20;
// Parts of an object that are asked for at a time.
constexpr size_t kMostParts = 4096;
constexpr size_t kMostText = 4096;

enum class Kind : uint32_t {
  // To the other process: give `size` bytes from `offset` of what was opened.
  kRead,
  // From it: the same of the input `number`.
  kReadInput,
  // The answers. After kBytes come `size` bytes; what was opened has `size`
  // bytes, and parts if `number` is not 0; after kError, whose code is
  // `number`, comes a text of `size` bytes.
  kBytes,
  kOpened,
  kError,
  // To it, at first: open the function `number` with `size` bytes of parameters
  // and `offset` inputs. The parameters follow, and then the size of each
  // input.
  kOpen,
  // To it: Bytes::PartsFrom of what was opened, from `offset`, and at most
  // `size` parts. The answer is kParts, and then `size` numbers.
  kFindParts,
  kParts,
};

struct Message {
  Kind kind = Kind::kError;
  uint32_t number = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
};

absl::Status NoSense() {
  return absl::UnavailableError("the other process does not make sense");
}

// One end of the connection between the two processes.
class Channel {
 public:
  explicit Channel(FileDescriptor socket) : socket_(std::move(socket)) {}

  absl::Status Send(const Message &message) const {
    return SendAll(std::as_bytes(std::span(&message, 1)));
  }
  absl::Status SendBytes(std::span<const uint8_t> bytes) const {
    RETURN_IF_ERROR(Send({.kind = Kind::kBytes, .size = bytes.size()}));
    return SendAll(std::as_bytes(bytes));
  }
  absl::Status SendOpen(uint32_t function, std::string_view parameters,
                        std::span<const uint64_t> sizes) const {
    RETURN_IF_ERROR(Send({.kind = Kind::kOpen,
                          .number = function,
                          .offset = sizes.size(),
                          .size = parameters.size()}));
    RETURN_IF_ERROR(SendAll(std::as_bytes(std::span(parameters))));
    return SendAll(std::as_bytes(sizes));
  }
  absl::Status SendParts(std::span<const uint64_t> parts) const {
    RETURN_IF_ERROR(Send({.kind = Kind::kParts, .size = parts.size()}));
    return SendAll(std::as_bytes(parts));
  }
  absl::Status SendError(const absl::Status &error) const {
    std::string_view text = error.message().substr(0, kMostText);
    RETURN_IF_ERROR(Send({.kind = Kind::kError,
                          .number = static_cast<uint32_t>(error.code()),
                          .size = text.size()}));
    return SendAll(std::as_bytes(std::span(text)));
  }

  absl::StatusOr<Message> Receive() const {
    Message message;
    RETURN_IF_ERROR(ReceiveAll(std::as_writable_bytes(std::span(&message, 1))));
    return message;
  }
  // Whoever sends or receives here fails, in this process and in the other one.
  void Close() const {
    bedrock::LogIfFailed(bedrock::syscalls::shutdown(socket_, SHUT_RDWR),
                         "A read that nobody waits for goes on");
  }
  absl::Status ReceiveAll(std::span<std::byte> out) const {
    while (!out.empty()) {
      ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::read(
                                         socket_, out.data(), out.size()));
      if (count == 0) return absl::UnavailableError("the other process ended");
      out = out.subspan(count);
    }
    return absl::OkStatus();
  }
  // The error that `message` begins, in `error`. Fails if there is none.
  absl::Status ReceiveError(const Message &message, absl::Status &error) const {
    if (message.kind != Kind::kError || message.size > kMostText) {
      return NoSense();
    }
    std::string text(static_cast<size_t>(message.size), '\0');
    RETURN_IF_ERROR(ReceiveAll(std::as_writable_bytes(std::span(text))));
    error = absl::Status(static_cast<absl::StatusCode>(message.number), text);
    // The other process may say anything, but not that an error is none.
    if (error.ok()) error = absl::UnknownError(text);
    return absl::OkStatus();
  }

 private:
  absl::Status SendAll(std::span<const std::byte> bytes) const {
    while (!bytes.empty()) {
      ASSIGN_OR_RETURN(size_t count,
                       bedrock::syscalls::sendmsg(socket_, bytes, {}));
      bytes = bytes.subspan(count);
    }
    return absl::OkStatus();
  }

  FileDescriptor socket_;
};

// ---- In the new process.

// An input, whose bytes the first process has.
class AskedBytes : public Bytes {
 public:
  AskedBytes(const Channel &channel, uint32_t number, uint64_t size)
      : channel_(channel), number_(number), size_(size) {}
  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    while (!out.empty()) {
      std::span<uint8_t> part = out.first(std::min(out.size(), kMostBytes));
      RETURN_IF_ERROR(channel_.Send({.kind = Kind::kReadInput,
                                     .number = number_,
                                     .offset = offset,
                                     .size = part.size()}));
      ASSIGN_OR_RETURN(Message answer, channel_.Receive());
      if (answer.kind != Kind::kBytes) {
        absl::Status error = absl::OkStatus();
        RETURN_IF_ERROR(channel_.ReceiveError(answer, error));
        return error;
      }
      RETURN_IF_ERROR(channel_.ReceiveAll(std::as_writable_bytes(part)));
      offset += part.size();
      out = out.subspan(part.size());
    }
    return absl::OkStatus();
  }

 private:
  const Channel &channel_;
  uint32_t number_;
  uint64_t size_;
};

#if defined(__x86_64__)
constexpr uint32_t kArchitecture = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr uint32_t kArchitecture = AUDIT_ARCH_AARCH64;
#else
#error "refold/isolated.cc does not know this machine's system calls"
#endif

constexpr sock_filter Do(uint32_t code, uint32_t value) {
  return {.code = static_cast<uint16_t>(code), .jt = 0, .jf = 0, .k = value};
}
// Skips `if_true` or `if_false` of the next ones.
constexpr sock_filter If(uint32_t test, uint32_t value, uint8_t if_true,
                         uint8_t if_false) {
  return {.code = static_cast<uint16_t>(BPF_JMP | test | BPF_K),
          .jt = if_true,
          .jf = if_false,
          .k = value};
}
constexpr sock_filter Load(size_t offset) {
  return Do(BPF_LD | BPF_W | BPF_ABS, static_cast<uint32_t>(offset));
}
constexpr sock_filter Return(uint32_t action) {
  return Do(BPF_RET | BPF_K, action);
}
// The half of an argument that has its low bits.
constexpr size_t Argument(size_t number) {
  static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
  return offsetof(seccomp_data, args) + (number * sizeof(uint64_t));
}

// Of the system calls that work on what this process has already.
constexpr std::array kAllowed = {
    SYS_read,          SYS_write,        SYS_pread64,        SYS_pwrite64,
    SYS_sendmsg,       SYS_close,        SYS_lseek,          SYS_fstat,
    SYS_brk,           SYS_munmap,       SYS_mremap,         SYS_madvise,
    SYS_futex,         SYS_rt_sigreturn, SYS_rt_sigprocmask, SYS_getrandom,
    SYS_clock_gettime, SYS_getpid,       SYS_gettid,         SYS_sched_yield,
#ifdef ADDRESS_SANITIZER
    // __asan_handle_no_return() queries the signal stack before _exit/abort.
    SYS_sigaltstack,
#endif
    SYS_exit,          SYS_exit_group};

// From here on no name on any disk, no other process and no network can be
// reached. All other calls fail with EPERM.
absl::Status GiveUpTheRest() {
  constexpr uint32_t kRefuse = SECCOMP_RET_ERRNO | EPERM;
  std::vector<sock_filter> filter = {
      Load(offsetof(seccomp_data, arch)),
      If(BPF_JEQ, kArchitecture, 1, 0),
      Return(SECCOMP_RET_KILL_PROCESS),
      Load(offsetof(seccomp_data, nr)),
  };
  for (long call : kAllowed) {
    filter.push_back(If(BPF_JEQ, static_cast<uint32_t>(call), 0, 1));
    filter.push_back(Return(SECCOMP_RET_ALLOW));
  }
  // A file without a name (refold/spool.h). It never gets one: linkat is
  // refused.
  filter.push_back(If(BPF_JEQ, SYS_openat, 0, 4));
  filter.push_back(Load(Argument(2)));
  filter.push_back(If(BPF_JEQ, O_RDWR | O_TMPFILE | O_CLOEXEC, 0, 1));
  filter.push_back(Return(SECCOMP_RET_ALLOW));
  filter.push_back(Return(kRefuse));
  // Memory, but none that is run as code.
  filter.push_back(If(BPF_JEQ, SYS_mmap, 1, 0));
  filter.push_back(If(BPF_JEQ, SYS_mprotect, 0, 3));
  filter.push_back(Load(Argument(2)));
  filter.push_back(If(BPF_JSET, PROT_EXEC, 1, 0));
  filter.push_back(Return(SECCOMP_RET_ALLOW));
  filter.push_back(Return(kRefuse));

  const sock_fprog kProgram = {.len = static_cast<uint16_t>(filter.size()),
                               .filter = filter.data()};
  if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
    return bedrock::ErrnoToStatus(errno, "prctl(PR_SET_NO_NEW_PRIVS)");
  }
  if (::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &kProgram) != 0) {
    return bedrock::ErrnoToStatus(errno, "prctl(PR_SET_SECCOMP)");
  }
  return absl::OkStatus();
}

// Until the first process closes its end.
absl::Status Serve(const Channel &channel, const Functions &functions) {
  ASSIGN_OR_RETURN(Message open, channel.Receive());
  if (open.kind != Kind::kOpen || open.number >= functions.size()) {
    return absl::InternalError("the first process does not make sense");
  }
  absl::FixedArray<char> parameters(static_cast<size_t>(open.size));
  RETURN_IF_ERROR(
      channel.ReceiveAll(std::as_writable_bytes(std::span(parameters))));
  absl::FixedArray<uint64_t> sizes(static_cast<size_t>(open.offset));
  RETURN_IF_ERROR(channel.ReceiveAll(std::as_writable_bytes(std::span(sizes))));
  std::vector<std::unique_ptr<const Bytes>> asked;
  std::vector<const Bytes *absl_nonnull> inputs;
  for (uint64_t size : sizes) {
    asked.push_back(std::make_unique<AskedBytes>(
        channel, static_cast<uint32_t>(asked.size()), size));
    inputs.push_back(asked.back().get());
  }
  absl::Status isolated = GiveUpTheRest();
  if (!isolated.ok()) return channel.SendError(isolated);
  absl::StatusOr<std::unique_ptr<const Bytes>> opened =
      functions[open.number].Open(
          std::string_view(parameters.data(), parameters.size()), inputs);
  if (!opened.ok()) return channel.SendError(opened.status());
  const Bytes &bytes = **opened;
  bool has_parts = false;
  if (bytes.size() > 0) {
    absl::StatusOr<std::vector<uint64_t>> parts = bytes.PartsFrom(0, 1);
    // An error is for whoever reads there. The others may be right.
    has_parts = !parts.ok() || !parts->empty();
  }
  RETURN_IF_ERROR(channel.Send({.kind = Kind::kOpened,
                                .number = has_parts ? 1U : 0U,
                                .size = bytes.size()}));
  std::vector<uint8_t> buffer;
  while (true) {
    ASSIGN_OR_RETURN(Message message, channel.Receive());
    if (message.kind == Kind::kFindParts) {
      absl::StatusOr<std::vector<uint64_t>> parts =
          bytes.PartsFrom(message.offset, static_cast<size_t>(message.size));
      RETURN_IF_ERROR(parts.ok() ? channel.SendParts(*parts)
                                 : channel.SendError(parts.status()));
      continue;
    }
    buffer.resize(static_cast<size_t>(message.size));
    absl::Status status = bytes.ReadAt(message.offset, buffer);
    RETURN_IF_ERROR(status.ok() ? channel.SendBytes(buffer)
                                : channel.SendError(status));
  }
}

// ---- In the first process. It believes nothing that the other one says.

// Another process, which ends with this.
class Worker {
 public:
  // It has opened nothing yet: that is its first answer.
  static absl::StatusOr<std::unique_ptr<Worker>> Start(
      Starter &starter, uint32_t function, std::string_view parameters,
      Inputs inputs) {
    std::vector<uint64_t> sizes;
    for (const Bytes *input : inputs) sizes.push_back(input->size());
    ASSIGN_OR_RETURN(Starter::Process process, starter.StartProcess());
    std::unique_ptr<Worker> worker(new Worker(starter, std::move(process)));
    RETURN_IF_ERROR(worker->channel_.SendOpen(function, parameters, sizes));
    return worker;
  }
  ~Worker() { End(); }
  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  const Channel &channel() const { return channel_; }
  bool has_ended() const { return process_ == 0; }

  // Returns how it ended.
  int End() {
    if (process_ == 0) return 0;
    return starter_.End(std::exchange(process_, 0));
  }

 private:
  Worker(Starter &starter, Starter::Process process)
      : starter_(starter),
        channel_(std::move(process.socket)),
        process_(process.number) {}

  Starter &starter_;
  const Channel channel_;
  // 0 once it was waited for.
  pid_t process_;
};

// The processes that wait for a read, each by what it was started for.
class Waiting {
 public:
  Waiting(size_t most, absl::StatusOr<std::unique_ptr<Starter>> starter)
      : starter_(std::move(starter)), most_(most) {}

  // An error if there is none.
  const absl::StatusOr<std::unique_ptr<Starter>> &starter() const {
    return starter_;
  }

  // Null if there is none.
  std::unique_ptr<Worker> Take(const Bytes *owner) {
    absl::MutexLock lock(mutex_);
    auto place = absl::c_find_if(
        workers_, [&](const auto &worker) { return worker.first == owner; });
    if (place == workers_.end()) return nullptr;
    std::unique_ptr<Worker> worker = std::move(place->second);
    workers_.erase(place);
    return worker;
  }
  void Add(const Bytes *owner, std::unique_ptr<Worker> worker) {
    std::unique_ptr<Worker> ends;
    absl::MutexLock lock(mutex_);
    workers_.emplace_back(owner, std::move(worker));
    if (workers_.size() <= most_) return;
    ends = std::move(workers_.front().second);
    workers_.erase(workers_.begin());
  }

 private:
  const absl::StatusOr<std::unique_ptr<Starter>> starter_;
  const size_t most_;
  absl::Mutex mutex_;
  // The one that was used last is the last.
  std::vector<std::pair<const Bytes *, std::unique_ptr<Worker>>> workers_
      ABSL_GUARDED_BY(mutex_);
};

class IsolatedBytes : public Bytes {
 public:
  IsolatedBytes(const Function &function, uint32_t number,
                std::string_view parameters, Inputs inputs, Waiting &waiting)
      : function_(function),
        number_(number),
        parameters_(parameters),
        inputs_(inputs.begin(), inputs.end()),
        waiting_(waiting) {}
  ~IsolatedBytes() override {
    while (waiting_.Take(this) != nullptr) {
    }
  }

  uint64_t size() const override { return size_; }

  // Before all else.
  absl::Status Open() {
    ASSIGN_OR_RETURN(std::unique_ptr<Worker> worker, Start(size_, has_parts_));
    waiting_.Add(this, std::move(worker));
    return absl::OkStatus();
  }

  // Each thread that reads has a process of its own.
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    return Use([&](Worker &worker) { return Read(worker, offset, out); });
  }

  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    std::vector<uint64_t> parts;
    if (!has_parts_) return parts;
    RETURN_IF_ERROR(CheckRange(size_, offset, 1));
    RETURN_IF_ERROR(Use([&](Worker &worker) {
      return FindParts(worker, offset, std::min(most, kMostParts), parts);
    }));
    return parts;
  }

  // Reads that others began fail soon, and so do later ones.
  void Stop() const {
    absl::MutexLock lock(mutex_);
    is_stopped_ = true;
    for (const Worker *worker : used_) worker->channel().Close();
  }

 private:
  // Does `work` in a process that has opened this.
  absl::Status Use(absl::FunctionRef<absl::Status(Worker &)> work) const {
    if (std::unique_ptr<Worker> worker = waiting_.Take(this)) {
      absl::Status status = Use(worker, work);
      if (worker == nullptr) return status;
      // It may have ended while it waited, as when memory is short.
    }
    uint64_t size = 0;
    bool has_parts = false;
    ASSIGN_OR_RETURN(std::unique_ptr<Worker> worker, Start(size, has_parts));
    if (size != size_) {
      return absl::InternalError(absl::StrCat(function_.name(), " gave ", size_,
                                              " bytes, and then ", size));
    }
    return Use(worker, work);
  }
  // Takes `worker`, unless it has ended.
  absl::Status Use(std::unique_ptr<Worker> &worker,
                   absl::FunctionRef<absl::Status(Worker &)> work) const {
    absl::Status status = WhileUsed(*worker, work);
    if (!worker->has_ended()) waiting_.Add(this, std::move(worker));
    return status;
  }

  // Stop reaches it during `work`.
  absl::Status WhileUsed(Worker &worker,
                         absl::FunctionRef<absl::Status(Worker &)> work) const {
    {
      absl::MutexLock lock(mutex_);
      if (is_stopped_) return Stopped();
      used_.push_back(&worker);
    }
    absl::Status status = work(worker);
    absl::MutexLock lock(mutex_);
    std::erase(used_, &worker);
    return status;
  }
  static absl::Status Stopped() {
    return absl::CancelledError("Nobody reads this any more");
  }

  absl::StatusOr<std::unique_ptr<Worker>> Start(uint64_t &size,
                                                bool &has_parts) const {
    RETURN_IF_ERROR(waiting_.starter().status());
    {
      absl::MutexLock lock(mutex_);
      if (is_stopped_) return Stopped();
    }
    ASSIGN_OR_RETURN(
        std::unique_ptr<Worker> worker,
        Worker::Start(**waiting_.starter(), number_, parameters_, inputs_));
    RETURN_IF_ERROR(WhileUsed(*worker, [&](Worker &opens) -> absl::Status {
      ASSIGN_OR_RETURN(Message answer, Answer(opens));
      if (answer.kind != Kind::kOpened) return Failure(opens, answer);
      size = answer.size;
      has_parts = answer.number != 0;
      return absl::OkStatus();
    }));
    return worker;
  }

  absl::Status Read(Worker &worker, uint64_t offset,
                    std::span<uint8_t> out) const {
    while (!out.empty()) {
      std::span<uint8_t> part = out.first(std::min(out.size(), kMostBytes));
      if (absl::Status sent = worker.channel().Send(
              {.kind = Kind::kRead, .offset = offset, .size = part.size()});
          !sent.ok()) {
        return Broken(worker, sent);
      }
      ASSIGN_OR_RETURN(Message answer, Answer(worker));
      if (answer.kind != Kind::kBytes) return Failure(worker, answer);
      if (answer.size != part.size()) return Broken(worker, NoSense());
      if (absl::Status received =
              worker.channel().ReceiveAll(std::as_writable_bytes(part));
          !received.ok()) {
        return Broken(worker, received);
      }
      offset += part.size();
      out = out.subspan(part.size());
    }
    return absl::OkStatus();
  }

  absl::Status FindParts(Worker &worker, uint64_t offset, size_t most,
                         std::vector<uint64_t> &parts) const {
    if (absl::Status sent = worker.channel().Send(
            {.kind = Kind::kFindParts, .offset = offset, .size = most});
        !sent.ok()) {
      return Broken(worker, sent);
    }
    ASSIGN_OR_RETURN(Message answer, Answer(worker));
    if (answer.kind != Kind::kParts) return Failure(worker, answer);
    // Where the last one ends, too.
    if (answer.size < 2 || answer.size - 1 > most) {
      return Broken(worker, NoSense());
    }
    parts.resize(static_cast<size_t>(answer.size));
    if (absl::Status received = worker.channel().ReceiveAll(
            std::as_writable_bytes(std::span(parts)));
        !received.ok()) {
      return Broken(worker, received);
    }
    return absl::OkStatus();
  }

  // The next message that is not a wish for an input.
  absl::StatusOr<Message> Answer(Worker &worker) const {
    const Channel &channel = worker.channel();
    std::vector<uint8_t> buffer;
    while (true) {
      absl::StatusOr<Message> message = channel.Receive();
      if (!message.ok()) return Broken(worker, message.status());
      if (message->kind != Kind::kReadInput) return *message;
      if (message->number >= inputs_.size() || message->size > kMostBytes) {
        return Broken(worker, NoSense());
      }
      buffer.resize(static_cast<size_t>(message->size));
      absl::Status status =
          inputs_[message->number]->ReadAt(message->offset, buffer);
      status =
          status.ok() ? channel.SendBytes(buffer) : channel.SendError(status);
      if (!status.ok()) return Broken(worker, status);
    }
  }
  absl::Status Failure(Worker &worker, const Message &message) const {
    absl::Status error = absl::OkStatus();
    if (absl::Status received = worker.channel().ReceiveError(message, error);
        !received.ok()) {
      return Broken(worker, received);
    }
    return error;
  }
  // Ends one that crashed or makes no sense, for the reason `why`.
  absl::Status Broken(Worker &worker, const absl::Status &why) const {
    int status = worker.End();
    return absl::InternalError(absl::StrCat(
        "The process that ran ", function_.name(),
        WIFSIGNALED(status) && WTERMSIG(status) != SIGKILL
            ? absl::StrCat(" crashed with signal ", WTERMSIG(status))
            : " ended or gave no sensible answer",
        ": ", why.ToString()));
  }

  const Function &function_;
  const uint32_t number_;
  const std::string parameters_;
  const std::vector<const Bytes *absl_nonnull> inputs_;
  Waiting &waiting_;
  uint64_t size_ = 0;
  bool has_parts_ = false;
  mutable absl::Mutex mutex_;
  mutable bool is_stopped_ ABSL_GUARDED_BY(mutex_) = false;
  // Those that somebody waits for.
  mutable std::vector<const Worker *> used_ ABSL_GUARDED_BY(mutex_);
};

// What the functions of one call of Isolated have together.
class Together : public Functions::Common {
 public:
  // The other processes have the functions as they are now.
  Together(Functions functions, size_t most_waiting, size_t threads)
      : functions_(std::move(functions)),
        waiting_(most_waiting, Starter::Start([&](FileDescriptor socket) {
                   // An error is that the first process has gone, or wants no
                   // more. So nobody is there to be told why.
                   if (!Serve(Channel(std::move(socket)), functions_).ok()) {
                     bedrock::syscalls::_exit(1);
                   }
                 })),
        threads_(threads) {}

  const Functions &functions() const { return functions_; }
  Waiting &waiting() { return waiting_; }
  PartThreads &threads() { return threads_; }

 private:
  const Functions functions_;
  Waiting waiting_;
  PartThreads threads_;
};

class IsolatedFunction : public Function {
 public:
  IsolatedFunction(Together &together, uint32_t number)
      : together_(together),
        function_(together.functions()[number]),
        number_(number) {}
  std::string_view name() const override { return function_.name(); }
  uint32_t version() const override { return function_.version(); }
  bool keeps_work() const override { return function_.keeps_work(); }
  bool is_deep() const override { return function_.is_deep(); }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    auto bytes = std::make_unique<IsolatedBytes>(function_, number_, parameters,
                                                 inputs, together_.waiting());
    RETURN_IF_ERROR(bytes->Open());
    const IsolatedBytes *opened = bytes.get();
    return ReadAhead(std::move(bytes), together_.threads(),
                     [opened] { opened->Stop(); });
  }

 private:
  Together &together_;
  const Function &function_;
  const uint32_t number_;
};

}  // namespace

Functions Isolated(Functions functions, size_t most_waiting, size_t threads) {
  auto together =
      std::make_unique<Together>(std::move(functions), most_waiting, threads);
  Functions isolated;
  for (uint32_t i = 0; i < together->functions().size(); ++i) {
    isolated.Add(std::make_unique<IsolatedFunction>(*together, i));
  }
  isolated.Keep(std::move(together));
  return isolated;
}

}  // namespace refold

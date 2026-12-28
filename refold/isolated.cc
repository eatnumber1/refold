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

namespace refold {
namespace {

using bedrock::FdAccess;
using bedrock::FileDescriptor;

constexpr size_t kMostBytes = size_t{1} << 20;
constexpr size_t kMostText = 4096;

enum class Kind : uint32_t {
  // To the other process: give `size` bytes from `offset` of what was opened.
  kRead,
  // From it: the same of the input `number`.
  kReadInput,
  // The answers. After kBytes come `size` bytes; what was opened has `size`
  // bytes; after kError, whose code is `number`, comes a text of `size` bytes.
  kBytes,
  kOpened,
  kError,
};

struct Message {
  Kind kind = Kind::kError;
  uint32_t number = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
};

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
      return absl::UnavailableError("the other process does not make sense");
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

// glibc defines SOCK_STREAM as itself, beside the enumerator.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdisabled-macro-expansion"
absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> Connect() {
  return bedrock::syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
}
#pragma clang diagnostic pop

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
        absl::Status error;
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

// Closes all that this process has open but `socket`, which it gives a new
// number.
absl::StatusOr<FileDescriptor> KeepOnly(const FileDescriptor &socket) {
  // What a library prints goes to 1 or 2, and must not go into a file of its
  // own that got the number.
  constexpr int kKept = 3;
  if (::dup2(FdAccess::Get(socket), 0) < 0) {
    return bedrock::ErrnoToStatus(errno, "dup2");
  }
  if (::close_range(1, ~0U, 0) != 0) {
    return bedrock::ErrnoToStatus(errno, "close_range");
  }
  for (int number : {1, 2}) {
    if (::open("/dev/null", O_RDWR | O_CLOEXEC) != number) {
      return bedrock::ErrnoToStatus(errno, "/dev/null");
    }
  }
  if (::dup2(0, kKept) != kKept || ::dup2(1, 0) != 0) {
    return bedrock::ErrnoToStatus(errno, "dup2");
  }
  return FdAccess::Wrap(kKept);
}

// Until the first process closes its end.
absl::Status Serve(const Channel &channel, const Function &function,
                   std::string_view parameters,
                   std::span<const uint64_t> sizes) {
  std::vector<std::shared_ptr<const Bytes>> inputs;
  for (uint64_t size : sizes) {
    inputs.push_back(std::make_shared<AskedBytes>(
        channel, static_cast<uint32_t>(inputs.size()), size));
  }
  absl::Status isolated = GiveUpTheRest();
  if (!isolated.ok()) return channel.SendError(isolated);
  absl::StatusOr<std::shared_ptr<const Bytes>> opened =
      function.Open(parameters, std::move(inputs));
  if (!opened.ok()) return channel.SendError(opened.status());
  RETURN_IF_ERROR(
      channel.Send({.kind = Kind::kOpened, .size = (*opened)->size()}));
  std::vector<uint8_t> buffer;
  while (true) {
    ASSIGN_OR_RETURN(Message message, channel.Receive());
    buffer.resize(static_cast<size_t>(message.size));
    absl::Status status = (*opened)->ReadAt(message.offset, buffer);
    RETURN_IF_ERROR(status.ok() ? channel.SendBytes(buffer)
                                : channel.SendError(status));
  }
}

[[noreturn]] void RunChild(pid_t parent, const FileDescriptor &socket,
                           const Function &function,
                           std::string_view parameters,
                           std::span<const uint64_t> sizes) {
  // A function that never ends would go on after `parent`. That one may have
  // gone already.
  absl::Status tied = bedrock::syscalls::prctl<PR_SET_PDEATHSIG>(SIGKILL);
  absl::StatusOr<FileDescriptor> kept = KeepOnly(socket);
  if (tied.ok() && kept.ok() && ::getppid() == parent) {
    // An error is that the first process has gone, or wants no more.
    Serve(Channel(*std::move(kept)), function, parameters, sizes).IgnoreError();
  }
  bedrock::syscalls::_exit(0);
}

// ---- In the first process. It believes nothing that the other one says.

// Another process, which ends with this.
class Worker {
 public:
  // It has opened nothing yet: that is its first answer.
  static absl::StatusOr<std::unique_ptr<Worker>> Start(
      const Function &function, std::string_view parameters,
      std::span<const std::shared_ptr<const Bytes>> inputs) {
    std::vector<uint64_t> sizes;
    for (const auto &input : inputs) sizes.push_back(input->size());
    ASSIGN_OR_RETURN(auto sockets, Connect());
    const pid_t kThis = ::getpid();
    ASSIGN_OR_RETURN(pid_t process, bedrock::syscalls::fork());
    if (process == 0)
      RunChild(kThis, sockets.second, function, parameters, sizes);
    // That `sockets.second` is closed here lets this process see the other's
    // end.
    return std::unique_ptr<Worker>(
        new Worker(Channel(std::move(sockets.first)), process));
  }
  ~Worker() { End(); }
  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  const Channel &channel() const { return channel_; }
  bool has_ended() const { return process_ == 0; }

  // Returns how it ended.
  int End() {
    if (process_ == 0) return 0;
    // One that crashed keeps its number until it is waited for, as SIGCHLD is
    // not ignored.
    bedrock::syscalls::kill(process_, SIGKILL).IgnoreError();
    int status = 0;
    bedrock::syscalls::waitpid(process_, &status, 0).IgnoreError();
    process_ = 0;
    return status;
  }

 private:
  Worker(Channel channel, pid_t process)
      : channel_(std::move(channel)), process_(process) {}

  const Channel channel_;
  // 0 once it was waited for.
  pid_t process_;
};

// The processes that wait for a read, each by what it was started for.
class Waiting {
 public:
  explicit Waiting(const WaitingLimits &limits) : limits_(limits) {}

  // Null if there is none.
  std::unique_ptr<Worker> Take(const Bytes *owner) {
    absl::MutexLock lock(mutex_);
    auto place = absl::c_find_if(
        workers_, [&](const One &one) { return one.owner == owner; });
    return place == workers_.end() ? nullptr : Remove(place);
  }
  // `size` is of what it opened.
  void Add(const Bytes *owner, uint64_t size, std::unique_ptr<Worker> worker) {
    std::vector<std::unique_ptr<Worker>> end;
    absl::MutexLock lock(mutex_);
    uint64_t bytes = std::min(size, limits_.bytes_of_each);
    // Before it is added, as the sum of any two sizes may be too large.
    while (!workers_.empty() && (workers_.size() >= limits_.processes ||
                                 bytes > limits_.bytes - bytes_)) {
      end.push_back(Remove(workers_.begin()));
    }
    if (limits_.processes == 0) return;
    bytes = std::min(bytes, limits_.bytes);
    workers_.push_back(
        {.owner = owner, .bytes = bytes, .worker = std::move(worker)});
    bytes_ += bytes;
  }

 private:
  struct One {
    const Bytes *owner;
    // Of those that are counted.
    uint64_t bytes;
    std::unique_ptr<Worker> worker;
  };

  std::unique_ptr<Worker> Remove(std::vector<One>::iterator place)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    std::unique_ptr<Worker> worker = std::move(place->worker);
    bytes_ -= place->bytes;
    workers_.erase(place);
    return worker;
  }

  const WaitingLimits limits_;
  absl::Mutex mutex_;
  // The one that was used last is the last.
  std::vector<One> workers_ ABSL_GUARDED_BY(mutex_);
  // Of all of them. Never more than the limit.
  uint64_t bytes_ ABSL_GUARDED_BY(mutex_) = 0;
};

class IsolatedBytes : public Bytes {
 public:
  IsolatedBytes(std::shared_ptr<const Function> function,
                std::string_view parameters,
                std::vector<std::shared_ptr<const Bytes>> inputs,
                std::shared_ptr<Waiting> waiting)
      : function_(std::move(function)),
        parameters_(parameters),
        inputs_(std::move(inputs)),
        waiting_(std::move(waiting)) {}
  ~IsolatedBytes() override { waiting_->Take(this); }

  uint64_t size() const override { return size_; }

  // Before all else.
  absl::Status Open() {
    ASSIGN_OR_RETURN(std::unique_ptr<Worker> worker, Start(size_));
    waiting_->Add(this, size_, std::move(worker));
    return absl::OkStatus();
  }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    absl::MutexLock lock(mutex_);
    if (std::unique_ptr<Worker> worker = waiting_->Take(this)) {
      absl::Status status = Read(*worker, offset, out);
      if (!worker->has_ended()) {
        waiting_->Add(this, size_, std::move(worker));
        return status;
      }
      // It may have ended while it waited, as when memory is short.
    }
    uint64_t size = 0;
    ASSIGN_OR_RETURN(std::unique_ptr<Worker> worker, Start(size));
    if (size != size_) {
      return absl::InternalError(absl::StrCat(
          function_->name(), " gave ", size_, " bytes, and then ", size));
    }
    absl::Status status = Read(*worker, offset, out);
    // One that does not answer is of no more use.
    if (worker->has_ended()) return status;
    waiting_->Add(this, size_, std::move(worker));
    return status;
  }

 private:
  absl::StatusOr<std::unique_ptr<Worker>> Start(uint64_t &size) const {
    ASSIGN_OR_RETURN(std::unique_ptr<Worker> worker,
                     Worker::Start(*function_, parameters_, inputs_));
    ASSIGN_OR_RETURN(Message answer, Answer(*worker));
    if (answer.kind != Kind::kOpened) return Failure(*worker, answer);
    size = answer.size;
    return worker;
  }

  absl::Status Read(Worker &worker, uint64_t offset,
                    std::span<uint8_t> out) const {
    while (!out.empty()) {
      std::span<uint8_t> part = out.first(std::min(out.size(), kMostBytes));
      if (!worker.channel()
               .Send(
                   {.kind = Kind::kRead, .offset = offset, .size = part.size()})
               .ok()) {
        return Broken(worker);
      }
      ASSIGN_OR_RETURN(Message answer, Answer(worker));
      if (answer.kind != Kind::kBytes) return Failure(worker, answer);
      if (answer.size != part.size() ||
          !worker.channel().ReceiveAll(std::as_writable_bytes(part)).ok()) {
        return Broken(worker);
      }
      offset += part.size();
      out = out.subspan(part.size());
    }
    return absl::OkStatus();
  }

  // The next message that is not a wish for an input.
  absl::StatusOr<Message> Answer(Worker &worker) const {
    const Channel &channel = worker.channel();
    std::vector<uint8_t> buffer;
    while (true) {
      absl::StatusOr<Message> message = channel.Receive();
      if (!message.ok()) return Broken(worker);
      if (message->kind != Kind::kReadInput) return *message;
      if (message->number >= inputs_.size() || message->size > kMostBytes) {
        return Broken(worker);
      }
      buffer.resize(static_cast<size_t>(message->size));
      absl::Status status =
          inputs_[message->number]->ReadAt(message->offset, buffer);
      status =
          status.ok() ? channel.SendBytes(buffer) : channel.SendError(status);
      if (!status.ok()) return Broken(worker);
    }
  }
  absl::Status Failure(Worker &worker, const Message &message) const {
    absl::Status error;
    if (!worker.channel().ReceiveError(message, error).ok()) {
      return Broken(worker);
    }
    return error;
  }
  // Ends one that crashed or makes no sense.
  absl::Status Broken(Worker &worker) const {
    int status = worker.End();
    return absl::InternalError(absl::StrCat(
        "The process that ran ", function_->name(),
        WIFSIGNALED(status) && WTERMSIG(status) != SIGKILL
            ? absl::StrCat(" crashed with signal ", WTERMSIG(status))
            : " ended or gave no sensible answer"));
  }

  const std::shared_ptr<const Function> function_;
  const std::string parameters_;
  const std::vector<std::shared_ptr<const Bytes>> inputs_;
  const std::shared_ptr<Waiting> waiting_;
  uint64_t size_ = 0;
  // One read at a time.
  mutable absl::Mutex mutex_;
};

class IsolatedFunction : public Function {
 public:
  IsolatedFunction(std::shared_ptr<const Function> function,
                   std::shared_ptr<Waiting> waiting)
      : function_(std::move(function)), waiting_(std::move(waiting)) {}
  std::string_view name() const override { return function_->name(); }
  uint32_t version() const override { return function_->version(); }
  bool keeps_work() const override { return function_->keeps_work(); }
  bool is_deep() const override { return function_->is_deep(); }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    auto bytes = std::make_shared<IsolatedBytes>(function_, parameters,
                                                 std::move(inputs), waiting_);
    RETURN_IF_ERROR(bytes->Open());
    return bytes;
  }

 private:
  std::shared_ptr<const Function> function_;
  std::shared_ptr<Waiting> waiting_;
};

}  // namespace

std::vector<std::shared_ptr<const Function>> Isolated(
    std::vector<std::shared_ptr<const Function>> functions,
    const WaitingLimits &limits) {
  // This may be inherited. The number of a child that ended would be another's
  // at once, and Worker::End would stop that one.
  absl::StatusOr<bedrock::syscalls::SignalHandler> handler =
      bedrock::syscalls::sigaction_handler(SIGCHLD);
  if (handler.ok() && *handler == SIG_IGN) {
    bedrock::syscalls::sigaction(SIGCHLD, SIG_DFL).IgnoreError();
  }
  auto waiting = std::make_shared<Waiting>(limits);
  for (std::shared_ptr<const Function> &function : functions) {
    function = std::make_shared<IsolatedFunction>(std::move(function), waiting);
  }
  return functions;
}

}  // namespace refold

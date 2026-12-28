// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/starter.h"

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"

namespace refold {
namespace {

using bedrock::FdAccess;
using bedrock::FileDescriptor;

// To the starter. Its answer is one int32_t.
struct Question {
  // The process that is to end; the answer is how it ended. If this is 0 one is
  // to start, on the socket that comes along; the answer is its number, or the
  // error below 0.
  int32_t ends = 0;
};

// glibc defines SOCK_SEQPACKET as itself, beside the enumerator.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdisabled-macro-expansion"
absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> Connect(
    bool has_packets) {
  return bedrock::syscalls::socketpair(
      AF_UNIX, has_packets ? SOCK_SEQPACKET : SOCK_STREAM, 0);
}
#pragma clang diagnostic pop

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

[[noreturn]] void RunProcess(pid_t starter, const FileDescriptor &socket,
                             const Starter::Body &body) {
  // One that never ends would go on after `starter`. That one may have gone
  // already.
  absl::Status tied = bedrock::syscalls::prctl<PR_SET_PDEATHSIG>(SIGKILL);
  absl::StatusOr<FileDescriptor> kept = KeepOnly(socket);
  if (tied.ok() && kept.ok() && ::getppid() == starter) body(*std::move(kept));
  bedrock::syscalls::_exit(0);
}

// Calls it again if a signal came first. Such a call has done nothing.
template <class Call>
auto Whole(Call call) {
  while (true) {
    auto result = call();
    if (result.ok() || bedrock::CarriedErrno(result.status()) != EINTR) {
      return result;
    }
  }
}

// A packet is sent whole or not at all.
template <class Packet>
absl::Status Send(const FileDescriptor &socket, const Packet &packet,
                  std::span<const FileDescriptor *const> fds) {
  return Whole([&] {
           return bedrock::syscalls::sendmsg(
               socket, std::as_bytes(std::span(&packet, 1)), fds);
         })
      .status();
}

absl::Status WaitFor(pid_t process, int *status) {
  return Whole([&] { return bedrock::syscalls::waitpid(process, status, 0); })
      .status();
}

int32_t StartOne(std::span<const FileDescriptor> sockets,
                 const Starter::Body &body) {
  if (sockets.size() != 1) return -EINVAL;
  const pid_t kThis = ::getpid();
  pid_t process = ::fork();
  if (process == 0) RunProcess(kThis, sockets[0], body);
  return process < 0 ? -errno : process;
}

// Returns 0 if it is not known how it ended (Starter::End).
int32_t EndOne(pid_t process) {
  // One that crashed keeps its number until it is waited for. One that could
  // not be stopped may never end.
  if (!bedrock::syscalls::kill(process, SIGKILL).ok()) return 0;
  int status = 0;
  return WaitFor(process, &status).ok() ? status : 0;
}

// Until the first process closes its end, or is gone.
absl::Status Serve(const FileDescriptor &socket, const Starter::Body &body) {
  while (true) {
    Question question;
    ASSIGN_OR_RETURN(bedrock::syscalls::ReceivedMessage message, Whole([&] {
                       return bedrock::syscalls::recvmsg(
                           socket,
                           std::as_writable_bytes(std::span(&question, 1)), 1);
                     }));
    if (message.size != sizeof(question)) return absl::OkStatus();
    int32_t answer = question.ends == 0 ? StartOne(message.fds, body)
                                        : EndOne(question.ends);
    // Else the first process would not see the other's end.
    message.fds.clear();
    RETURN_IF_ERROR(Send(socket, answer, {}));
  }
}

[[noreturn]] void RunStarter(const FileDescriptor &socket,
                             const Starter::Body &body) {
  absl::StatusOr<FileDescriptor> kept = KeepOnly(socket);
  // This may be inherited. The number of a process that ended would be
  // another's at once, and EndOne would stop that one.
  bool is_served = kept.ok() &&
                   bedrock::syscalls::sigaction(SIGCHLD, SIG_DFL).ok() &&
                   Serve(*kept, body).ok();
  // This process has nowhere to write why. The first one gets an error for each
  // question that is not answered.
  bedrock::syscalls::_exit(is_served ? 0 : 1);
}

absl::StatusOr<int32_t> Ask(const FileDescriptor &socket, Question question,
                            std::span<const FileDescriptor *const> fds) {
  RETURN_IF_ERROR(Send(socket, question, fds));
  int32_t answer = 0;
  ASSIGN_OR_RETURN(size_t count, Whole([&] {
                     return bedrock::syscalls::read(socket, &answer,
                                                    sizeof(answer));
                   }));
  if (count != sizeof(answer)) {
    return absl::UnavailableError("The process that starts others has gone");
  }
  return answer;
}

}  // namespace

Starter::Starter(pid_t process, FileDescriptor socket)
    : process_(process), socket_(std::move(socket)) {}

absl::StatusOr<std::unique_ptr<Starter>> Starter::Start(const Body &body) {
  ASSIGN_OR_RETURN(auto sockets, Connect(/*has_packets=*/true));
  ASSIGN_OR_RETURN(pid_t process, bedrock::syscalls::fork());
  if (process == 0) RunStarter(sockets.second, body);
  // That `sockets.second` is closed here lets this process see the other's end.
  return std::unique_ptr<Starter>(
      new Starter(process, std::move(sockets.first)));
}

Starter::~Starter() {
  absl::MutexLock lock(mutex_);
  Close();
  bedrock::LogIfFailed(WaitFor(process_, nullptr),
                       "The process that starts others may still be there");
}

void Starter::Close() {
  bedrock::LogIfFailed(bedrock::syscalls::shutdown(socket_, SHUT_RDWR),
                       "The process that starts others does not end");
}

absl::StatusOr<Starter::Process> Starter::StartProcess() {
  ASSIGN_OR_RETURN(auto sockets, Connect(/*has_packets=*/false));
  const FileDescriptor *const kGiven = &sockets.second;
  absl::MutexLock lock(mutex_);
  absl::StatusOr<int32_t> answer = Ask(socket_, {}, std::span(&kGiven, 1));
  if (!answer.ok()) {
    // An answer that still comes would be taken for the next one.
    Close();
    return answer.status();
  }
  if (*answer < 0) return bedrock::ErrnoToStatus(-*answer, "fork");
  return Process{.number = *answer, .socket = std::move(sockets.first)};
}

int Starter::End(pid_t number) {
  absl::MutexLock lock(mutex_);
  absl::StatusOr<int32_t> answer = Ask(socket_, {.ends = number}, {});
  if (!answer.ok()) {
    bedrock::LogIfFailed(answer, "It is not known how a process ended");
    Close();
    return 0;
  }
  return *answer;
}

}  // namespace refold

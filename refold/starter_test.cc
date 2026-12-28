// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/starter.h"

#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <cstddef>
#include <memory>
#include <span>
#include <thread>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

// Tells its number, and waits.
void Body(bedrock::FileDescriptor socket) {
  pid_t number = ::getpid();
  bedrock::LogIfFailed(bedrock::syscalls::sendmsg(
                           socket, std::as_bytes(std::span(&number, 1)), {}),
                       "the number that the test waits for");
  char any = 0;
  bedrock::LogIfFailed(bedrock::syscalls::read(socket, &any, 1),
                       "the wait for the end of the test");
}

TEST(StarterTest, ASignalMixesNoAnswers) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Starter> starter, Starter::Start(Body));
  // A system call that waits fails when this comes.
  struct sigaction action = {};
#pragma clang diagnostic push
// glibc defines it as a member of the same name.
#pragma clang diagnostic ignored "-Wdisabled-macro-expansion"
  action.sa_handler = [](int) {};
#pragma clang diagnostic pop
  ASSERT_EQ(::sigaction(SIGUSR1, &action, nullptr), 0);
  std::atomic<bool> ends = false;
  const pthread_t kThis = ::pthread_self();
  std::jthread disturbs([&] {
    while (!ends) ::pthread_kill(kThis, SIGUSR1);
  });
  for (int i = 0; i < 100; ++i) {
    absl::StatusOr<Starter::Process> process = starter->StartProcess();
    if (!process.ok()) {
      ADD_FAILURE() << process.status();
      break;
    }
    pid_t number = 0;
    while (::recv(bedrock::FdAccess::Get(process->socket), &number,
                  sizeof(number), 0) < 0) {
    }
    EXPECT_EQ(process->number, number);
    int status = starter->End(process->number);
    EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL) << status;
  }
  ends = true;
  disturbs.join();
  EXPECT_NE(std::signal(SIGUSR1, SIG_DFL), SIG_ERR);
}

}  // namespace
}  // namespace refold

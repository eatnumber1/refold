// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/isolated.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/function_set.h"
#include "refold/spool.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

using Opened = absl::StatusOr<std::unique_ptr<const Bytes>>;

class Does : public Function {
 public:
  explicit Does(std::function<Opened(std::string_view, Inputs)> open)
      : open_(std::move(open)) {}
  std::string_view name() const override { return "does"; }
  uint32_t version() const override { return 7; }
  bool keeps_work() const override { return true; }
  bool is_deep() const override { return true; }
  Opened Open(std::string_view parameters, Inputs inputs) const override {
    return open_(parameters, inputs);
  }

 private:
  std::function<Opened(std::string_view, Inputs)> open_;
};

Opened OpenIsolated(std::function<Opened(std::string_view, Inputs)> open,
                    std::vector<std::unique_ptr<const Bytes>> inputs = {},
                    std::string_view parameters = "") {
  return OpenOwning(
      Isolated(Functions(std::make_unique<Does>(std::move(open))), 1, 0),
      parameters, std::move(inputs));
}

using Parts = absl::StatusOr<std::vector<uint64_t>>;

// Bytes that do something at each read.
class ReadDoes : public Bytes {
 public:
  ReadDoes(
      uint64_t size,
      std::function<absl::Status(uint64_t, std::span<uint8_t>)> read,
      std::function<Parts(uint64_t, size_t)> parts =
          [](uint64_t, size_t) { return std::vector<uint64_t>(); })
      : size_(size), read_(std::move(read)), parts_(std::move(parts)) {}
  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return read_(offset, out);
  }
  Parts PartsFrom(uint64_t offset, size_t most) const override {
    return parts_(offset, most);
  }

 private:
  uint64_t size_;
  std::function<absl::Status(uint64_t, std::span<uint8_t>)> read_;
  std::function<Parts(uint64_t, size_t)> parts_;
};

TEST(IsolatedTest, GivesWhatTheFunctionGives) {
  const Functions functions = Isolated(
      Functions(std::make_unique<Does>(
          [](std::string_view, Inputs inputs) { return Join(inputs); })),
      1, 0);
  EXPECT_EQ(functions[0].name(), "does");
  EXPECT_EQ(functions[0].version(), 7);
  EXPECT_TRUE(functions[0].keeps_work());
  EXPECT_TRUE(functions[0].is_deep());

  // More than goes in one message, both ways.
  std::string large;
  for (uint32_t i = 0; large.size() < (size_t{5} << 19); ++i) {
    absl::StrAppend(&large, i, ",");
  }
  std::unique_ptr<const Bytes> first = InMemory("ab");
  std::unique_ptr<const Bytes> second = InMemory(large);
  std::unique_ptr<const Bytes> last = InMemory("c");
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      functions[0].Open("", std::array{first.get(), second.get(), last.get()}));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("ab" + large + "c"));
  std::array<uint8_t, 3> some = {};
  EXPECT_THAT(bytes->ReadAt(1, some), IsOk());
  EXPECT_EQ(some[0], 'b');
  EXPECT_THAT(bytes->ReadAt(bytes->size() - 2, some),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(IsolatedTest, PassesParametersAndErrors) {
  EXPECT_THAT(OpenIsolated(
                  [](std::string_view parameters, Inputs) -> Opened {
                    return absl::DataLossError(parameters);
                  },
                  {}, "a parameter"),
              StatusIs(absl::StatusCode::kDataLoss, "a parameter"));

  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenIsolated(
          [](std::string_view, Inputs inputs) { return Join(inputs); },
          Own(std::make_unique<ReadDoes>(
              2, [](uint64_t offset, std::span<uint8_t> out) -> absl::Status {
                if (offset == 1) return absl::AbortedError("a bad input");
                out[0] = 'a';
                return absl::OkStatus();
              }))));
  std::array<uint8_t, 1> one = {};
  EXPECT_THAT(bytes->ReadAt(1, one),
              StatusIs(absl::StatusCode::kAborted, "a bad input"));
  // It goes on after an error.
  EXPECT_THAT(bytes->ReadAt(0, one), IsOk());
  EXPECT_EQ(one[0], 'a');
}

TEST(IsolatedTest, AnErrorAboutPartsIsForWhoeverReadsThere) {
  const absl::Status kDamaged = absl::DataLossError("the first part");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       OpenIsolated([&](std::string_view, Inputs) -> Opened {
                         return std::make_unique<ReadDoes>(
                             4,
                             [](uint64_t, std::span<uint8_t> out) {
                               std::ranges::fill(out, uint8_t{'a'});
                               return absl::OkStatus();
                             },
                             [&](uint64_t offset, size_t) -> Parts {
                               if (offset < 2) return kDamaged;
                               return std::vector<uint64_t>{2, 4};
                             });
                       }));
  std::array<uint8_t, 1> one = {};
  EXPECT_THAT(bytes->ReadAt(3, one), IsOk());
  EXPECT_EQ(one[0], 'a');
  EXPECT_THAT(bytes->ReadAt(0, one), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(IsolatedTest, OneMayReadAnother) {
  const Functions functions = Isolated(
      Functions(std::make_unique<Does>(
          [](std::string_view, Inputs inputs) { return Join(inputs); })),
      1, 0);
  std::unique_ptr<const Bytes> a = InMemory("a");
  std::unique_ptr<const Bytes> b = InMemory("b");
  std::unique_ptr<const Bytes> c = InMemory("c");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> inner,
                       functions[0].Open("", std::array{a.get(), b.get()}));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> outer,
      functions[0].Open("", std::array{inner.get(), c.get(), inner.get()}));
  EXPECT_THAT(ReadAll(*outer), IsOkAndHolds("abcab"));
}

TEST(IsolatedTest, MaySpool) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenIsolated(
          [](std::string_view, Inputs inputs) {
            return Spool(testing::TempDir(), 3,
                         [abc = inputs[0]]()
                             -> absl::StatusOr<std::unique_ptr<ByteSource>> {
                           return std::make_unique<BytesSource>(*abc);
                         });
          },
          Own(InMemory("abc"))));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("abc"));
}

// What a library with a fault, or one that somebody made to do harm, may do.

TEST(IsolatedTest, ACrashIsAnError) {
  const std::array<void (*)(), 3> kCrashes = {
      [] { *reinterpret_cast<volatile int *>(uintptr_t{8}) = 1; },
      [] { __builtin_trap(); }, [] { std::abort(); }};
  for (void (*crash)() : kCrashes) {
    EXPECT_THAT(OpenIsolated([&](std::string_view, Inputs) -> Opened {
                  crash();
                  return InMemory("");
                }),
                StatusIs(absl::StatusCode::kInternal,
                         HasSubstr("ran does crashed with signal")));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         OpenIsolated([&](std::string_view, Inputs) -> Opened {
                           return std::make_unique<ReadDoes>(
                               1, [&](uint64_t, std::span<uint8_t>) {
                                 crash();
                                 return absl::OkStatus();
                               });
                         }));
    std::array<uint8_t, 1> one = {};
    for (int i = 0; i < 2; ++i) {
      EXPECT_THAT(bytes->ReadAt(0, one),
                  StatusIs(absl::StatusCode::kInternal,
                           HasSubstr("crashed with signal")));
    }
  }
}

// There is no proof, as crux-llvm does not follow a second process.
TEST(IsolatedTest, OneThatEndsSaysWhatFailed) {
  constexpr std::string_view kWhy = "the other process ended";
  EXPECT_THAT(
      OpenIsolated([](std::string_view, Inputs) -> Opened { ::_exit(0); }),
      StatusIs(absl::StatusCode::kInternal, HasSubstr(kWhy)));
  auto ends = [](uint64_t, std::span<uint8_t>) -> absl::Status { ::_exit(0); };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       OpenIsolated([&](std::string_view, Inputs) -> Opened {
                         return std::make_unique<ReadDoes>(1, ends);
                       }));
  std::array<uint8_t, 1> one = {};
  EXPECT_THAT(bytes->ReadAt(0, one),
              StatusIs(absl::StatusCode::kInternal, HasSubstr(kWhy)));
}

TEST(IsolatedTest, WritesToNoMemoryOfThisProcess) {
  static int decides = 1;
  int *shared = &decides;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       OpenIsolated([=](std::string_view, Inputs) -> Opened {
                         *shared = 2;
                         return InMemory(absl::StrCat(*shared));
                       }));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("2"));
  EXPECT_EQ(decides, 1);
}

// Each is tried in the other process, and has to fail there.
TEST(IsolatedTest, ReachesNothingElse) {
  std::string file = testing::TempDir() + "/kept";
  std::string directory = testing::TempDir();
  ASSERT_THAT(bedrock::WriteStringToFile(file, "kept"), IsOk());
  int opened = ::open(file.c_str(), O_RDWR | O_CLOEXEC);
  ASSERT_GE(opened, 0);
  // A number that the other process has no file of its own for.
  int open_here = ::fcntl(opened, F_DUPFD_CLOEXEC, 100);
  ASSERT_GE(open_here, 100);
  EXPECT_EQ(::close(opened), 0);
  const pid_t kThis = ::getpid();
  const std::vector<std::pair<std::string, std::function<bool()>>> kTries = {
      {"write to a file of this process",
       [&] { return ::pwrite(open_here, "lost", 4, 0) >= 0; }},
      {"open for writing",
       [&] { return ::open(file.c_str(), O_RDWR | O_CLOEXEC) >= 0; }},
      {"open for reading",
       [&] { return ::open(file.c_str(), O_RDONLY | O_CLOEXEC) >= 0; }},
      {"make a file",
       [&] {
         return ::open((file + "2").c_str(), O_RDWR | O_CREAT | O_CLOEXEC,
                       0600) >= 0;
       }},
      {"truncate", [&] { return ::truncate(file.c_str(), 0) == 0; }},
      {"remove", [&] { return ::unlink(file.c_str()) == 0; }},
      {"rename",
       [&] { return ::rename(file.c_str(), (file + "3").c_str()) == 0; }},
      {"name a file without a name",
       [&] {
         int made =
             ::open(directory.c_str(), O_RDWR | O_TMPFILE | O_CLOEXEC, 0600);
         return ::linkat(AT_FDCWD, absl::StrCat("/proc/self/fd/", made).c_str(),
                         AT_FDCWD, (file + "4").c_str(),
                         AT_SYMLINK_FOLLOW) == 0;
       }},
      {"stop this process", [&] { return ::kill(kThis, 0) == 0; }},
      {"start a process", [&] { return ::fork() >= 0; }},
      {"run a program",
       [&] { return ::execl("/proc/self/exe", "refold", nullptr) == 0; }},
      {"connect",
       [&] {
         std::array<int, 2> pair = {};
         return ::syscall(SYS_socketpair, AF_UNIX, 1, 0, pair.data()) == 0;
       }},
      {"run what it wrote",
       [&] {
         return ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED;
       }},
      {"run what it wrote, in two steps",
       [&] {
         void *memory = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
         return ::mprotect(memory, 4096, PROT_READ | PROT_EXEC) == 0;
       }},
  };
  for (const auto &[name, attempt] : kTries) {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<const Bytes> bytes,
        OpenIsolated([&](std::string_view, Inputs) -> Opened {
          return InMemory(attempt() ? "done" : absl::StrCat("errno ", errno));
        }));
    EXPECT_THAT(ReadAll(*bytes),
                IsOkAndHolds(absl::StrCat(
                    "errno ", name.starts_with("write") ? EBADF : EPERM)))
        << name;
    EXPECT_THAT(bedrock::ReadFileToString(file), IsOkAndHolds("kept")) << name;
  }
  // The same can be done here, or the test would show nothing.
  EXPECT_EQ(::pwrite(open_here, "lost", 4, 0), 4);
  EXPECT_EQ(::close(open_here), 0);
}

// The other process says what it likes to this one, in place of an answer.
TEST(IsolatedTest, BelievesNoAnswer) {
  struct Message {
    uint32_t kind;
    uint32_t number;
    uint64_t offset;
    uint64_t size;
  };
  constexpr int kSocket = 3;
  constexpr uint64_t kHuge = ~uint64_t{0};
  std::vector<Message> messages;
  for (uint32_t kind = 0; kind < 9; ++kind) {
    for (uint32_t number : {0U, 1U, 2U, ~0U}) {
      for (uint64_t offset : {uint64_t{0}, uint64_t{3}, kHuge}) {
        for (uint64_t size : {uint64_t{0}, uint64_t{1}, uint64_t{2},
                              uint64_t{4097}, uint64_t{1} << 21, kHuge}) {
          messages.push_back({kind, number, offset, size});
        }
      }
    }
  }
  auto lie = [](const Message &message) {
    EXPECT_EQ(::write(kSocket, &message, sizeof(message)),
              ssize_t{sizeof(message)});
    ::_exit(0);
  };
  int errors = 0;
  for (const Message &message : messages) {
    auto opened = OpenIsolated(
        [&](std::string_view, Inputs) -> Opened {
          lie(message);
          return InMemory("");
        },
        Own(InMemory("abc")));
    // Only that it was opened may be taken for an answer.
    EXPECT_EQ(opened.ok(), message.kind == 3) << message.kind;

    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         OpenIsolated(
                             [&](std::string_view, Inputs) -> Opened {
                               return std::make_unique<ReadDoes>(
                                   2, [&](uint64_t, std::span<uint8_t>) {
                                     lie(message);
                                     return absl::OkStatus();
                                   });
                             },
                             Own(InMemory("abc"))));
    std::array<uint8_t, 4> out = {9, 9, 9, 9};
    EXPECT_FALSE(bytes->ReadAt(0, std::span(out).first(2)).ok());
    // Nothing beside what was asked for is written.
    EXPECT_EQ(out[2], 9);
    EXPECT_EQ(out[3], 9);

    // It has parts, but does not say which when it is asked again.
    int asked = 0;
    ASSERT_OK_AND_ASSIGN(bytes, OpenIsolated(
                                    [&](std::string_view, Inputs) -> Opened {
                                      return std::make_unique<ReadDoes>(
                                          2,
                                          [&](uint64_t, std::span<uint8_t>) {
                                            return absl::OkStatus();
                                          },
                                          [&](uint64_t, size_t) -> Parts {
                                            if (++asked > 1) lie(message);
                                            return std::vector<uint64_t>{0, 2};
                                          });
                                    },
                                    Own(InMemory("abc"))));
    EXPECT_FALSE(bytes->ReadAt(0, std::span(out).first(2)).ok());
    ++errors;
  }
  EXPECT_EQ(errors, static_cast<int>(messages.size()));
}

TEST(IsolatedTest, PartsAreMadeAtTheSameTime) {
  // An input that answers only once four processes ask for it.
  absl::Mutex mutex;
  int asking = 0;
  const ReadDoes meets(8, [&](uint64_t offset, std::span<uint8_t> out) {
    absl::MutexLock lock(mutex);
    ++asking;
    auto all = [&] { return asking >= 4; };
    mutex.Await(absl::Condition(&all));
    absl::c_fill(out, static_cast<uint8_t>('a' + offset));
    return absl::OkStatus();
  });
  const Functions functions = Isolated(
      Functions(std::make_unique<Does>([](std::string_view, Inputs inputs) {
        // Parts of two bytes, each of which makes one read.
        return std::make_unique<ReadDoes>(
            8,
            [input = inputs[0]](uint64_t offset, std::span<uint8_t> out) {
              return input->ReadAt(offset, out);
            },
            [](uint64_t offset, size_t) -> Parts {
              std::vector<uint64_t> parts;
              for (uint64_t at = offset / 2 * 2; at <= 8; at += 2) {
                parts.push_back(at);
              }
              return parts;
            });
      })),
      4, 3);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      functions[0].Open("", std::array<const Bytes *, 1>{&meets}));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("aacceegg"));
}

// Where the parts of half a MiB begin that an object of 8 MiB has.
constexpr uint64_t kHalf = uint64_t{1} << 19;
Parts Halves(uint64_t offset, size_t /*most*/) {
  std::vector<uint64_t> parts;
  for (uint64_t at = offset / kHalf * kHalf; at <= 16 * kHalf; at += kHalf) {
    parts.push_back(at);
  }
  return parts;
}

TEST(IsolatedTest, TheEndStopsWhatIsReadAhead) {
  absl::Mutex mutex;
  int opened = 0;
  int endless = 0;
  // Byte 0 is read when it is opened, and byte 1 before a part without an end.
  const ReadDoes counts(2, [&](uint64_t offset, std::span<uint8_t>) {
    absl::MutexLock lock(mutex);
    ++(offset == 0 ? opened : endless);
    return absl::OkStatus();
  });
  const Functions functions = Isolated(
      Functions(
          std::make_unique<Does>([](std::string_view, Inputs inputs) -> Opened {
            std::array<uint8_t, 1> one = {};
            RETURN_IF_ERROR(inputs[0]->ReadAt(0, one));
            return std::make_unique<ReadDoes>(
                16 * kHalf,
                [input = inputs[0]](uint64_t offset,
                                    std::span<uint8_t> out) -> absl::Status {
                  absl::c_fill(out, uint8_t{'a'});
                  if (offset < 3 * kHalf) return absl::OkStatus();
                  RETURN_IF_ERROR(input->ReadAt(1, out.first(1)));
                  for (volatile int i = 0; true; i = i + 0) {
                  }
                },
                Halves);
          })),
      4, 2);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      functions[0].Open("", std::array<const Bytes *, 1>{&counts}));
  std::vector<uint8_t> out(3 * kHalf);
  ASSERT_THAT(bytes->ReadAt(0, out), IsOk());
  int opened_before = 0;
  {
    absl::MutexLock lock(mutex);
    auto both = [&] { return endless == 2; };
    mutex.Await(absl::Condition(&both));
    opened_before = opened;
  }
  bytes = nullptr;
  absl::MutexLock lock(mutex);
  EXPECT_EQ(opened, opened_before);
}

// How many times a function was opened, counted here by the reads of its input.
TEST(IsolatedTest, FewProcessesWait) {
  int opened = 0;
  const ReadDoes counts(1, [&](uint64_t, std::span<uint8_t> out) {
    ++opened;
    out[0] = 'x';
    return absl::OkStatus();
  });
  const Functions functions =
      Isolated(Functions(std::make_unique<Does>(
                   [](std::string_view name, Inputs inputs) -> Opened {
                     ASSIGN_OR_RETURN(std::string text, ReadAll(*inputs[0]));
                     return InMemory(absl::StrCat(name, text));
                   })),
               2, 0);
  std::vector<std::unique_ptr<const Bytes>> all;
  for (std::string_view name : {"a", "b", "c"}) {
    ASSERT_OK_AND_ASSIGN(
        all.emplace_back(),
        functions[0].Open(name, std::array<const Bytes *, 1>{&counts}));
  }
  EXPECT_EQ(opened, 3);
  // The process of the first has ended by now.
  EXPECT_THAT(ReadAll(*all[1]), IsOkAndHolds("bx"));
  EXPECT_THAT(ReadAll(*all[2]), IsOkAndHolds("cx"));
  EXPECT_EQ(opened, 3);
  EXPECT_THAT(ReadAll(*all[0]), IsOkAndHolds("ax"));
  EXPECT_EQ(opened, 4);
  // That of the second was used least lately.
  EXPECT_THAT(ReadAll(*all[2]), IsOkAndHolds("cx"));
  EXPECT_EQ(opened, 4);
  EXPECT_THAT(ReadAll(*all[1]), IsOkAndHolds("bx"));
  EXPECT_EQ(opened, 5);
}

TEST(IsolatedTest, OneThatIsOpenedAgainMustBeAsLong) {
  int opened = 0;
  const ReadDoes counts(1, [&](uint64_t, std::span<uint8_t> out) {
    out[0] = static_cast<uint8_t>(++opened);
    return absl::OkStatus();
  });
  const Functions functions = Isolated(
      Functions(
          std::make_unique<Does>([](std::string_view, Inputs inputs) -> Opened {
            std::array<uint8_t, 1> count = {};
            RETURN_IF_ERROR(inputs[0]->ReadAt(0, count));
            return InMemory(std::string(count[0], 'a'));
          })),
      0, 0);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      functions[0].Open("", std::array<const Bytes *, 1>{&counts}));
  EXPECT_THAT(ReadAll(*bytes), StatusIs(absl::StatusCode::kInternal,
                                        "does gave 1 bytes, and then 2"));
}

TEST(IsolatedTest, OneThatDiedWhileItWaitedIsStartedAgain) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenIsolated([](std::string_view, Inputs) -> Opened {
        // Its number.
        return InMemory(absl::StrCat(::getpid() + 1'000'000'000));
      }));
  ASSERT_OK_AND_ASSIGN(std::string number, ReadAll(*bytes));
  int first = 0;
  ASSERT_TRUE(absl::SimpleAtoi(number, &first));
  ASSERT_EQ(::kill(first - 1'000'000'000, SIGKILL), 0);
  ASSERT_OK_AND_ASSIGN(std::string second, ReadAll(*bytes));
  EXPECT_NE(second, number);
}

// Else the number of a process that died may be another's when it is stopped.
TEST(IsolatedTest, KeepsTheNumbersOfTheDead) {
  ASSERT_NE(std::signal(SIGCHLD, SIG_IGN), SIG_ERR);
  auto opened = OpenIsolated(
      [](std::string_view, Inputs) -> Opened { __builtin_trap(); });
  EXPECT_EQ(std::signal(SIGCHLD, SIG_DFL), SIG_IGN);
  // One whose number is gone has ended in no way that is known.
  EXPECT_THAT(opened, StatusIs(absl::StatusCode::kInternal,
                               HasSubstr("crashed with signal")));
}

// It would be held for good in a process that is a copy of this one.
TEST(IsolatedTest, ALockOfAnotherThreadIsNotHeldThere) {
  absl::Mutex lock;
  const Functions functions = Isolated(
      Functions(std::make_unique<Does>([&](std::string_view, Inputs) -> Opened {
        if (!lock.try_lock()) return InMemory("held");
        lock.unlock();
        return InMemory("free");
      })),
      1, 0);
  absl::MutexLock held(lock);
  absl::StatusOr<std::string> found = absl::UnknownError("It did not run");
  std::jthread([&] {
    Opened opened = functions[0].Open("", {});
    found = opened.ok() ? ReadAll(**opened) : opened.status();
  }).join();
  EXPECT_THAT(found, IsOkAndHolds("free"));
}

TEST(IsolatedTest, EndsWithTheProcessThatStartedIt) {
  std::array<int, 2> pipe = {};
  ASSERT_EQ(::pipe2(pipe.data(), O_CLOEXEC), 0);
  pid_t starts = ::fork();
  ASSERT_GE(starts, 0);
  if (starts == 0) {
    // The function has no end. When it has begun it reads its input.
    auto tells = std::make_unique<ReadDoes>(
        sizeof(int), [&](uint64_t, std::span<uint8_t>) {
          char ready = 'r';
          EXPECT_EQ(::write(pipe[1], &ready, 1), 1);
          return absl::OkStatus();
        });
    absl::StatusOr<std::unique_ptr<const Bytes>> opened = OpenIsolated(
        [](std::string_view, Inputs inputs) -> Opened {
          std::array<uint8_t, 1> one = {};
          EXPECT_THAT(inputs[0]->ReadAt(0, one), IsOk());
          for (volatile int i = 0; true; i = i + 0) {
          }
        },
        Own(std::move(tells)));
    ADD_FAILURE() << opened.status();
    ::_exit(1);
  }
  char ready = 0;
  ASSERT_EQ(::read(pipe[0], &ready, 1), 1);
  // It has those that `starts` started for children, once that is gone: the one
  // of the function, and the one that started it.
  ASSERT_EQ(::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), 0);
  ASSERT_EQ(::kill(starts, SIGKILL), 0);
  ASSERT_EQ(::waitpid(starts, nullptr, 0), starts);
  int stopped = 0;
  for (int i = 0; i < 2; ++i) {
    int status = 0;
    EXPECT_GT(::waitpid(-1, &status, 0), 0);
    if (WIFSIGNALED(status)) ++stopped;
  }
  EXPECT_EQ(stopped, 1);
  EXPECT_EQ(::close(pipe[0]), 0);
  EXPECT_EQ(::close(pipe[1]), 0);
}

TEST(IsolatedTest, LeavesNoProcess) {
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         OpenIsolated([](std::string_view, Inputs) -> Opened {
                           return InMemory("a");
                         }));
    EXPECT_EQ(::waitpid(-1, nullptr, WNOHANG), 0);
  }
  EXPECT_EQ(::waitpid(-1, nullptr, WNOHANG), -1);
  EXPECT_EQ(errno, ECHILD);
}

}  // namespace
}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the files that the test archives hold: make_members TEXT CODE NOISE
// MIXED.
// The same bytes each time, so that the archives are the same too.

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {
namespace {

// A generator whose numbers the C++ standard fixes.
using Random = std::mt19937;

constexpr size_t kTextBytes = 600'000;
constexpr size_t kCodeBytes = 200'000;
constexpr size_t kNoiseBytes = 100'000;
constexpr size_t kMixedBytes = 1'500'000;
constexpr size_t kLongNoiseBytes = size_t{24} << 20;

// Words of a small vocabulary, so that matches reach back all over the file.
std::string Text(Random &random) {
  std::vector<std::string> words;
  for (int i = 0; i < 900; ++i) {
    std::string word;
    for (size_t length = 2 + random() % 8; length > 0; --length) {
      word.push_back(static_cast<char>('a' + random() % 26));
    }
    words.push_back(word + " ");
  }
  std::string text;
  while (text.size() < kTextBytes) text += words[random() % words.size()];
  text.resize(kTextBytes);
  return text;
}

// Instructions that the branch filters of every processor find some of: calls
// to a few places, each encoded relative to where it stands.
std::string Code(Random &random) {
  std::string code;
  while (code.size() < kCodeBytes) {
    uint32_t here = static_cast<uint32_t>(code.size());
    uint32_t target = (random() % 16) * 4096;
    uint32_t distance = target - here;
    auto append = [&](uint32_t word, bool big_endian) {
      for (unsigned i = 0; i < 4; ++i) {
        unsigned shift = 8 * (big_endian ? 3 - i : i);
        code.push_back(static_cast<char>(word >> shift & 0xFF));
      }
    };
    // Each is 16 bytes, so that the next stays aligned for every processor.
    switch (random() % 8) {
      case 0:  // x86: CALL
        code.push_back('\xE8');
        append(distance - 5, false);
        code.append(11, '\x90');
        break;
      case 1:  // x86: JZ
        code.append("\x0F\x84");
        append(distance - 6, false);
        code.append(10, '\x90');
        break;
      case 2:  // ARM: BL
        for (int i = 0; i < 4; ++i) {
          append(0xEB000000 | (distance >> 2 & 0xFFFFFF), false);
        }
        break;
      case 3:  // ARM64: BL
        for (int i = 0; i < 4; ++i) {
          append(0x94000000 | (distance >> 2 & 0x3FFFFFF), false);
        }
        break;
      case 4:  // PowerPC: BL
        for (int i = 0; i < 4; ++i) {
          append(0x48000001 | (distance & 0x3FFFFFC), true);
        }
        break;
      case 5:  // SPARC: CALL
        for (int i = 0; i < 4; ++i) {
          append(0x40000000 | (distance >> 2 & 0x3FFFFF), true);
        }
        break;
      case 6:  // Thumb: BL, as two halves; RISC-V: JAL
        append(0xF800F000 | (distance >> 12 & 0x7FF) |
                   (distance >> 1 & 0x7FF) << 16,
               false);
        append(0x000000EF | (distance & 0xFF000), false);
        append(0x00000097 | (distance & 0xFFFFF000), false);
        append(0x000080E7, false);
        break;
      default:  // IA-64: a bundle with a branch in its last slot
        append(0x00000010, false);
        append(random() % 4, false);
        append(0, false);
        append(0x50000000 | (distance >> 4 & 0xFFFFF), false);
        break;
    }
  }
  return code;
}

std::string Noise(Random &random, size_t size = kNoiseBytes) {
  std::string noise(size, '\0');
  std::ranges::generate(noise, [&] { return static_cast<char>(random()); });
  return noise;
}

// Copies from up to 50,000 bytes back, each followed by a few random bytes, so
// that many of the symbols of a compressed stream are literals after a match.
std::string Mixed(Random &random) {
  std::string mixed = Noise(random).substr(0, 1000);
  while (mixed.size() < kMixedBytes) {
    size_t distance =
        100 + random() % std::min<size_t>(mixed.size() - 100, 50'000);
    mixed += mixed.substr(mixed.size() - distance, 4 + random() % 12);
    for (size_t count = 1 + random() % 3; count > 0; --count) {
      mixed.push_back(static_cast<char>(random()));
    }
  }
  mixed.resize(kMixedBytes);
  return mixed;
}

absl::Status Write(std::string_view path, std::string_view contents) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                O_WRONLY | O_CREAT | O_TRUNC, 0644));
  while (!contents.empty()) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::write(
                                       file, contents.data(), contents.size()));
    contents.remove_prefix(count);
  }
  return absl::OkStatus();
}

absl::Status WriteAll(std::span<char *const> paths) {
  Random random(20261227);
  RETURN_IF_ERROR(Write(paths[0], Text(random)));
  RETURN_IF_ERROR(Write(paths[1], Code(random)));
  RETURN_IF_ERROR(Write(paths[2], Noise(random)));
  RETURN_IF_ERROR(Write(paths[3], Mixed(random)));
  RETURN_IF_ERROR(Write(paths[4], Noise(random, kLongNoiseBytes)));
  // Of a CD: three sectors.
  return Write(paths[5], std::string(3 * 2352, '\0'));
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  if (arguments.size() != 7) {
    absl::FPrintF(stderr,
                  "usage: make_members TEXT CODE NOISE MIXED LONG_NOISE "
                  "SILENCE\n");
    return 2;
  }
  absl::Status status = refold::WriteAll(arguments.subspan(1));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_members: %s\n", status.ToString());
  return 1;
}

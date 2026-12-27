// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes files that RAR packs in all of its ways: make_inputs PROGRAM TEXT
// IMAGE SOUND TABLE CODE
// PROGRAM is one for x86, of which CODE gets a part. The others are made of
// integers and of numbers that the C++ standard fixes, so that they are the
// same each time.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"

namespace refold {
namespace {

using Random = std::mt19937;

void AppendNumber(uint32_t number, size_t bytes, std::string &out) {
  for (size_t i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>(number >> (8 * i) & 0xFF));
  }
}

constexpr std::string_view kLetters = "etaoinshrdlucmfwypvbgkjqxz";

// Sentences, whose words come the more often the earlier they are in a list,
// for which RAR takes PPMd.
std::string Text(Random &random) {
  std::vector<std::string> words;
  for (int i = 0; i < 1024; ++i) {
    std::string word;
    for (size_t length = 1 + random() % 9; length > 0; --length) {
      word.push_back(kLetters[random() % (4 + length * 2)]);
    }
    words.push_back(word);
  }
  std::string text;
  size_t line = 0;
  while (text.size() < 400'000) {
    // In a statement each, for their order.
    uint32_t number = static_cast<uint32_t>(random());
    uint32_t bits = 1 + static_cast<uint32_t>(random() % 10);
    std::string word = words[number % (1U << bits)];
    bool is_end = random() % 12 == 0;
    text += word + (is_end ? ". " : " ");
    if (text.size() - line > 70) {
      text += "\n";
      line = text.size();
    }
  }
  return text;
}

// A bitmap with 24 bits for each pixel, in smooth colours with some noise.
std::string Image(Random &random) {
  constexpr uint32_t kWidth = 420;
  constexpr uint32_t kHeight = 300;
  std::string pixels;
  for (uint32_t y = 0; y < kHeight; ++y) {
    for (uint32_t x = 0; x < kWidth; ++x) {
      uint32_t noise = static_cast<uint32_t>(random() % 3);
      AppendNumber(x / 4 + y / 5 + noise, 1, pixels);
      AppendNumber(x * y / 900 + noise, 1, pixels);
      AppendNumber(255 - y / 3 + static_cast<uint32_t>(random() % 2), 1,
                   pixels);
    }
  }
  constexpr uint32_t kHeader = 54;
  std::string out = "BM";
  AppendNumber(kHeader + static_cast<uint32_t>(pixels.size()), 4, out);
  AppendNumber(0, 4, out);
  AppendNumber(kHeader, 4, out);
  AppendNumber(40, 4, out);
  AppendNumber(kWidth, 4, out);
  AppendNumber(kHeight, 4, out);
  AppendNumber(1, 2, out);
  AppendNumber(24, 2, out);
  out.append(24, '\0');
  return out + pixels;
}

// Two channels of 16 bits: triangles of slowly changing length with noise.
std::string Sound(Random &random) {
  std::string samples;
  int32_t value = 0;
  int32_t step = 97;
  for (int i = 0; i < 100'000; ++i) {
    value += step;
    if (value > 9'000 || value < -9'000) {
      step = (value > 0 ? -1 : 1) * (60 + (i / 997) % 90);
    }
    for (int32_t divisor : {1, 2}) {
      int32_t sample = value / divisor + static_cast<int32_t>(random() % 33);
      AppendNumber(static_cast<uint32_t>(sample), 2, samples);
    }
  }
  std::string out = "RIFF";
  AppendNumber(36 + static_cast<uint32_t>(samples.size()), 4, out);
  out += "WAVEfmt ";
  AppendNumber(16, 4, out);
  AppendNumber(1, 2, out);
  AppendNumber(2, 2, out);
  AppendNumber(44'100, 4, out);
  AppendNumber(44'100 * 4, 4, out);
  AppendNumber(4, 2, out);
  AppendNumber(16, 2, out);
  out += "data";
  AppendNumber(static_cast<uint32_t>(samples.size()), 4, out);
  return out + samples;
}

// Records of 4 numbers of 32 bits that grow slowly, and then zeros.
std::string Table(Random &random) {
  std::array<uint32_t, 4> numbers = {5, 100'000, 7'000'000, 1U << 30};
  std::string out;
  for (int i = 0; i < 12'000; ++i) {
    for (uint32_t &number : numbers) {
      number += static_cast<uint32_t>(random() % 300);
      AppendNumber(number, 4, out);
    }
  }
  out.append(100'000, '\0');
  return out;
}

// What nothing packs.
std::string Noise(Random &random) {
  std::string out;
  while (out.size() < 5'000'000)
    AppendNumber(static_cast<uint32_t>(random()), 4, out);
  return out;
}

absl::Status MakeInputs(std::span<const std::string_view> args) {
  if (args.size() != 7) return absl::InvalidArgumentError("not 7 paths");
  ASSIGN_OR_RETURN(std::string program, bedrock::ReadFileToString(args[0]));
  Random random(1);
  RETURN_IF_ERROR(bedrock::WriteStringToFile(args[1], Text(random)));
  RETURN_IF_ERROR(bedrock::WriteStringToFile(args[2], Image(random)));
  RETURN_IF_ERROR(bedrock::WriteStringToFile(args[3], Sound(random)));
  RETURN_IF_ERROR(bedrock::WriteStringToFile(args[4], Table(random)));
  // Instructions, behind the headers and tables.
  constexpr size_t kFrom = 1'000'000;
  constexpr size_t kCode = 400'000;
  if (program.size() < kFrom + kCode) {
    return absl::InvalidArgumentError("the program is too short");
  }
  RETURN_IF_ERROR(
      bedrock::WriteStringToFile(args[5], program.substr(kFrom, kCode)));
  return bedrock::WriteStringToFile(args[6], Noise(random));
}

}  // namespace
}  // namespace refold

int main(int argc, char **argv) {
  std::vector<std::string_view> args;
  for (char *arg :
       bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    args.emplace_back(arg);
  }
  absl::Status status = refold::MakeInputs(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_inputs: %s\n", status.ToString());
  return 1;
}

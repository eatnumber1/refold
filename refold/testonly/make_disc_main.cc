// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes the binary files of a CD that nobody made, for the tests:
// make_disc SHEET (SECTORS FILE)... [SUBCHANNEL]
// The files are those of the cue sheet or GDI, in its order, each with its
// length, or the one of a CloneCD sheet (.ccd), with a file for its subchannel
// data.
//
// An audio track is of plucked strings, which FLAC finds as easy or as hard as
// it does music, or of noise if that is its title. The gap before a track is
// silent, but for that of the first, where discs hide a track. A data track has
// sectors with faults. All is made of integers and of numbers that the C++
// standard fixes, so that the bytes are the same each time.

#include <algorithm>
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
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"

namespace refold {
namespace {

using Random = std::mt19937;
using TrackType = CdSheet::TrackType;

constexpr size_t kSamplesInSector = kCdSectorBytes / 4;

// A string as Karplus and Strong model it: noise that goes round a delay line
// as long as the period, and is averaged each time.
class String {
 public:
  void Pluck(size_t period, Random &random) {
    line_.assign(period, 0);
    for (int32_t &sample : line_) {
      sample = static_cast<int32_t>(random() % 16'001) - 8'000;
    }
    place_ = 0;
  }
  int32_t Next() {
    if (line_.empty()) return 0;
    int32_t &here = line_[place_];
    place_ = (place_ + 1) % line_.size();
    int32_t sample = here;
    here = (here + line_[place_]) / 2;
    return sample;
  }

 private:
  std::vector<int32_t> line_;
  size_t place_ = 0;
};

void AppendStereo(int32_t left, int32_t right, std::string &out) {
  for (int32_t sample : {left, right}) {
    out.push_back(static_cast<char>(sample & 0xFF));
    out.push_back(static_cast<char>(sample >> 8 & 0xFF));
  }
}

// Three strings, one of them plucked every sixth of a second, at three places
// between left and right.
class Strings {
 public:
  void AppendSector(Random &random, std::string &out) {
    for (size_t i = 0; i < kSamplesInSector; ++i, ++time_) {
      if (time_ % 7'350 == 0) {
        strings_[time_ / 7'350 % 3].Pluck(80 + random() % 320, random);
      }
      int32_t low = strings_[0].Next();
      int32_t middle = strings_[1].Next();
      int32_t high = strings_[2].Next();
      AppendStereo(low + middle / 2 + high / 4, low / 4 + middle / 2 + high,
                   out);
    }
  }

 private:
  std::array<String, 3> strings_;
  size_t time_ = 0;
};

absl::Status AppendData(TrackType type, uint64_t sector_number, uint64_t place,
                        Random &random, std::string &out) {
  CdSectorKind kind = CdSectorKind::kMode1;
  if (type == TrackType::kMode2) {
    kind = std::array{CdSectorKind::kMode2Form1, CdSectorKind::kMode2Form2,
                      CdSectorKind::kMode2}[place % 3];
  }
  std::vector<uint8_t> payload(CdPayloadBytes(kind));
  // Few enough values that it can be compressed.
  std::ranges::generate(payload,
                        [&] { return static_cast<uint8_t>(random() % 16); });
  if (kind == CdSectorKind::kMode2Form1) payload[2] = 0x08;
  if (kind == CdSectorKind::kMode2Form2) payload[2] = 0x20;
  std::array<uint8_t, kCdSectorBytes> sector;
  CdAddress address = {0, static_cast<uint8_t>(2 + sector_number / 75),
                       static_cast<uint8_t>(sector_number % 75)};
  RETURN_IF_ERROR(RebuildCdSector(kind, address, payload, sector));
  // A wrong ECC, and a damaged sync pattern.
  if (type == TrackType::kMode1 && place == 5) sector[2'351] ^= 1;
  if (type == TrackType::kMode1 && place == 6) sector[3] ^= 1;
  out.append(reinterpret_cast<const char *>(sector.data()), sector.size());
  return absl::OkStatus();
}

struct Part {
  const CdSheet::Track *track;
  uint64_t start;
  // Where the gap before the track ends.
  uint64_t gap_end;
  bool is_noise;
};

absl::StatusOr<std::string> Content(std::span<const Part> parts,
                                    uint64_t sectors, Random &random) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    const Part &part = parts[i];
    uint64_t end = i + 1 < parts.size() ? parts[i + 1].start : sectors;
    Strings strings;
    for (uint64_t sector = part.start; sector < end; ++sector) {
      if (part.track->type != TrackType::kAudio) {
        RETURN_IF_ERROR(AppendData(part.track->type, sector,
                                   sector - part.start, random, out));
      } else if (sector < part.gap_end && part.track->number != 1) {
        out.append(kCdSectorBytes, '\0');
      } else if (part.is_noise) {
        for (size_t j = 0; j < kCdSectorBytes; ++j) {
          out.push_back(static_cast<char>(random() & 0xFF));
        }
      } else {
        strings.AppendSector(random, out);
      }
    }
  }
  return out;
}

uint8_t Bcd(uint64_t number) {
  return static_cast<uint8_t>(number / 10 * 16 + number % 10);
}

void AppendTime(uint64_t sectors, std::string &out) {
  for (uint64_t part : {sectors / 75 / 60, sectors / 75 % 60, sectors % 75}) {
    out.push_back(static_cast<char>(Bcd(part)));
  }
}

// The channels P to W of each sector, 12 bytes of each: P marks the gaps, Q has
// the place on the disc (ECMA-130, section 22), and the others are empty. Some
// sectors were read wrong.
std::string Subchannel(const CdSheet &sheet, uint64_t sectors, Random &random) {
  std::string out;
  size_t track = 0;
  for (uint64_t sector = 0; sector < sectors; ++sector) {
    while (track + 1 < sheet.tracks.size() &&
           sheet.tracks[track + 1].indexes.front().sector <= sector) {
      ++track;
    }
    const CdSheet::Track &here = sheet.tracks[track];
    uint32_t index = 0;
    uint64_t start = 0;
    for (const CdSheet::Index &known : here.indexes) {
      if (known.sector <= sector) index = known.number;
      if (known.number == 1) start = known.sector;
    }
    std::string channels(12, index == 0 ? '\xFF' : '\0');
    channels.push_back(here.type == TrackType::kAudio ? '\x01' : '\x41');
    channels.push_back(static_cast<char>(Bcd(here.number)));
    channels.push_back(static_cast<char>(Bcd(index)));
    // In the gap, the time to the start of the track.
    AppendTime(sector < start ? start - sector : sector - start, channels);
    channels.push_back('\0');
    AppendTime(sector + 150, channels);
    uint32_t crc = 0;
    for (char byte : std::string_view(channels).substr(12)) {
      crc ^= uint32_t{static_cast<uint8_t>(byte)} << 8;
      for (int bit = 0; bit < 8; ++bit) {
        crc = (crc << 1 ^ ((crc & 0x8000) != 0 ? 0x1021 : 0)) & 0xFFFF;
      }
    }
    channels.push_back(static_cast<char>(~crc >> 8 & 0xFF));
    channels.push_back(static_cast<char>(~crc & 0xFF));
    channels.resize(96);
    if (sector % 50 == 7) {
      channels[random() % 96] ^= static_cast<char>(1 + random() % 255);
    }
    out += channels;
  }
  return out;
}

absl::Status MakeDisc(std::span<const std::string_view> args) {
  if (args.empty()) return absl::InvalidArgumentError("no sheet");
  ASSIGN_OR_RETURN(std::string text, bedrock::ReadFileToString(args[0]));
  bool is_clone_cd = args[0].ends_with(".ccd");
  ASSIGN_OR_RETURN(CdSheet sheet, is_clone_cd ? ParseCcd(text, "image")
                                  : args[0].ends_with(".gdi") ? ParseGdi(text)
                                                              : ParseCue(text));
  args = args.subspan(1);
  if (args.size() != 2 * sheet.files.size() + (is_clone_cd ? 1 : 0)) {
    return absl::InvalidArgumentError("not a length and a path for each file");
  }
  std::vector<CueField> fields = ReadCueFields(text);

  Random random(1);
  for (size_t file = 0; file < sheet.files.size(); ++file) {
    std::vector<Part> parts;
    for (const CdSheet::Track &track : sheet.tracks) {
      if (track.indexes[0].file != file) continue;
      Part part = {.track = &track,
                   .start = track.indexes[0].sector,
                   .gap_end = 0,
                   .is_noise = false};
      for (const CdSheet::Index &index : track.indexes) {
        if (index.number == 1) part.gap_end = index.sector;
      }
      for (const CueField &field : fields) {
        if (field.track == track.number && field.name == "TITLE" &&
            field.value == "Noise") {
          part.is_noise = true;
        }
      }
      parts.push_back(part);
    }
    uint64_t sectors = 0;
    if (!absl::SimpleAtoi(args[2 * file], &sectors)) {
      return absl::InvalidArgumentError("a length is not a number");
    }
    ASSIGN_OR_RETURN(std::string content, Content(parts, sectors, random));
    RETURN_IF_ERROR(bedrock::WriteStringToFile(args[2 * file + 1], content));
    if (is_clone_cd) {
      RETURN_IF_ERROR(bedrock::WriteStringToFile(
          args.back(), Subchannel(sheet, sectors, random)));
    }
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char **argv) {
  std::vector<std::string_view> args;
  for (char *arg :
       bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    args.emplace_back(arg);
  }
  absl::Status status = refold::MakeDisc(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_disc: %s\n", status.ToString());
  return 1;
}

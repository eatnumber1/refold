// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_subchannel.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>

#include "refold/cd_sheet.h"

namespace refold {
namespace {

uint8_t Bcd(uint64_t number) {
  return static_cast<uint8_t>(number / 10 * 16 + number % 10);
}

void AppendTime(uint64_t sectors, std::string &out) {
  for (uint64_t part : {sectors / 75 / 60, sectors / 75 % 60, sectors % 75}) {
    out.push_back(static_cast<char>(Bcd(part)));
  }
}

void AppendCrc(std::string &q) {
  uint32_t crc = 0;
  for (char byte : q) {
    crc ^= uint32_t{static_cast<uint8_t>(byte)} << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc << 1 ^ ((crc & 0x8000) != 0 ? 0x1021 : 0)) & 0xFFFF;
    }
  }
  q.push_back(static_cast<char>(~crc >> 8 & 0xFF));
  q.push_back(static_cast<char>(~crc & 0xFF));
}

// Channel Q of a sector of `track`, whose index 1 is at `start`.
std::string ChannelQ(const CdSheet::Track &track, uint32_t index,
                     uint64_t start, uint64_t sector) {
  uint8_t control = track.type == CdSheet::TrackType::kAudio ? 0x00 : 0x40;
  std::string q;
  if (sector % 100 == 60) {
    q.push_back(static_cast<char>(control | 2));
    q += std::string_view("\x01\x23\x45\x67\x89\x01\x20\0", 8);
    q.push_back(static_cast<char>(Bcd((sector + 150) % 75)));
  } else if (control == 0 && index != 0 && sector % 100 == 90) {
    q.push_back('\x03');
    // A letter for each of the first 5 characters, of 6 bits, and digits.
    q += "\x5D\x76\x5D\x99\x26";
    q.push_back(static_cast<char>(Bcd(track.number)));
    q += std::string_view("\x10\0", 2);
    q.push_back(static_cast<char>(Bcd((sector + 150) % 75)));
  } else {
    q.push_back(static_cast<char>(control | 1));
    q.push_back(static_cast<char>(Bcd(track.number)));
    q.push_back(static_cast<char>(Bcd(index)));
    // In the gap, the time to the start of the track.
    AppendTime(sector < start ? start - sector : sector - start, q);
    q.push_back('\0');
    AppendTime(sector + 150, q);
  }
  AppendCrc(q);
  return q;
}

}  // namespace

std::string FakeSubchannel(const CdSheet &sheet, uint64_t sectors,
                           std::mt19937 &random) {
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
    channels += ChannelQ(here, index, start, sector);
    channels.resize(96);
    if (sector % 50 == 7) {
      channels[random() % 96] ^= static_cast<char>(1 + random() % 255);
    }
    out += channels;
  }
  return out;
}

}  // namespace refold

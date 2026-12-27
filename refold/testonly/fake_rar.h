// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes rar archives for tests that rar itself (real_rar.h) does not write, such
// as damaged ones. It packs nothing: what
// is to be packed comes from another (rar3_encoder.h), or is not packed at all,
// whatever the headers say.
#ifndef REFOLD_TESTONLY_FAKE_RAR_H_
#define REFOLD_TESTONLY_FAKE_RAR_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace refold {

struct FakeRarMember {
  std::string name = {};
  std::string contents = {};
  // What is stored for them, if they are packed.
  std::optional<std::string> packed = {};
  bool directory = false;
  // From 0, stored, to 5.
  int method = 0;
  // Of the unpacker; 0 for that of the format, 29 or 50.
  int version = 0;
  // The dictionary is the smallest that the format has, times 2 to this.
  int dictionary_bits = 0;
  bool solid = false;
  bool encrypted = false;
  // Take the place of what is right.
  std::optional<uint32_t> crc32 = {};
  std::optional<uint64_t> size = {};
  std::optional<uint64_t> attributes = {};
  // Says that it goes on from the volume before, wherever it is.
  bool continues = false;
  // Says that the size is not known, in RAR 5.
  bool unknown_size = false;
};

struct FakeRar {
  // 4 or 5.
  int format = 5;
  std::vector<FakeRarMember> members = {};
  bool solid = false;
  bool recovery_record = false;
  bool locked = false;
  bool encrypted_headers = false;
  // Of the archive itself, in RAR 5.
  bool metadata = false;
  // Whether the volumes of RAR 4 say which they are.
  bool numbered = true;

  std::string Bytes() const { return Files(0).front(); }
  // Volumes, each but the last with so many bytes of the members' contents.
  std::vector<std::string> Volumes(size_t contents) const {
    return Files(contents);
  }

 private:
  // One that is no volume for 0.
  std::vector<std::string> Files(size_t contents) const;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_RAR_H_

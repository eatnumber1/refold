// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What each function of a recipe makes, pinned: a store that was written by one
// refold is read by the next, so a function never makes anything else.
//
// If this fails, the change must not be released. What makes other bytes, or
// reads another form, is a new version of the function beside the old one, with
// a line of its own here. An output that changed is never put right here. A
// line goes only with its function, when the owner says that no store needs it.
//
// An input may change alone where a program of ours packs it, and packs it
// better now. The function still has to read what the old one packed, which
// this test then has no more of:
//
// - chd-image: ChdmanTest.RefoldReadsItsFile reads what chdman wrote.
// - unxz: xz's own files are read, and XzBlocksTest.XzCanReadIt.
// - gamecube-disc: GameCubeDiscTest.Version1MeansTheSameForever has an old map.
// - gcz: GczFunctionTest.Version1MeansTheSameForever has an old record and
// file.
// - subchannel: SubchannelCodecTest.Version1IsStillRead has old bytes.
//
// An archive's input may also change where its members get other names or other
// permissions, as when testonly/archives.bzl makes it in another way.
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/archive_functions.h"
#include "refold/byte_source.h"
#include "refold/cd_image_split.h"
#include "refold/chd_writer.h"
#include "refold/checkpoints.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/disc_functions.h"
#include "refold/file_bytes.h"
#include "refold/functions.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/hash.h"
#include "refold/rar_archive.h"
#include "refold/subchannel_codec.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/fake_disc.h"
#include "refold/testonly/fake_gamecube.h"
#include "refold/testonly/file_bytes.h"
#include "refold/testonly/own.h"
#include "refold/testonly/rar3_files.h"
#include "refold/testonly/rar5_files.h"
#include "refold/testonly/test_archives.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

struct Use {
  std::string parameters;
  std::vector<std::string> inputs;
};

absl::StatusOr<std::string> ReadTestFile(std::string_view name) {
  return bedrock::ReadFileToString(TestFilePath(name));
}

// Each decoder and filter, and blocks with several of them.
absl::StatusOr<std::vector<Use>> UsesOfUnpack() {
  std::vector<Use> uses;
  for (std::string_view name :
       {"arm",         "arm64", "armt",    "bcj",       "bcj2",
        "bcj_deflate", "copy",  "deflate", "deflate64", "delta",
        "end_mark",    "ia64",  "lzma",    "lzma2",     "mixed",
        "ppc",         "ppmd",  "riscv",   "sparc",     "stored"}) {
    ASSIGN_OR_RETURN(std::string archive,
                     ReadTestFile(absl::StrCat(name, ".7z")));
    ASSIGN_OR_RETURN(Archive7z read, ReadArchive7z(*InMemory(archive)));
    for (const absl::StatusOr<Block> &block : read.blocks) {
      RETURN_IF_ERROR(block.status());
      uses.push_back(
          {.parameters = UnpackParameters(*block, block->unpacked_size()),
           .inputs = {archive}});
    }
  }
  return uses;
}

// The same with checkpoints. They are an input, so the pin of the inputs says
// that they are still written as they were. If that changes, the old ones have
// to be read still.
absl::StatusOr<std::vector<Use>> UsesOfCheckpointedUnpack() {
  constexpr CheckpointSpacing kSpacing = {.bytes = 100'000};
  std::vector<Use> uses;
  for (std::string_view name :
       {"arm", "arm64", "armt", "bcj", "bcj2", "bcj_deflate", "copy", "deflate",
        "deflate64", "delta", "end_mark", "ia64", "lzma", "lzma2", "mixed",
        "ppc", "ppmd", "riscv", "sparc"}) {
    ASSIGN_OR_RETURN(std::string archive,
                     ReadTestFile(absl::StrCat(name, ".7z")));
    std::unique_ptr<const Bytes> bytes = InMemory(archive);
    ASSIGN_OR_RETURN(Archive7z read, ReadArchive7z(*bytes));
    for (const absl::StatusOr<Block> &block : read.blocks) {
      RETURN_IF_ERROR(block.status());
      uint64_t size = block->unpacked_size();
      ASSIGN_OR_RETURN(
          bedrock::FileDescriptor file,
          bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                    O_RDWR | O_TMPFILE | O_CLOEXEC, 0600));
      std::string parameters = UnpackParameters(*block, size);
      RETURN_IF_ERROR(WriteUnpackCheckpoints(
                          parameters, std::array<const Bytes *, 1>{bytes.get()},
                          kSpacing, file)
                          .status());
      ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> written, BorrowFile(file));
      ASSIGN_OR_RETURN(std::string checkpoints, ReadAll(*written));
      uses.push_back(
          {.parameters = parameters, .inputs = {archive, checkpoints}});
    }
  }
  return uses;
}

absl::StatusOr<std::vector<Use>> UsesOfUnrar() {
  std::vector<Use> uses;
  for (std::string_view name :
       {"test_read_format_rar5_compressed.rar",
        "test_read_format_rar5_multiple_files_solid.rar"}) {
    ASSIGN_OR_RETURN(std::string file, ReadTestFile(name));
    ASSIGN_OR_RETURN(RarArchive archive, ReadRarVolume(*InMemory(file)));
    uint64_t size = 0;
    for (const auto &member : archive.members) size += member.unpacked_size;
    uses.push_back({.parameters = UnrarParameters(
                        size, archive.header_ends.at(0),
                        archive.members.at(0).parts.at(0).header),
                    .inputs = {file}});
  }
  return uses;
}

std::vector<Use> UsesOfUnrar4(uint32_t seed) {
  Use use;
  uint64_t size = 0;
  std::string volume;
  std::vector<PackedRarMember> members;
  for (const Rar3File &file : RandomRar3Files(seed)) {
    members.push_back(
        {.size = file.contents.size(),
         .is_stored = false,
         .solid = file.solid,
         .parts = {{.offset = volume.size(), .size = file.packed.size()}}});
    volume += file.packed;
    size += file.contents.size();
  }
  return {{.parameters = Unrar4Parameters(size, members), .inputs = {volume}}};
}

absl::StatusOr<std::vector<Use>> UsesOfCheckpointedUnrar4() {
  constexpr CheckpointSpacing kSpacing = {.bytes = 50'000};
  // Of several files.
  std::vector<Use> uses = {UsesOfUnrar4(3).at(0), UsesOfUnrar4(7).at(0)};
  for (Use &use : uses) {
    ASSIGN_OR_RETURN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                  O_RDWR | O_TMPFILE | O_CLOEXEC, 0600));
    std::unique_ptr<const Bytes> input = InMemory(use.inputs.at(0));
    RETURN_IF_ERROR(WriteUnrar4Checkpoints(
                        use.parameters, std::array{input.get()}, kSpacing, file)
                        .status());
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> written, BorrowFile(file));
    ASSIGN_OR_RETURN(use.inputs.emplace_back(), ReadAll(*written));
  }
  return uses;
}

Use UseOfUnrar5(uint32_t seed) {
  Use use;
  uint64_t size = 0;
  std::string volume;
  std::vector<PackedRarMember> members;
  for (const Rar5File &file : RandomRar5Files(seed)) {
    members.push_back(
        {.size = file.contents.size(),
         .solid = file.solid,
         .parts = {{.offset = volume.size(), .size = file.packed.size()}}});
    volume += file.packed;
    size += file.contents.size();
  }
  return {.parameters = Unrar5Parameters(size, kRar5FilesDictionary, members),
          .inputs = {volume}};
}

absl::StatusOr<std::vector<Use>> UsesOfCheckpointedUnrar5() {
  constexpr CheckpointSpacing kSpacing = {.bytes = 50'000};
  // Of several files.
  std::vector<Use> uses = {UseOfUnrar5(3), UseOfUnrar5(7)};
  for (Use &use : uses) {
    ASSIGN_OR_RETURN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                  O_RDWR | O_TMPFILE | O_CLOEXEC, 0600));
    std::unique_ptr<const Bytes> input = InMemory(use.inputs.at(0));
    RETURN_IF_ERROR(WriteUnrar5Checkpoints(
                        use.parameters, std::array{input.get()}, kSpacing, file)
                        .status());
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> written, BorrowFile(file));
    ASSIGN_OR_RETURN(use.inputs.emplace_back(), ReadAll(*written));
  }
  return uses;
}

absl::StatusOr<bedrock::FileDescriptor> EmptyFile() {
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                   O_TMPFILE | O_RDWR, 0600);
}

absl::StatusOr<std::vector<Use>> UsesOfChdImage() {
  std::vector<Use> uses;
  // With tracks of data and of audio.
  for (std::string_view name : {"full", "mixed"}) {
    ASSIGN_OR_RETURN(FakeDisc disc, LoadDisc(name));
    MemoryBytes image({disc.image.begin(), disc.image.end()});
    BytesSource source(image);
    ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
    RETURN_IF_ERROR(
        WriteChd(disc.tracks, source, /*subchannel=*/nullptr, out).status());
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> chd, BytesOf(out));
    ASSIGN_OR_RETURN(std::string input, ReadAll(*chd));
    uses.push_back(
        {.parameters = ChdImageParameters(0, image.size()), .inputs = {input}});
    uses.push_back({.parameters = ChdImageParameters(5000, 100'000),
                    .inputs = {std::move(input)}});
  }
  return uses;
}

absl::StatusOr<std::vector<Use>> UsesOfSubchannel() {
  ASSIGN_OR_RETURN(FakeDisc disc, LoadCloneCdDisc());
  MemoryBytes original({disc.subchannel.begin(), disc.subchannel.end()});
  BytesSource source(original);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  RETURN_IF_ERROR(WriteSubchannel(source, original.size(), out).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed, BytesOf(out));
  ASSIGN_OR_RETURN(std::string input, ReadAll(*packed));
  return std::vector<Use>{{.parameters = "", .inputs = {std::move(input)}}};
}

absl::StatusOr<std::vector<Use>> UsesOfUnxz() {
  std::string content;
  for (uint64_t i = 0; i < 100'000; ++i) absl::StrAppend(&content, i * i, " ");
  uint64_t numbers = content.size();
  // Machine code of x86: calls of a few functions, and a number after each.
  for (uint32_t i = 0; i < 20'000; ++i) {
    uint32_t distance = i * 7 % 16 * 4096 - (i * 8 + 5);
    content.push_back('\xE8');
    for (int shift = 0; shift < 32; shift += 8) {
      content.push_back(static_cast<char>(distance >> shift & 0xFF));
    }
    content.append({'\x90', '\x6A', static_cast<char>(i * i % 15)});
  }
  // Each of the ways of WriteXzBlocks makes one of them the smallest.
  const std::array<uint64_t, 3> kGroups = {300'000, numbers - 300'000,
                                           content.size() - numbers};
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(
      WriteXzBlocks(*computing, *InMemory(content), kGroups, out).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed, BytesOf(out));
  ASSIGN_OR_RETURN(std::string input, ReadAll(*packed));
  return std::vector<Use>{{.parameters = "", .inputs = {std::move(input)}}};
}

// The records are what refold wrote on 2026-12-27, for streams of zlib.
absl::StatusOr<std::vector<Use>> UsesOfDeflatePack() {
  // Of level 6 and 9.
  std::string two;
  // Of several runs, and an empty stream, which is there as it is.
  std::string several;
  if (!absl::HexStringToBytes(
          "98957d988ff65fb0001207108c48108e03040c07108c48108e03040000001e15"
          "1bcab9a1b207e3343cbc000000000000000001151b0b000000000000004bb85c"
          "d6dfc3f2be769953549086888fd320e4af9914ae8cbbbed53bddd43885",
          &two) ||
      !absl::HexStringToBytes(
          "9756dbcf08aad73700d2c2420408303c029885f0124c92d52a808002b48f4205"
          "0c0b303c025f6dd83dd496a6b980800285ec400408303c025351287af502c5da"
          "808002aca80d0410303c040003000300000000d2c242e7b41b1181879c980500"
          "b48f42d8fa1914e49e93980a0085ec4090ee191397afecea0e00aca80deeaf05"
          "18d9a698f90cc980d4f7000000000000000004bdcd54500d00000000000000d5"
          "106ef2cf417ed5ca7948458ebc9efa53c7c466922f1f82ff146d42bec49fd7",
          &several)) {
    return absl::InternalError("not hexadecimal");
  }
  std::string numbers;
  for (uint64_t i = 0; i < 300'000; ++i) absl::StrAppend(&numbers, i * i, " ");
  return std::vector<Use>{
      {.parameters = "", .inputs = {"abcabcabcabcabcabca second one", two}},
      {.parameters = "", .inputs = {numbers, several}}};
}

// The same streams.
absl::StatusOr<std::vector<Use>> UsesOfDeflatePackWithSearched() {
  ASSIGN_OR_RETURN(std::vector<Use> uses, UsesOfDeflatePack());
  if (!absl::HexStringToBytes(
          "aef07a083b9321290f001207108c48108e03040c07108c48108e03040000001e"
          "151ccab9a1b2075b0439a1000000000000000001151c0b00000000000000ef9f"
          "0f30ad30398d135e8cc7f55c8b717c87804c5dc13ae039a5267cc2002063",
          &uses[0].inputs[1]) ||
      !absl::HexStringToBytes(
          "f5a3dc78fd2ededce0e194040097f3130408303c027afdae69e4508baceccbc6"
          "03808002ed8d11050e1f303c02c785079a843332f89c85bf03808002f8f31005"
          "0b07303c02aebe19b6cd85029ee5b6b703808002ae8611050a01303c02d4bc1a"
          "0391e9ae66d7a1a203808002a1e911050a01303c02149d635a8e22d86895fe9e"
          "03808002e6cc11050e1f303c020621e2b325f78daf86889f0380800282c41105"
          "0d1f303c0241c0e3cadd223b0b80c0a903808002c1b1110408303c020afe1575"
          "58b14f46e5c69f03808002c6ab11050900303c027bb2d47603f932afa8bca403"
          "808002e8ab11050c07303c025dbca344b7c157299fa1a103808002de9711050a"
          "03303c02facd2ac1835e526188b6a3038080028e8b11050b07303c02fcf45d42"
          "5a63ae1baac622808002a9451d11014cfb457311e55afda32d2008a97aab7a9a"
          "98635c2636f1129b090e000300030000000097f313a0b10815fddcc2b10c00ed"
          "8d11cef50618a495cae40600f8f310acfa0618b1f5b5f10100ae86119ef10618"
          "c2d8f38b0500a1e911f3f9061896a6b1b80900e6cc1183f50618fba9c40b0082"
          "c411bbf50618f0b598a50800c1b11188f00617de93ab77e7cfa41f08bc01e8cd"
          "9a02c6ab1199f20618a48a8a9f0600e8ab1181f60618be93f6930e00de9711a4"
          "f20618c6fcf2980b008e8b11f9ef0618b1ebbdcb0b00a945951c339ebccdd903"
          "d4bce8c171330e0000000000bb0100000000000000000000000000000dbdcd54"
          "cf020e000000000000006f718bd39104323b43d82afcee44a238cca2815e005e"
          "8a4c8fd16b081266e543",
          &uses[1].inputs[1])) {
    return bedrock::InternalErrorBuilder() << "not hexadecimal";
  }
  return uses;
}

// The records are what refold wrote on 2026-12-27, of archives that RARLAB's
// rar 4.20 made.
absl::StatusOr<std::vector<Use>> UsesOfRar4Pack() {
  // With PPMd in five chunks that go on with one model, over two files of which
  // the second one is solid, and a filter.
  std::string ppmd;
  // With LZ, of two files.
  std::string lz;
  if (!absl::HexStringToBytes(
          "00000126b61d000820000848e9780cd20c07613a41784bb36e9f520adaca2740bae7"
          "0b648a6271fbb800010080100001030200001500000000000000ffffffeffffffffe"
          "e2d5298e7008001c75986760cc6db581c41301000100801000010302000000010000"
          "000000007ffff807ff63b7ffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffff77ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "fffffffffffffffffffffffffffffffffffffffffffbf9bffffd9b7822ffffdef63f"
          "ffe00214ce877fa03bcc04ab0015f2612138899052af882701000100801000010302"
          "0000f0000000000000007ffff807fec777ffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffff77ffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "fffffffffffffffffffffffffffffffffffffffffffffffffffffffbf9bffffe0bc6"
          "280b28bfc4a579e00071d781cc3a010001008010000103020000f000000000000000"
          "7ffff807fe2b37ffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff77"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "fffffffffffffffffffffffffffffffffffbf9bffffb9ae82ddd98feee987fe00071"
          "d7d9904e010001008010000103020000fa000000000000007ffff807fd8ef7ffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffff77ffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "fffffffffffffffbf9bffff929c4fb76ffff5e0d7fe000f1ace877fa03bcc04ab001"
          "5f81000000c413b00754c1c3b3d40500c4138d0b9602cedfaa850800c413dd078602"
          "db8cd2ef0b00c413fe078602b696ccca0d00f108b9039002c3c9e7e60b687405c300"
          "0000000000000005d12586090d0000000000000049ed3ec1279fdc604849a1a873f4"
          "bb77050b01a159d29a0d9cfea1922d1ddb18",
          &ppmd) ||
      !absl::HexStringToBytes(
          "00000126b61d000820000848e9780cd20c07613a41784bb36e9f520adaca2740bae7"
          "0b648a6271fbb800010080100001030200000f00000000000000ffffffeffffffffe"
          "e2d800c46a75f1d0815bb8fc3e870855f297934ff3072226f87c890eebf8f1970000"
          "0000000f00000000000000ffffffeffffffffee580040d69d7c1f466c7ff1f029d18"
          "f251bcf98b540575fd110ab00dc44c2dcfc6ebc9d69d5be85708f575bde7e30a7166"
          "37c069b2c8bd96f711a3025490ef4eaeee9c8c69b5cc22f48f11618bc52073fd131d"
          "2d13c9a077a6d01d21aa48cd317de940fb612354b475044a1724f7ac02b875318639"
          "a063c0932a31dd04fba933beb205405318bd51af51730cb9cfbd7621c4192968bc82"
          "6ceb32e2e278d8a1341a513d769f01e37761b00d447f000000b817940b64c3ac99f8"
          "0d00c93f811dc201fe98dd9706bee129ad0000000000000000029528a6020d000000"
          "0000000098a35d019796a50fb19b1274138cbfc33194b55d75e31a9270d4e13a97fa"
          "6086",
          &lz)) {
    return absl::InternalError("not hexadecimal");
  }
  std::string contents;
  for (uint32_t i = 0; i < 1500; ++i) {
    uint32_t value = (i * i / 50 + i * 37) % 60'000;
    contents += static_cast<char>(value & 0xFF);
    contents += static_cast<char>(value >> 8);
  }
  for (uint64_t i = 0; i < 1200; ++i) absl::StrAppend(&contents, i * i, " ");
  return std::vector<Use>{{.parameters = "", .inputs = {contents, ppmd}},
                          {.parameters = "", .inputs = {contents, lz}}};
}

absl::StatusOr<std::vector<Use>> UsesOfGameCubeDisc() {
  std::string image = MakeGameCube({.files = MakeGameFiles(3, 10'000),
                                    .gap = 5'000,
                                    .size = size_t{1} << 20});
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSIGN_OR_RETURN(SplitDisc split, SplitGameCubeDisc(*file));
  Use use = {.parameters = "", .inputs = {std::move(split.map)}};
  for (const std::unique_ptr<const Bytes> &part : split.data) {
    ASSIGN_OR_RETURN(use.inputs.emplace_back(), ReadAll(*part));
  }
  return std::vector<Use>{std::move(use)};
}

absl::StatusOr<std::vector<Use>> UsesOfCdImage() {
  std::string image = MakeCdImage() + "end";
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSIGN_OR_RETURN(SplitCd split, SplitCdImage(*file));
  Use use = {.parameters = "", .inputs = {std::move(split.record)}};
  for (const std::unique_ptr<const Bytes> &stream : split.streams) {
    if (stream == nullptr) return absl::InternalError("not every stream");
    ASSIGN_OR_RETURN(use.inputs.emplace_back(), ReadAll(*stream));
  }
  return std::vector<Use>{std::move(use)};
}

// Without a rest, and with one.
absl::StatusOr<std::vector<Use>> UsesOfGcz() {
  ASSIGN_OR_RETURN(std::string gcz, bedrock::ReadFileToString(
                                        "refold/testonly/gamecube/moved.gcz"));
  std::vector<Use> uses;
  for (const std::string &file : {gcz, gcz + "more"}) {
    std::unique_ptr<const Bytes> bytes = InMemory(file);
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> image, OpenGczImage(*bytes));
    ASSIGN_OR_RETURN(SplitGczFile split, SplitGcz(*bytes, *image));
    Use &use = uses.emplace_back();
    ASSIGN_OR_RETURN(use.inputs.emplace_back(), ReadAll(*image));
    use.inputs.push_back(std::move(split.record));
    if (split.rest == nullptr) continue;
    ASSIGN_OR_RETURN(use.inputs.emplace_back(), ReadAll(*split.rest));
  }
  return uses;
}

// What refold wrote on 2026-12-27 for an I, a P and two B slices of 6 random
// macroblocks each, with their lengths and "sound" before each.
absl::StatusOr<std::vector<Use>> UsesOfH264Pack() {
  std::string rest;
  std::string record;
  if (!absl::HexStringToBytes(
          "0000000967640028ac1b94d6400000000468ee38b0736f756e64736f756e6473"
          "6f756e64736f756e64",
          &rest) ||
      !absl::HexStringToBytes(
          "42f5b24472bcbb4bc9a78301e0d2d6a90f4bc1b483bc4105f9648f4347e99940"
          "0f9bde8333159bf6e4059fae4be144c0c9a7baadc00ac05d6e1f294c37676d8c"
          "a4085b40f370200dc2ba2bedbaf122c334c31ea576f02e813cbc924ccd1568d4"
          "0a31038853d4364fc7520c500adc7938db6b8bbc6b55d5ae2ccf951d99b77f31"
          "47937a4fb598daa570380da9357863011f05dfcc4ec1fdb4fb418d901936c222"
          "37fd60bc366d6346d88051edd9374c008745a40a28952f9a3df5596df8f93e22"
          "5ee4cc64730d0651ea1e04ddfc6b2a11f126c3dd2957074c9a5684c1b80b4264"
          "fc9727f5dcf3cbd98300ad91fa9bd0dcb993a69b73971b1eef17a6d77a268bc4"
          "1378217b1bb11a2a34dac71852e1317bc56d11437cde68981da885b51fdb3376"
          "64831a89ea6a369fb5645fbe1086a518ca239fa38d7639b27bdcbddb2f9d3f89"
          "0ea7b910401f1297b6c099c8524a73484b2da2051dcb304683059266257ac40b"
          "ea96c113611a33e2ca7e104e8ff4fcc50c9aa849aa19104e499185ccbef015c1"
          "1848ff62e0b2362487f9104f25c5d95cc4fd3ed8a5a4b442dc711bf7a52a0c40"
          "d706eec2884ec17423c16653e687c69126556871a86d1ade549c723b32427972"
          "84cae569ee29714d9f683ce87b8a8f352140fe50a95d32563e4b3db74f6bbf0a"
          "cab2539f02ec5c693c7859091f4d8b7a25b6f4e35a89de4cc9ce6c1ea314f350"
          "4e34c07247129e5411e49818d84a83108e6972d240e84eaaa517ac3cfefcfa92"
          "e35a67e38e1e9d6835fa16699db25cb9677cc7d3de4f75504bc610273477d7e8"
          "76c5eabdd10477ab6229fd5ad95b0fae2ba45aa9d5a60d6cb10c6e1e1371dae0"
          "d0467aee53e610b18bb5304fa4f6d1149c8488b63354366af3e416f807c87422"
          "8c174487d195db8b391e07533f87a7ae7e58b46a3fcca3a6f0efe4387f91309e"
          "196dac96afd4eef7fb252b65e462a381f4f34867b214e20a3dd546a56f3cec3e"
          "f7386782cd601cf2528117dc0f319c235a3f743e46672d20cfe42f22167ee63e"
          "d4dcebd948fa101cf24d86f023ac000af010429ebcfd0d499110a8627c66a0bb"
          "683e802d618f76636e12807f5cbb93395a986867e0c20e83b9213d641f81dd8d"
          "3f31aeb0df83d86e7408dbd540269aafa5a24000ccd8a09a2e26c665de44533f"
          "304c4db0e0106bbd9e767942e85943435318c4a0071e5dde8fe0e955799505ea"
          "8b7475e6a46f993067752faef75c4a33f5301c16895bb5522f21822529778713"
          "9f7747f5908c12b6cfd60eb797577089ded80b5642e03f12c2c3bc4175b081b8"
          "d8de21667544f218b2b6910b7b698682232551726e1c3e85ca06ff2d8310eab0"
          "5a53903f9285058864d7cd1089ea98561530d788f88160b261987e81bb547c20"
          "d4766fe1d1035652e59bcf648aacaaae6cae2683b0d503a3753ecd5f8ecdabc1"
          "4d1d4ee5b427380b2def7c8ab2e52796760e5853720db65ca4da3900a1fd193e"
          "67c6735d91f53986005ac551e2e04d6d21dcc69336173c229c3322a4081b59f0"
          "a463a080e8689cd5fad6124d9ac851fff19a7aba6da85dd3446cbe31cddefa76"
          "02dd699445a37ba924ab7f4fdf1b4fd200ddc9363e8741f7fe163b90815a4718"
          "2dcd961b49be6e2f4615f4d702c2bceb3706b088b6bfab551146e3605a4ac1ea"
          "90c4e33ba22d092d1b566bf79f4f2b80988fd02ddacb47bb4cb4aeaf1fa5da9f"
          "561ff1bbf1c295956c3e98d4c3c66d4ae314c573d2632e38adb2c91c639f3c72"
          "7535800e67399f6d6b3fdfb13a50a11e69b0a5825fed3f067c6699a91a5ec437"
          "ff60f54f1641bb874ecbfa72781822e80eef0000002480068105d7fba5360005"
          "a5069105c1d387e705a03eae941d000000000000000708000000000000006400"
          "28ac1b94d640080300000000000000ee38b002a50c920a2a0000000000000063"
          "e75781b064a520f1957f3f1aa14c7baf839788b40fa3f0cfdeecd46d8da0cc",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {rest, record}}};
}

// What refold wrote on 2026-12-28 of a slice of each type, of random blocks.
absl::StatusOr<std::vector<Use>> UsesOfH265Pack() {
  std::string rest;
  std::string record;
  if (!absl::HexStringToBytes(
          "0000001a420101040800000300900000030000030078a0c845c5ead269200000"
          "00084401c17338804240736f756e6473736f756e6473736f756e6473",
          &rest) ||
      !absl::HexStringToBytes(
          "426b4c3914b0e53141053c422216e0d1307873b2f2ef4c1cc5f3ec8656983256"
          "9b986d3c22a535ed55964a5bdf9db99a9b2d6ef49b95c01feb51c6acde2902e8"
          "96f4910a864bb8113c5245b794801f51b8fc966b2710d2a0449000a0d5f9fb3d"
          "8772b6debce4e3fb74bb1ce6a2ee81e879363b896cc81697bae6d01935bab43c"
          "359f1ecb33fa31c60135cb6b9837c3a3d9ddcb331f52cfd4fe1a55199954bf47"
          "5f0128b48e5cc6542aa1e164c1387e4639cbaeb76fcc414a780fd59c9a661576"
          "b91e15002109fb65ea35b6c2e325e7ac11afc06cdcd22758787c9cba3f751cf8"
          "5c8bc3121155167e0beffa82dec7c5f07d7b8e5bb521689a3f1ef1be13d9902e"
          "5baf8045e2d8660073e247cc22f5b2228989b5d912b231992931f30000003cce"
          "029b0297e0c9ad01921e65e62d00000000000000211500000000000000010408"
          "00000090000000000078a0c845c5ead26920220600000000000000c173388042"
          "4001ce029b023a000000000000009ee40b088f8aa28b33313d23bea9f74a8de6"
          "9731887a70b3f49767ab542f4c97",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {rest, record}}};
}

// The same slices at the faster level.
absl::StatusOr<std::vector<Use>> UsesOfH265FastPack() {
  std::string rest;
  std::string record;
  if (!absl::HexStringToBytes(
          "0000001a420101040800000300900000030000030078a0c845c5ead269200000"
          "00084401c17338804240736f756e6473736f756e6473736f756e6473",
          &rest) ||
      !absl::HexStringToBytes(
          "4989b380a69d736c633d650632726452441b41184ccb2a4283ceda6d9f756f9f"
          "c0fd52d5f1d4fef39b1483a58f432c947a7d7454fa4fc4f9c7db588c8fae476f"
          "ecae32db5364728268a31feeb5592aedd1b32419f6fc12e2e58a38a185ef0b64"
          "c89827e7aab24a7f15d21cc1a90c717a01804a7c771f16449a93511e54a08880"
          "7d0c25af65be8506173f8b2a41314b6220af7378ac4b64165857276badc9bbe7"
          "155855369ff111304f0d6cc96e86ffd4989e6db855046f224f08973069f0d482"
          "df098897baf29ae57050ed3c671f44fa690be12639dd35fc1f9388f73a46bbe5"
          "a21ac7a4cbb57be26168f1a03f129a7700d48a831a666dc218025d7f80dedd18"
          "7e8605037793c62c29c12ecd9f88c5000f0000003cce02910297e0c9ad01dc41"
          "15422d0000000000000021150000000000000001040800000090000000000078"
          "a0c845c5ead26920220600000000000000c1733880424001ce0291023a000000"
          "000000003d8ea4667e863449ab35e3b6889b2bd2153a8a9fde93f8f760b346ac"
          "ad9a6a29",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {rest, record}}};
}

// What refold wrote on 2026-12-28 with JpegLevel::kQuick for a picture of 160
// by 160 samples, of quality 60, with a marker after every 9 MCUs. It is two
// chunks.
absl::StatusOr<std::vector<Use>> UsesOfQuickJpegPack() {
  std::string rest;
  std::string record;
  if (!absl::HexStringToBytes(
          "ffd8ffe000104a46494600010100000100010000ffdb0043000d090a0b0a080d0b"
          "0a0b0e0e0d0f13201513121213271c1e17202e2931302e292d2c333a4a3e333646"
          "372c2d405741464c4e525352323e5a615a50604a51524fffdb0043010e0e0e1311"
          "13261515264f352d354f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f"
          "4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4fffc000110800a0"
          "00a003012200021101031101ffc4001f0000010501010101010100000000000000"
          "000102030405060708090a0bffc400b5100002010303020403050504040000017d"
          "01020300041105122131410613516107227114328191a1082342b1c11552d1f024"
          "33627282090a161718191a25262728292a3435363738393a434445464748494a53"
          "5455565758595a636465666768696a737475767778797a838485868788898a9293"
          "9495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9"
          "cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffc400"
          "1f0100030101010101010101010000000000000102030405060708090a0bffc400"
          "b51100020102040403040705040400010277000102031104052131061241510761"
          "711322328108144291a1b1c109233352f0156272d10a162434e125f11718191a26"
          "2728292a35363738393a434445464748494a535455565758595a63646566676869"
          "6a737475767778797a82838485868788898a92939495969798999aa2a3a4a5a6a7"
          "a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4"
          "e5e6e7e8e9eaf2f3f4f5f6f7f8f9faffdd00040009ffda000c0301000211031100"
          "3f00ffd9",
          &rest) ||
      !absl::HexStringToBytes(
          "0006eb1c0a01000000000088a7acd9f92807a6c943acd00396988075e3e7c246"
          "b25d8e947d77bd4ada884eb29e65093cfa3a8379cd2f8c4119ff13c66a6b318f"
          "be8f9e35ef0bd18e94fa800fb6aaf361fa58fe77f088c32a29859401dd733ba5"
          "e6fa982eeff0059db1e3b4a0481d460bee2e56ec50be086278319cd59d33d148"
          "e00f967747efd0845ce580ffd7a8ced5a25db31bb846202a2924f9199f067625"
          "3d6ed26ac29a0248f8b070396558283d4ad0fb3054f8dc33b4c225e733a0841b"
          "7d32654d573d5c59d48822974014ad1ff252ef395ef55168854257ae90be87f2"
          "0fed55d315993caa6c8b963a60fe04496ac890646f98aeaa882b14ed7549ec6e"
          "90907ae869b45ec1d811627aedafb7f8e93e13e59d70b57876b5296e0f4ccc93"
          "a767127a459ceff08afd53fba7971bb40aa5a285493aa8796887e27aea1a303a"
          "033666ae91d27fd57c4e5e2da395c1df278f67737ed894a4b2bbd194cd168e72"
          "19bf460a9d9c3fbff51d823f67c65d0756224d0adc8b9b11a0b69f906903266e"
          "15ed395b1af73af7439a0209a9b8bc21bcc7a3a6f35add55b219d1bea05e8280"
          "51fbc340cf484c51bf79c745db642af6cd35cafd20a3e8426bfbeb6ac24af79d"
          "3af173f68870a727f861088f4483a5c62cbb08d4d82c9a363e8d4dee57ed8ec4"
          "2e32003abbcaf425ddc4122e3050ddaeb0349103759f6265016e56200d0d4c3e"
          "a168ef83d5c2eaed371ac177735dc385cfe542d6858e8470e2e7c369631fd275"
          "ca0254c1d200b43d7619d9fa2e8b601a5dd5f311195a9106fe06bc1d0e5cf396"
          "1a80b8c5025e2089aacb83a53922131aeb7bf6b73dd8d9a06d2e5cac384a13e1"
          "e1864316e4dfc6f6f4e3b6eb0804e7970aecbfc32c92bd76ed2b8ceb7564ce3e"
          "e849052db6c8261f84e48a66c8ef4101e011b1827b04fdb4f1cb855d31595f92"
          "9e7142b3e01f92ee68a3fc2bde8f86fc8e8a39e6fe765f4f59f76772a08294db"
          "a07ec56ea6a2b76d12a48664cbba51b80512558f5f03507379c5d115be37f13a"
          "a0134d3cd0597a764f7c20bc082f7a7e69751fe2b164f0fb5dcd1ce79389641a"
          "f59db2d8ca78b269714e893bb0842b4382d66b106b573d38bcf7324d9e4ff670"
          "e9d49e1eb7466b29fbeef5a05044073c2f09f021729fc5014021d02591d47565"
          "50a1c83d7356544f552976dee5ff4fd610b10fd9950b0d88bcf1694aeb43f1fc"
          "60fce3fde79cf088781b17098ddbede9ce956f3ac87af57771d50e6d1db77245"
          "2c1bb0fb1d111c8553923fcf14f62e55b11ced722f2172a847fb0a8d16657e78"
          "b7e25f6f86a66c8f8bb7cfca259a1a721c256bf61466309b3c6a3e9277f2ef29"
          "a99f9cb724116c680a976b5a8fcc9f862d4791cbf872596619d73eefff109be3"
          "fbbe1da305e7b140bcab5faf34130c91b47880d84add8e71049467f068335fe0"
          "82c276f11171d95f320604f0150a0100000af8ff0307d552aa4f3ed64407c94f"
          "d7245e6a419a05d2eeeaf29e9f4f4eb0d2e91339e673349212afa4631c926a17"
          "e7870d0dfee087db76ee6ff3f9a23a49b851ad78df6eb078223da2b3903bc9f3"
          "7de933dcc0865ce32ab59314a30c73b29869433a1f856cecf9edefbff1da7dda"
          "44209d59b366f751f8a945a1439e1fb152bdf8c6bec6faee4c641ec9f6b5cced"
          "f3b1dd081478953fd5bd4e142e3237d1f5ea6ae72458da30f1bf36f7deac4770"
          "18839369ff86ac4b0bb85ad467ff4c9f5fdcbe6bd197650dc2af211c0665af80"
          "11883924f396b6dc3fc7bac2051097ccc16256e766cc905860a0ee79e2ec95b3"
          "91fb7cdcbc76f4abaeef966fbfa1997c67847efdd7f581ae1452a87a99911845"
          "69c893001744d05ac86f79af76cf2590fd0c59c451a9021ee6c80de4e73b8af3"
          "4d83ce92b1338c4c9a7a0365741e49568d81a120b7b60fd87263e13d9b8c45c7"
          "38b9c07050b5076e98a7dbbbe4103b1547e25c2b64df80e2f3c4ac6cb4d0940a"
          "b4fef20a548d937514925f0de30d36447605d1ff29c987f4a64fc6607e1d07e3"
          "7f34f283cf5979a4ef889965bbafe4a58dcbe14d4b458dfc843beec8ea029888"
          "728c6e3f3fbfa4b1e4c3c49d2f59e7831354fc060fc9e2230c04217fe1301f09"
          "6fe82f540c0f6f749bd24e1337583a0cd8bfede54343d0f43dce10d61ecd155d"
          "6d885b42a969b12049dd4fc34301720454b8ff1362b759393fe0a8937c0418af"
          "8fca972043efb9308ee4aad0c4eb62c48da531662a12c4905487b1efaa68696f"
          "503470ef89d94d480134b10cedea110fd75314b334c80358882cfbc76a56666f"
          "63ffc852aa50fe53813f30b2206d642007101d6f7a5f0f4b1149ad3253bd5054"
          "03d3bea49f5e5dded60c4f8125a8093668c8618bd3ce49761e27804e44d4400c"
          "9c61ba0b203ae6393dc0b06197580592617447750e5a7ec16718184d791ada0c"
          "0a2d847dbec3cc627a64bf0e3ccc61c6218822bb74300406a887e712296e59c6"
          "a69926ff2d41a1d445d388e8030979ae3000d9a745f0aacbd271cf44e3089c9f"
          "f99e86376d619e9365dca2d522d402442e50c51e5c74cd648e4d06f0664b5c00"
          "0000f504f50400d2f9cd890ac109e104cc0c890899f8b9c20ec109e104a30996"
          "06a88eccb70d00020200fd8bcaef026f3ef090000000000000000004e61a9f0e"
          "0d00000000000000ca9b751b236276aabfeb32bffc42d47ca8186ce5963fbfe0"
          "17c73dfa0ed53cb3",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {rest, record}}};
}

// What refold wrote on 2026-12-28 for a picture of 72 by 56 samples in three
// colours, of quality 92, with a marker after every 7 MCUs. It is two chunks.
absl::StatusOr<std::vector<Use>> UsesOfJpegPack() {
  std::string rest;
  std::string record;
  if (!absl::HexStringToBytes(
          "ffd8ffe000104a46494600010100000100010000ffdb004300030202020202030202"
          "020303030304060404040404080606050609080a0a090809090a0c0f0c0a0b0e0b09"
          "090d110d0e0f101011100a0c12131210130f101010ffdb0043010303030403040804"
          "0408100b090b10101010101010101010101010101010101010101010101010101010"
          "10101010101010101010101010101010101010101010ffc000110800380048030121"
          "00021101031101ffc4001f0000010501010101010100000000000000000102030405"
          "060708090a0bffc400b5100002010303020403050504040000017d01020300041105"
          "122131410613516107227114328191a1082342b1c11552d1f02433627282090a1617"
          "18191a25262728292a3435363738393a434445464748494a535455565758595a6364"
          "65666768696a737475767778797a838485868788898a92939495969798999aa2a3a4"
          "a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1"
          "e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffc4001f0100030101010101010101"
          "010000000000000102030405060708090a0bffc400b5110002010204040304070504"
          "0400010277000102031104052131061241510761711322328108144291a1b1c10923"
          "3352f0156272d10a162434e125f11718191a262728292a35363738393a4344454647"
          "48494a535455565758595a636465666768696a737475767778797a82838485868788"
          "898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6"
          "c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9eaf2f3f4f5f6f7f8f9faffdd00"
          "040007ffda000c03010002110311003f0063cf1751f1af89f8d1b4ff00f8472c589f"
          "f4ad462125db7fb90676a618153bcf2ac0ad6a689e11d0b43b93a824735e6a2e46fb"
          "fbe97ed170dd40f98fddf95b6fca064019ce2bf45acefab3cad51be26c1d87e50393"
          "8ef4dfb60042ee2c09c7cdce3dbdabcbaac698875051bb71c127a8ff003e951b6a5d"
          "499081df9f4af32aea6aba33ffd3adfda592773e4f23d4540da9e3e52fd4f38c57cd"
          "d5dcf361d9113ea59240218f4c8e314570cf47a2fc8e88bec5f91c062d9e7b7604e6"
          "a0966504923039079afd16a9e4903dce0f07047e95035e1fe1210f6fcbb57975ae81"
          "5fa9564bfe48127ca0639efe955e5d480047f9ff003ed5e654368ee412df8008df95"
          "3f74673fe7ff00d555df52dc39c67d33c579d519d1049ee54bcd7acf4eb592ef50bc"
          "8adedd31ba499c220c9c0cb1381924515c3522dbbc51ba67ffd9",
          &rest) ||
      !absl::HexStringToBytes(
          "0005d2100c010000000000285f04422de7adedc54ad53a561ac5926c152fe2ba"
          "3e4c68236ae2a6d435820cdd91650baecda90fff3efa522e94b643dc6232945e"
          "8dbc8bea4f893658f4fff47c72a21ff02c65bbcf8af512ba7f2c7ff340415d58"
          "b19a033185daf2b7e50aecdab67abd0c8515cfbb53ba5ffbb6e00ff6e746d08f"
          "ec3b555645cff51be2f14996e071770ca4730a84727974746d32f7085016609c"
          "6a5899fa31b35e143c1125176839d2afc38029694348174757b21dad86fbd984"
          "16dbbc4045aca5ff1358233585f20796ae0f44df04e1a5df3a219b2f9bc8c6bb"
          "c6a67a954df56c86190436016f889bf7b21bd4784d50db8e3ca7d958e7802868"
          "608e503235e4642ce6b4a5fc0a353d82dc30ce5f20009e0a01485a927c2773a6"
          "9216cac4ac2cf853ea2357e2d1711d4a557731fb0dccf99c793076c6403764aa"
          "ce11dddd44eb3d3f5e5d6c931f60e0dd3fdf67e44447f0686d647e689f518400"
          "b69b6edb14dedc584fa3ef08153d1013e40a3e895f0315d8f2c3267213c55fd0"
          "d1c50839e513f03cc092564830e733b99a4096aa83a3616fa955b3aa06dbeb66"
          "c9096108ee8b638496d60f03b33d8634bc080abf1192037d8fc820adfa410578"
          "1ce74bc2f29bd01c09df95b5ba7b08db16a4888cf8356993783177be407781fc"
          "4a7341c00613b63633bdcb196fc23d91bfb6d5f8e85a0d09ffe51767617ce15e"
          "30d80829f5f7d1b353c94cbdd3780721d51457a841f84d5122c52a13943d06da"
          "9721e1d859c7badb382a8cc4f0bd3f8ef18542f09f442e30265e86965ab58075"
          "68f9acb7b4d41882b8025da06baadb6fb8045cf5b34ede7b912f004241fd0760"
          "e8f1625b4d4b305495130c8e773777c12d3a8af03894d09939b80fad051aaef3"
          "33f9fe3e99b79058243f0304f96b16b52253ffd2f0c8b577e0b09cdf0c4386fb"
          "1e7e0b58eb8f30e0f7c09888405516b6aeca7278fffa479a8bfba5379db202f0"
          "d9877c83bdc895c77e0d38a4f46a5f958d3305164c46d9aaf16f0ca3e22655fb"
          "d3b7b600e26ca737d25604684f7e43b2bb1be1d1b8ed5a5f2969e30b1597e300"
          "0000f504f50400dbf4e2ac04c109e104be07ff05818f94860800bb02bb0200d9"
          "a0cea5090ef9b958000000000000000003ee0eff050d00000000000000abf522"
          "591d9dbe0183c4f1af269de7ce9aae124849ec7c12f3d3972e4d321421",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {rest, record}}};
}

// What refold wrote on 2026-12-28 for such a picture that is progressive.
absl::StatusOr<std::vector<Use>> UsesOfJpegScans() {
  std::string rest;
  std::string record;
  if (!absl::HexStringToBytes(
          "ffd8ffe000104a46494600010100000100010000ffdb0043000302020202020302"
          "02020303030304060404040404080606050609080a0a090809090a0c0f0c0a0b0e"
          "0b09090d110d0e0f101011100a0c12131210130f101010ffdb0043010303030403"
          "0408040408100b090b101010101010101010101010101010101010101010101010"
          "1010101010101010101010101010101010101010101010101010ffdb0043000302"
          "02020202030202020303030304060404040404080606050609080a0a090809090a"
          "0c0f0c0a0b0e0b09090d110d0e0f101011100a0c12131210130f101010ffdb0043"
          "0103030304030408040408100b090b101010101010101010101010101010101010"
          "1010101010101010101010101010101010101010101010101010101010101010ff"
          "c00011080038004803012200021101031101ffc400d20000010501010101010100"
          "000000000000000102030405060708090a0b100002010303020403050504040000"
          "017d01020300041105122131410613516107227114328191a1082342b1c11552d1"
          "f02433627282090a161718191a25262728292a3435363738393a43444546474849"
          "4a535455565758595a636465666768696a737475767778797a838485868788898a"
          "92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7"
          "c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faff"
          "dd00040005ffda000c03010002000300003f00fa03c2be1dd13c376e6df44d361b"
          "546fbc5725df9246e63966c6e38c938ce062bb3b0230002715ced8e38cf4adfb36"
          "c7183fe35a72d73b5d0da119e7915b16c548ee7bd60d9b8c0c1c56bdb4981c1cfb"
          "7f8d65cd4f15b50b01c5733f145b1e1db639ff0097d4ce7fdc7add8a7ef9cd731f"
          "142607c3d6c464ff00a627fe80f599354abc579ceef9700f5a6c8c067a1cfa557f"
          "3c67dab275ef14689e1c805d6b5a9c1688e3e40c4967e403b54659b1b867038cd6"
          "7cb5612b4663c1e4fafa515c34dacf8dfc4c76e8f63ff08e589ff97bd423125db7"
          "fbb0670986520ef3cab0228aa4d9cd585e95ffd0fa3ed0e00c77e39adab57c63e6"
          "38f5ef5856c4039ad38250b839e3d73d6b4e5ae76ba0b6980c1cd69c171b7078ae"
          "760b8207defa1a8f56f16e89e1bb7173ad6a90daab7dc0e72ef8207ca832cd8dc3"
          "380719c9acb969e2bb58eefa72735c27c6df17e85e1bf0adadceb5aa43691b5ea6"
          "c0c4977c2b03b54659b1919c038ce7a5518f5ef1b789805d1ec8f872c48ff8fbd4"
          "22125db7fbb0670b86520ef3cab022b13c71e1ad1343d1a0d41566bed45ef5375f"
          "df49e75c37eee503e73f77e53b7e50320007359b2d4ab5e74dae78dfc4df2e8f64"
          "3c396279fb66a11092edbfdd83a27cca41de7956056ade8fe16d0f449db515596f"
          "7516fbfa85f4866b86c0207cc7eefca76fca064019ce29e75004753cf5a8df50c0"
          "3961ff00d7ace92ac2d6acd7832771eb45604ba813f74f1455339cd585c639afff"
          "d1ed62f8a7e201ff002e9a70ff00b66fff00c5d41abfc7d93c356cb75adcda4daa"
          "37dc0e92177e403b5036e6c6e19c038cf35e42ba978dbc4df2e8d61ff08e589ff9"
          "7ad462125db7fb90676a6194a9de7956056b4f44f08e87a1dc9d41239af7517237"
          "dfdf49e7dc360103e63f77e53b7e503200ce715a72d73d5dba7c6ef8b1e26e348d"
          "1b4ff0d58b7fcbd6a16cd25dbffbb06fdabf3290779e558115b1a0f8b25d0e73a8"
          "2585adeea2ff007efef7cc9ae1b8207cc5be5c29dbf2819006738ae3c5c60ede98"
          "a4fb600719cfd6b325a70af531f18bc404f36ba7f1ff004ce4ff00e2eb3bc41f11"
          "754f1159c7637f0daa2248250d12b06c8047763fde35e766fc73938a8db52ee588"
          "f5e6b2e5a956ba53a9606d2dc544fa8f1cbfe55cd9d4b39cb540fa9e38dff5e6b3"
          "e5ab086ba29751f56cfd0d15cbbea592406068aa4dd6ac0e95ffd289dc0279aaf2"
          "4c01fce8a2b4e5ae7ba1c540f7383d718aaef79e8403da8a2b326a5155a4bff47e"
          "3dfbd579351c02334515972f1532f5a824d44007e6e0f4e6a07d4b23afeb45159c"
          "fcd584aa77baf5a69f6ef77a85e436d6e98df2cce11064e06589c0c9228a28aae2"
          "30fcd4e0d7ffd9",
          &rest) ||
      !absl::HexStringToBytes(
          "000401d75fffc20011080038004803012200021101031101ffc4001b0000020301"
          "0101000000000000000000000004020305060107ffc40019010101000301000000"
          "0000000000000000040301020605ffdd00040007ffda000c030100021003100000"
          "015f01000000000000ffff0100002cffc400201000010403000203000000000000"
          "00000000010203040512131015112434ffda00080101000105022c0100000000ff"
          "ff01000022ffc400161101010100000000000000000000000000010010ffda0008"
          "010301013f01220100000000ffff01000025ffc400191101010100030000000000"
          "000000000000000201101112ffda0008010201013f01250100000000ffff010000"
          "33ffc4002710000102040504030100000000000000000201030010111214202352"
          "911321313204517253ffda0008010100063f02330100000000ffff01000030ffc4"
          "00241000010305000202030100000000000000010011211031416171518191b1c1"
          "d1e1f0ffda0008010100013f21300100000000ffff0100000effda000c03010002"
          "0003000000100e01000000000000ffff01000025ffc40019110003010101000000"
          "0000000000000000000110311121ffda0008010301013f10250100000000ffff01"
          "000026ffc4001a110001050100000000000000000000000011000110202131ffda"
          "0008010201013f10260100000000ffff0100002effc40022100101000203000202"
          "030100000000000001110021314151618171a191d1e1f1ffda0008010100013f10"
          "2e0100000000ffff0100000000009e019e01009d83f185058a06cf07880bbc0487"
          "caeeb30e02020200fd8bcaef0253d16658000000000000000003a80cbc040d0000"
          "0000000000390e8af5b07d81714627e5de3c189ade9dc1fc00eb568b2d195470ba"
          "0e93e0b3",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {rest, record}}};
}

// The same file at the fast level (2026-12-28).
absl::StatusOr<std::vector<Use>> UsesOfH264FastPack() {
  ASSIGN_OR_RETURN(std::vector<Use> uses, UsesOfH264Pack());
  std::string &record = uses[0].inputs[1];
  if (!absl::HexStringToBytes(
          "4aa71398c99fdb1f1990197189b39ffcac0148c4bbfb3b2ffde9fc4c6c365e9c"
          "59a8a5e2a2f3bac333c61975d7bea5a85f98a3d14e3ef8921c85a255c13e5db3"
          "6df7a1b4d3788714b4a483e559b9d5a4ed13000784992c2d73185e849db586f2"
          "b382928e45c510fc4b0b53840790084d69df988e44c3002eb93a7321a3c9ffd9"
          "8f690332b33c428fad62ece96a918b0a004c59f17c34258fb679db87bea5070a"
          "f6fef8b45a2897cd092f5750f895392db97cfba2a59d90a90514c527f4adfcde"
          "0b17344817a9a82d6369579b40ce8c71ac66796bf9bb2c29d38665cbadd08052"
          "dc25a515aded3f502aaae90af0ca4f3a63c193e8fe7addc92c47bd8f53b70110"
          "d07f3cbb023f8e40c88251a15a5d1f3a93422991f28df9e03cb00e9aff71175f"
          "d2f06ca710edf8f087737510cee28d54c8c010882e2724f588186f22e14f4d30"
          "3e354be5a57fe2d04b1594d162945b744f8b58d35d5db59e4a5f8cbfd9915f9e"
          "9041caf707c73543171d7018f70fbc1b76275c43bf56d5f69ffdcd2cee6c0072"
          "0c06481b8c943cfe7d88187aacc4fc1b3cdb5f25e281a1b3f05bfd3b9117be6c"
          "587fa483f46c5119cd2cb2c195a088f2133a704778fe502edea6c48c596df210"
          "7bcb215e6f68b0f2f3f3e875e2bc19a2e4e14a8e0f7db11492780bc729dbdef2"
          "404f1303cf80e6934c2b3a8f13718023a516e5318f4fac53ccbb21e2dc2338a8"
          "bf1189f935378dbae25c0f51969c699c2683894206f1bdfb2d4bd16865f90f30"
          "74ba6f9361da247652c318f2f29ad08e2d3e32500066df09af92360bef6ff15f"
          "5a7bb80c6d7b65c113f2eb102579eaf5bf855c5f9c582ed38d3bee95c7109f3b"
          "b2971972b25ac55a909c10b817af0e77cadc03acc7cce482856b6f7535eb2510"
          "688c6ec272a1a404c41d37249740b2e1405b55627380c446606e3581aa958683"
          "ad6489fb1b3e05fb12487231b0349710526545c94d6458b98674885ee38bffa9"
          "f90d5fdd8464fcf3043dc55486ba56fbf76ee2b059943696e4b7be51451e095e"
          "7bb7256c46dc32a9e1607338046b9a7b4badf24cd937ba8dabf4238740f93aba"
          "85e6efce60c3a12b9791d1740684e605949c6d70a1be11b512e769292d6d70dd"
          "a572a5dd757be6769b74adc1da9fd6aad48fe29e7c3504d16008dea5e57d2a2f"
          "30561db85919404b4ddde0771e5d02d35c5e7bc9fde40bee1f2cdf72cb586ea8"
          "5d6a531229faccf837fb5c7bb4043087af7e3ba116a91ad43b0d2e4f94e6bd19"
          "e6b229d7d2b0219ba14c0761ffa76c04e2731ea4f283cc89869c5a8001c59f7a"
          "2cd98f0afc67decf99385e735a0e9292e7da68cf0ce0c8c1f3d04dac9cbca6e5"
          "cb3e7328226c6649e9b95fbf491054517845ef2da9393dbfb62d66a178e7464e"
          "0072380ed4cef8cf333b47203596614bcc4b3047abbb94369fb4b5f7546dd885"
          "837aae66b3dc045b05bf71a3cd36ba6d080f276055f5f030ea7dd393008062e9"
          "549856a7923c9a708ee229bd5828628aec463c298878e8765a8e340fa0921670"
          "a308c022c003be73f84e58d2cfd602a6f9476e59de8803481122990e9845dc88"
          "2451342d34013cf5233a2d309a1cb224d1aa10f86ae102cd91e8172a30b615b5"
          "631442c0e1bd3879e4dd05ae5d8e193a80023dec6f8218a1161560da4b6f9b8a"
          "0817d38d8fb8a7918f6f2d3ba46a5b5b6af0d62f761ece41171e193e61c8e819"
          "79405304a09cbb253c9839044d090224c27872cd480a0552253090551401a50f"
          "fdabfea8dc47d791c3cc00c09abafe6ece4343d200000029a50cf409c9bcf1ae"
          "05f877a7fb1d00000000000000070800000000000000640028ac1b94d6400803"
          "00000000000000ee38b001a50cf4092a000000000000003ea474995548a08df5"
          "3f1547b2bf938579b53bf9b75bb2e4fda16e8a4c041270",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return uses;
}

// The same file for the deep archive (2026-12-28).
absl::StatusOr<std::vector<Use>> UsesOfH264DeepPack() {
  ASSIGN_OR_RETURN(std::vector<Use> uses, UsesOfH264Pack());
  std::string &record = uses[0].inputs[1];
  if (!absl::HexStringToBytes(
          "14451716df7445563d0bd5ef79ee7b710f928a27dc5d620c7aa19a0f868b476f"
          "b9aeba8a722930cfcd83252b64960aa4c720f72379600030aa6f096a58f360a2"
          "d004c1cbca05779572781214127f08a12a89ce5a3e04985bdcd9fca47efdcb56"
          "205924a537365e87e1833dc599970a14153775e49be1fb7cf1fa075e14d6647b"
          "2a0a3ac20e5cbf5c5a32d55c6e047c2f38ff23f4ab73f578ae6331c5dba8bfc4"
          "87e9dee276208d2ed5f6455be34893f21050fbb7ce2bbc2a58206d6eceb79ea0"
          "75948f01089320bd1cba1c133ff13a9aa93701b13a9fe6122a90abe64792220d"
          "40ccf78f859a028f5647e4aa95f83aadf4212d9f04301769cf5d2e1f281a781c"
          "047b07a1a6f58eb1a64fc4d2167a5fa11bb167c7e00ee216a67ed0bccd8284a9"
          "a94e5de687df7c673078f3cfd0a1b7af7c05c07179b993528ca063ee06859cf8"
          "4f20da15602e71250312af38f2e75f84d980b2ac178ce8b8517241f679250bb8"
          "1b3182cb444414464702cc41a5914644108706084ac0dfcdc53b0764f23f3e6a"
          "b10e0ec3adc0c44432e03e5eae4659fad9093e855e7ff66cd2b7087c096a21af"
          "5d3bba6f1c17f2fa4de1cdc09317b36eb61a6668a3c823b075c856c8883674c3"
          "cda86ab6d752bce76a48c047887f2998a2d65c87f2a3f1d5588bee439a637ab5"
          "6e624bea3fcd9c6f375f9bfe88525a42f3fe0b2a91aa5f79579105e45b414c53"
          "9b0aa37fd032f97f7312d7fa2611e00dd339e5d1aca4f0aa5685ea04f2684e15"
          "afc4980d78c8733083fda910d3b33cad7f385934e3e46cf7094f7b3cefef5920"
          "c3319590f3b0e0fab68a9b1c0db65f704402e1d85917a427794035f6b0140d2f"
          "d9f49f6c3a4ec0ff3a36d386e61d30138b72747d80df132a98681c693bb95fdf"
          "0abc9b933bb001b9489e54e749eaa1f09ce2b7e0cd06bb6b58bf09667b6a0510"
          "a460c385eecd6fbd2051bc2539a6225211c031370d776aa3090b8c8fe26ef20b"
          "6e73f7fb2ec4dcec6b75659fba8acaa8a9326530ff5f5f354e34100d5dde9531"
          "c875c71389415e774df47c793f59171a80d757ea9ad93f01e7b0bf0dc4150f07"
          "b8bb2bc9578e3ad4d1f382bd96c14086bf5e16bd703f66076afe49767b2b44d5"
          "bbd81407e4697911dfc94a51ff25ec3bf20d0f8dcca324f628cfb14f22d27e75"
          "26bee50c3f2f51d31e95b3422e07071e96b958c583c1ebc9a84a23aedc03b385"
          "566037a606a8daa7464017ed7af35bd96fdf62131bb73900f1dfd03721c38b2b"
          "1090995b6918229400e20173cacce234f90d5d89fc72c4b71c3a66fece08359d"
          "7cabd428ad40bf444ae4639ed27176d988829733c574bacd13bf0ed58691678f"
          "e9a7c7926368750473d3b1f1d32938ef1e8d5982d62a1cf4be826b93ee905d5d"
          "df7b941b5a3a61b159d4c09f03bfb1771e8240f1fa8d9e11cfb498512ef7306e"
          "1aac1a06d9abb44c86739e4c189697ee216e93f6c71d4b3c85485a76dc064ba5"
          "2e314e4a0cf520cf3daadfd46cafbff11c9ce31112e58064ccb6177b7cc116f0"
          "8e7f82613946d8e663e585b3087170320bd3ba45e0b393ad98c5be551495be16"
          "b843db262a90f27280dea38a3cf5d987383a0fd57a2d8d12b3a7c8823f5ca21a"
          "832c27e399faf363c48f516825c5f60168f4ce4fb6b3155265a52fbb8cedb5c2"
          "9d5cfc61a5004c80ca00000029a50ca909c9bcf1ae058fffa5b91d0000000000"
          "0000070800000000000000640028ac1b94d640080300000000000000ee38b001"
          "a50ca9092a0000000000000072d16db72f6d1d762212a86a9896af3c7ad68bbb"
          "b25cf47715eefa2046ec2ea5",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return uses;
}

// The record is what refold wrote on 2026-12-27 of 24 rows of 40 samples: soft
// light with little noise, and then with much noise in steps of 4. Some samples
// are the least and the most that there are.
absl::StatusOr<std::vector<Use>> UsesOfSensorPicture() {
  std::string record;
  if (!absl::HexStringToBytes(
          "ce04000000000000f00170c00bc8063ce9aaab20f7c21cbfc3dd652919e30a18d1c2"
          "8ff75f5f958810a948c9e2a3ee3abb5bf783083726dd0505aeecc53a59a8d0b5d01a"
          "974e6a3c5f4a361a4cde69ff8d2f7a48148ffcc6bd80fea677c96620aad445837430"
          "b717d81c7e7fcd00f2a822d328e427d8bdad7a4acf1eff1d6a134f4b757089fda4d5"
          "76a87355e8ad77516970bd3662531deb9ecc62e9966515c393b2319dfc3f5db5748f"
          "4c5144bebef052c4b4d9de17ed52e38404538992a38ced67d8d0f66d74a2e969b5ee"
          "adc60668b0ad88200190d383671b3b24228a85cc46212109e8aae4c064c1b08f7993"
          "207cfb0022c3aafe89fba914282bde4514a3d01ec2713ae17c7c1199ea7d8a0b1e6b"
          "46852915fea657d49b62a773dd4f2f3d69bc4cdca0511e8e4741f6395c4e57d01617"
          "547aff04b9eeeec328c28a04075cf18e3700226133535249f9a0d4c3cbdf5320ce08"
          "52f74b76cf78d63cd44f6db3c288c0fe73809c7ab4434fa04c7ef036e62087e3f352"
          "6a60932bc52cac6c34f2d2cf5a6b40214c4c5428873208111dbdad0412cce4654839"
          "0f4a5b296fec2c1ce682505ee3b1ebc9d7c9b899d41a0aadc9acd671cd9020de9bd3"
          "c5bf0286d7550b661d908831bba389a2dabda1630468cce8e6293972dbd71ba2ec6e"
          "6250dba306fc5145de9bd50366f7b4383bedd5b1ec30e14c730e01fd1b5e5d6b7cdb"
          "87d7b184d61ba4c51147da6740d87ce6d973b3fb8e5d85b31bdfd99247b0f9296434"
          "3790ec1a58ff52767172760d5e1ab5470e14e4118e69d4b7b98c9c6bf220f5aefb97"
          "7823e85e93bae24bbb7250b901e78e00c9def3a25aeab78f3ff4d339ac764b228e4e"
          "fcdc40a6a2eb24cb86cb022124cb287a453083f3e112faceb8dd6388ed12fa4cdb0a"
          "0cadb05c5bbd61e5d9041732b51814a81729e7f997c1b959f550d0c0b44bd8f392c7"
          "22160991d851072db77cf9f1fcdf189d3e1cd43f6fe6979edc8db6f905bb01ff95a7"
          "a19e43be6df08f581d1cfa9036d3182d5a26dd9d049ab028f0581c3cc2b034d16339"
          "94dfb587dec85332ee47918309524f51b8bc037f7eb4709e270df912c3b3d394bf2e"
          "eaa85554f670b36a353cd17800aa8c7fd8c973efa98744b1a52971afa3b02730613e"
          "9e58318b05c1c77622b714def3471b9bd5f15a884b60a30b16cc4d9c130a2c7253ae"
          "4c4cf6e2e89c231ca9c86ecd5615414dc8109abf8bd9d68c7a7a671e07b89f9a8adb"
          "2d07d581c753680a639d8d3ea94a18b1ff27b64007022acc9f5497c7aeaed6470d7f"
          "5ef8f9aa3dab5eed728ee42c816b280dd3c07bec3a25a0a15a41075e0d720baaaff4"
          "82b7707e2874c51dc347884d8aad121c337445ff91da29daf5fbfe99dff5ed3eb658"
          "0953032d70c64f85ca15eb0bcef0551d7d6a7aea076b27be833d5e53a5b32326d55d"
          "ef01985fc36664d164272e81eb992407149010596e2a0ac1cd4b6bc7e733c8596ded"
          "4ae3c3df10004017b03034d52b9148d2826c04820179e074348339a6ddba3924245d"
          "b02a96e5fa0c6f639afed860a4dd6a43d6d40b863cffffffffffffffffffffffecf7"
          "2939b46c23c8e97294f997129ef3bd8b76d2d8188614120ed2e407dd9a2e040145e2"
          "1f28c3d5a3f4f4d0e35885d715df41240479c5ee5a86be2bb7164bd03464928389e5"
          "52847bfc41047ab081e0026fbf5cee8b4ef9344cc49ef858fee8f71e09cbc26275cf"
          "75bd16be0749cc82b6548d749f178fb15aa313ed5d87cee76be5f0d65cef297ce08f"
          "c2b780db6dd581b6b2a03e87168acae33c40b71713cdac95787a38309613c73bf730"
          "e137c038bd77b361e495a4fce8251707b1ef8039fe5bb3ed91eff1a8654bfcee23eb"
          "20d689f594f61a71c8f0961a0726fec7778b0c448d9e363dea3f84331a7e7e5503cf"
          "e67fc69fb6ffede8d9dc6c74dedaeab83a235a68743903381960cb5f8042dfd982c3"
          "4d897cff3b93d851fe331d91c08a97f2f9d24025056d4dcc96c8b2c016fe7554409c"
          "41374e55f40b5e17e70810ce31ad9759440debae4be7f79e1414ad44d42d8c451b83"
          "dc8f68960d35a37c7db351ec84e38181d5fa86c4abe59ad84614554c83cfa5710b3e"
          "95638067e711b6aa7d005c08ee639d9e4a891e407ec6274b2758e391f4828d374b61"
          "988025092624c341d7b76a63eadb19f72467f223c6820a3b0dbbe03fed7497c39ef6"
          "a2d302eb19becae820c818a0cc88a5b563d989895d1e2cd54ce0230e680634f45914"
          "e418bb2fdc3cbbcad5ecd38d3ce5c2f144e4e312d203d8c2be0caba771b31d6c9260"
          "94bde080760e3cfb2e51b66e9dc4f2c0846b12a41f0c6e504fbcb2f11de371e365f7"
          "de329d9bf17066c00b3575be50939fba0d74fe1145a0439bc374408f5c7e0c56f817"
          "28e5229f363560abd13cb032ea9864a910eef8d09036bce4a3165e2a00df74412d77"
          "56ed18b7dc13b4a44a6e6bf38f1c1079e23e9550127a4e49c9d6990c51ccfd2d15d0"
          "791676bb94c05c8edab4511399cc9e85f28daa3f4133b45cc0729948ade817a1f72b"
          "26842e5b7a99d1d218d26c7462f91416cbca629001662a8efff124df053af7af470f"
          "df67c2d8b095417ef73eb29472d6586201d20603a830c67e2cbb5601eb355be07d0a"
          "f22c9a9e88169f2049708d38f5ff0c8f6f29f912efe5e6c1173a8f9b0ed5bfcd2b55"
          "b8b3c2a8dd68d40e85795a145a87c86fb5a8dff4283169d3bc20cd8c1b5bce606b9c"
          "b427fef13660500a519b26f5bf4781bb8d46b437d562871a80a8190dcafde60640a6"
          "d13b1003471a25765496ff2baad71ac2b5f5233a043b5d3e7d90426ab82eae24cd1a"
          "f081cbf0111e59c521275756c95d71a8639aac353e5467a7b3d5ba5a33ae6a9c3121"
          "10585e7c2e1675a32267177267cf70ae0b43597c9d1730924edebe2aee62d1b8337e"
          "822f7dc1894019d57c4a4c7202da31677315e5b270bf4487ed8b8d3846da3156cb6c"
          "7dd09a52fb7b77eac538f459f72a8c2d190238a3eee6f0986df2102a3a96985026d5"
          "f23e76ae30627f58aa4540152b6abf49ced98d058089b9e893f6afde3a6247038f0d"
          "a272231b543193959968ff8d632f6bd2cd065249a0edf8538a4b122d98a1e0ee77d4"
          "fc3d36c86fcb41e5080fdcff12050a82fe2eedd1562b19776b32929823c091486e76"
          "7e770311f6a9fe9e98cc79a08b3098daf56f2b7752c71ac89d32104e174185551f0a"
          "1f13db9d3f70e4585650528ebad1b6f51dfa7e923680f843e24335ede342e413c6cf"
          "32c4743719bf6f9090c689e803e111d8c47950957c750d3a6055688e0559b58995a5"
          "d5a4a40ad7c2d8acdb9f5a4fd462071ced70ba852ad6c64953311bb305065e53c167"
          "23c1a13a290038bfb30bf785dca80d18c7578b8918173c00a306d3a48446bc59bfd7"
          "fa8166419508d9cd9e1cd7e0905dc82aa08fe1a14c0f0ca687df5d198c4860cba7a2"
          "3d3cb8ba441c9722abeb9607aca3ea7f2649527540e2575e1c4b3ed6d4d0b0eb6b05"
          "5fb81bcfbf14fc79e2a8cae9f0d2072beaea47875049e18645affbfb30f23350c14a"
          "9213fe5c791bfe2b6f0da3ad768ae361e7135245a85a5a5ce1c8e812d0873476f005"
          "13223d975e520e26be6fa98243c1f26ce00b9f6227bc3b7a05651e3ba9edb9e6a923"
          "fa728a9bf92698d1c8cac07ca12e247cfbb2af2d69bee6a2cd1f40119d9d5f52ff63"
          "8944002fc864309d652bb718f8db8b59b716dee44e9d7a6cf2ef72bc4f5b7e5199be"
          "d6ae8c2737deca69d3c712c6260365eb125fa16e76e55c00000000800ff314a9e281"
          "8d02683535b201000000000000002801800ff3140e00000000000000ab86964a788e"
          "3d0af5a05a1b92fd388832b987d46359c726095924506a1a2d14",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {record}}};
}

// The record is what refold wrote on 2026-12-27 of a picture of 30 by 14
// samples in four tiles. The first two have zeros past its edges, and one of
// them is stored as it is; the others repeat the picture there.
absl::StatusOr<std::vector<Use>> UsesOfLosslessTiles() {
  std::string record;
  if (!absl::HexStringToBytes(
          "0544ffd8ffc400240000000000110000000000000000000000000102030405060708"
          "090a0b0c0d0e0f10ffc3000e100008000802001100011100ffda000a020000010001"
          "000002ffd900046e6f6e650644ffd8ffc40024000000000011000000000000000000"
          "0000000102030405060708090a0b0c0d0e0f10ffc3000e1000080008020011000111"
          "00ffda000a020000010001000002ffd90244ffd8ffc4002400000000001100000000"
          "00000000000000000102030405060708090a0b0c0d0e0f10ffc3000e100008000802"
          "001100011100ffda000a020000010001000002ffd90000c0028005ec024febbaffc6"
          "0200e003f9049201bb99b38009d49c752a07000000000000002804021e0e100802e5"
          "07e10114000000000000008b142aa6736e63db5c32a067fa22e81626065a9220fcae"
          "83b1639242bbb767f6",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  std::string samples;
  for (uint32_t i = 0; i < 1200; ++i) {
    uint32_t sample = (i * i * 7 + i / 40 * 900) & 0x3FFF;
    samples.push_back(static_cast<char>(sample & 0xFF));
    samples.push_back(static_cast<char>(sample >> 8));
  }
  return std::vector<Use>{{.parameters = "", .inputs = {samples, record}}};
}

// The record is what refold wrote on 2026-12-28 of 20 rows of 20 samples under
// small lenses. In the last 4 there is much noise, and some samples are the
// least and the most that there are.
absl::StatusOr<std::vector<Use>> UsesOfLensPicture() {
  std::string record;
  if (!absl::HexStringToBytes(
          "9004000000000000f033001e381e1af801e38e33b4804a72c069ab6ac5e32d16f3e7"
          "0f90f1358292b479ea4c7ee6ed6178011209c2924689d1c9d618baccdf50b240ccd4"
          "13d25a152763db762ca9d9d85b658fb44899a18de0204705ce82b2666b10b6987b8f"
          "3d481f995a1be16efdb84926b0a566be7125a6b3d68c6b7b9ab8f820a78b36f84a4b"
          "5a950b869e6b6676ef5b30e0a3a0c91c25cbe4845a02906a504e62dc4a963d083555"
          "8d42a74a8a176101a2d970b06e0c7614f745ae8c6f773a55f1213bf912c42017f0ca"
          "5134cca5fd0be88eee83b0dde5538a9a10b66a9d8a7f46e2e14cef34844b0f110f17"
          "27c6063949ff098e47c1a1576cdbd0569a2cf2b4b5ba2fb1a5d635aeebe19f6784fd"
          "ac30679182ff980e47502e07786c166eeb2c1b6e49c381c8ad5834a725df236aba35"
          "6ccc8424e1543ca2daa935f8080ea4a75cd22f726a595cdc175178d1dd6d4206ee02"
          "416f9e7269a15ad5128e7cac10935a70b550c56ca60200f0865c15d441d167cc26aa"
          "95276cd11af663a334a9d3b50be2513a94796a6ba2ce65f0438daf973fd2c132c7c2"
          "a2521e37e4a4cf0115cd09f717b456637b249d6d096e58631963ffffffffffffffff"
          "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ff75608418ba8c6260d32afd007f1d4273c0cdfcb8f2ac317f7b06f02624a18e8089"
          "66e4ed6eb92cb3b9484722abab5468529b1dc83ee44962cf632bf51ed1f74c1e108f"
          "ee83a8199d5166ae3acb8bfd745fa6305f40f85ea42f8369cabd7eb0f3b3ad7ef7b8"
          "bd7d98172da856a24b8e54740e09a407e511bb211b2bc21d40b50d593ed416ce6a28"
          "affc99c52ebf9dca9e055c51d6c772fb7afdd2c86162f82b9ba9278b69a0477ffa8b"
          "d84f626407bc46cdc5bcf89d958ea9404f4d68ec7419fa30a94ed5a642c5dde22739"
          "bd09b461c8d2738dd2783b67f1e3a10089d6d0903e2c8e2ef750dca8c197ed43879c"
          "ec93b9d30b4430b1479039ff35a83211368ed3fcc727f0dd5b06301a0dbfabcd1251"
          "1765467bc89d4afe217d66fd8c0ffc6dcdae0454961872ee30f0c9d55272221dde5a"
          "ca5effffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
          "ffffffffff551ea4bb31d68af160eb5416798534c99959d4aa894fa595fcc12b4a87"
          "b40a77d064e1bc24d9703616306424136a7cd55a5ca13a0c77586497a7125c75b5fd"
          "f84a7fc518733011571183d82b08755554cb42ff9fefb41612a547103c9acb28b18f"
          "efb7f9542e54c344e279479024cbd0e83a529b75b1a1b97bff87af24153aebb9b6aa"
          "28478a05a3bb165313b167ce2328ce7c487110761d1a0e279fa9ebd92af6e96cf3f3"
          "4dbf1906fceec98cb4e66a64e285906ab1651dd78a80886bc0994d06dcad9c1170f2"
          "95bfcde72602e9375af904fc9c0260196f8fd7b968b167bcecef7fffffffffffffff"
          "fe9f714044593480b69a11de0d0cc7d2eb3ab5e473bb85b9a135f31295685f9e07eb"
          "fe9be471c97ee943019e41c3677086e37a057fd6e08d3cb0434393714925f11083ef"
          "26c0be4f127c9d7f4b86108915ded8413f7b880981bada9c1325e748840e5a32889a"
          "ce49aea88d87b68294f4b6ddc40c8ab717b8170eccea223fd10b47644dc469261bca"
          "537bac9fac995da6990cb0bb8e996e5dd449c89a824c56bf880abe974a7bf54a23f6"
          "df744fe09ac5cb85a12b214e4482e464179c863a6abcfac609bc3b8351c027e3d4d5"
          "6c9e49fcb2ab8cf3dbc12e9404a84f1ac3a1af62251e0b860f78729b3793c296ec85"
          "4e6a006283319f272598eb498302d4c88737e86e602ed65986e3a85fd0853274c4ce"
          "7f309f4f9190f886a7cffb4bcffa0f3698cd1d607bccb7c7584aea6a90075ac98bcd"
          "088ea706720a7c3b072269a42f5911d584d177f61ee6375faa1f5a65c8549d7d08cc"
          "d029db7f40b6d610bc38060edcfaad137271219de0420728ef0927bc3884773524fd"
          "e094385427ed9bc0cb2ed64c1bef50cea63d362a5e6517b10bc08a208803a05e7944"
          "78d1eab849195e9b46f233edda91c1976f0ef004372f8f292f962fe5ac4472d1ba42"
          "d65112117e56ca91732f0ad0307b5d2bf4eb7aaa18d92ecfd570bc820c8277c769fe"
          "4e3fdaf5fb10c5ebe8dc90a777ed072fd51a7e690d5c997ea0f66d8ab3f417c8be43"
          "399d91ea8fcfa4b3791d196ef9a3c6ef487049c4e61cd6a28602e1d2213bf9bc7072"
          "f0407589eba25d51c0d753a0f10dd693b238c7ff3f548d122f3500000000f403d80c"
          "96e28b88033c317c4e01000000000000001401f403d80c0e00000000000000914e1e"
          "240c3f980af0e67bc82c40d03a6f51ae4e71fce8469a19ebb937d9531c",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {record}}};
}

// The record is what refold wrote on 2026-12-28 of 60 packets as on a Blu-ray
// disc, in three chunks, with 9 other bytes between two of them. The packets
// are of a video, whose PES headers and clock references are in the record,
// of sound and of nothing.
absl::StatusOr<std::vector<Use>> UsesOfTransportStream() {
  std::string record;
  if (!absl::HexStringToBytes(
          "00f01a7f6001d767f75fe7f87c77ffffffffc0ffb1cb7f8c380c78731e1f5b02707a"
          "cf203448525a69f0e84e6bb0fac458666e2812404763aef27ccca4dc20439ccab1c0"
          "3dec84e2e871307ee9595901bb77a709013133c1bc37d34223fb1f68d1430bb5bc34"
          "4112f01ab8197f60003a40dfdd7f9ffbf1dffffdcd7f03fefffffe8a85ff98b5d3c7"
          "8e5c6f7b3361bf58c604c368aebb7a431918421d4b3e6b6aadf6a66ec0feecd8b28b"
          "3825c2c598ec876cf1e94412dae7f68a6565b6f8206bdd98b6c7b08794a8f5536b86"
          "68afdc3be0a834920e7f60001e8107f77fe7fdffe6df5b6a16a87ed5c33466a53007"
          "fa58aa5d21005deaaff47b4e6997f7a001936b867f5a0484f5e2bc50e666c6b19f80"
          "8309cc708b4b4b469bf3ac2cde6a31b44c8d8c8ba3b5f732000000e005802468a5ad"
          "8fdc0400e905c92269edb9e3b20400f002c01357a3f3918f08e1ef60440300000000"
          "00000004912003895aa8021000000000000000fff9fa43061204d1f87f3642a43929"
          "d879d667f95aec77c2573b4b79b09e8310",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  std::string video;
  for (uint32_t i = 0; i < 8506; ++i) {
    video.push_back(static_cast<char>(i * 7 + i / 251));
  }
  std::string rest;
  for (uint32_t i = 0; i < 1849; ++i) {
    rest.push_back(static_cast<char>(i * 11 + i / 251));
  }
  return std::vector<Use>{{.parameters = "", .inputs = {video, rest, record}}};
}

// The record is what refold wrote on 2026-12-28 of 45 packs of both standards,
// in three chunks, with other bytes before the first and between two of them.
// Their packets are of video, sound, a system header and padding. The time goes
// on evenly, in other steps now and then, and once to another time.
absl::StatusOr<std::vector<Use>> UsesOfProgramStream() {
  std::string record;
  if (!absl::HexStringToBytes(
          "00cf198361b2dd3d79c7cb03b61f90f701eaa19b3fa614742a73a9222dcd7e147ba8"
          "2ab8dcbae3587cc3a17e7aa5f74f4a87f4cd1bcace3542ceeb4e35c0655679e2f17e"
          "fe65bb715ead99df924ab63bebc0f97e9f0fd448fc3273ab13e75f970c2ebb8909b4"
          "53b5bd35c7583953fce54c6c2fc62973c05a58f92a73400284a7126668c195faad84"
          "617614aad20ab5a962bc9da479c20e9219820409cf19cf1922eeb2c03498ffbf9d92"
          "565964c878fb41f309d28008f6bb66b0b4cc8c502fb069962c47742ade63c4e441a5"
          "5ef50ac67d7c562b765f8b98fa8f2aeaff9ec3cdaad94f9c98c25c5e038e0cd26f5c"
          "62eb4986fa3dd7507e2e1c90739ec521c5136113325beeab178c1a2f113b3253dde1"
          "bc02f98d2e1d95b1e91b2425fda7d9a5ebafe65b3408769a4d9d044e5708e3d584aa"
          "fbc7166aea12be9e33950922b800017e41bf9d8f01400004e3209c79e5ec65c3a539"
          "c3646c3929351a017dd238de3d9fd27633b8321558ebc9405b3bcdbc8f61a24edaf4"
          "7f01cb82d5a086298368be584c8ab5824e982423a482c90a5fc0036c2e902d629340"
          "0b37ed05000000df01d9209c01c9dcb6c90900c001b8209d01aebefbff0c003de90b"
          "63f99fc0b30db96bd34b0100000000000000e003fa4c9c030e00000000000000adb3"
          "b47821985bd2f0dcfc27e29758ad05561bcea6225acb9d3fd981059b7fef",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  std::string video;
  for (uint32_t i = 0; i < 7731; ++i) {
    video.push_back(static_cast<char>(i * 7 + i / 251));
  }
  std::string rest;
  for (uint32_t i = 0; i < 476; ++i) {
    rest.push_back(static_cast<char>(i * 11 + i / 251));
  }
  return std::vector<Use>{{.parameters = "", .inputs = {video, rest, record}}};
}

// The record is what refold wrote on 2026-12-28 of 70 frames of notes with a
// little noise, in two chunks. Two frames have other flags, and three are other
// bytes than sound has.
absl::StatusOr<std::vector<Use>> UsesOfAdpcm() {
  std::string record;
  if (!absl::HexStringToBytes(
          "dc4e68cb6eb5a7df448018a96f2de8faaa10b8dff7e9af7a9fedd49767fd1ea2c409"
          "068a8366a2e3da1bf161b8e22a90952c2fd15593d9212f67a20c137881de72351cb6"
          "552b432555c389ea56fc6826fe05ef0488cb7c4023e938bf8520f2cf409c3528ad62"
          "480ca8f794e2aa00be62a53bd09a1be31acbbf89e6a26b6d741207d18d03f274e156"
          "136d185c78aa92b3c8479b81e180c48573a4af6d51487cddf7b316ff0f22b03518d8"
          "145809e2ee83fbd4ec928bab80608bd494ea62bfb624616e940e5d4a3f5d72707383"
          "0faf09c0f6d513975147166abdf2a6eac219b19dc59eb2c81a537542d92f6020be39"
          "91a6fede809f4c480e700cadba0f3fd4e4398429b559817026e710f6fc32beccb478"
          "62dc8bb2ff66c103691f8a7731819df3cecb810fcedc089d2f4d4f442cc8800e176a"
          "d728db1848ab44c216974cd1e0f26d465bbb805d1e6a75e8b1491c1ff655b21da3ec"
          "99ddf9737d631dbda83ffa01085aade9793f60056951d41df641da18fc47b6f9f3a8"
          "48522a928812bc6ce3df368c32097cf0a26e1b1fe146c2b0c6b02cc4ab361a6866b7"
          "02b49bcd023299eb11ffaeb30b60cd8affaab0da882cba8eb7344215c5e75a8ba7b0"
          "986bde631a660d9ebc0086678579f1aca4cdf0d3c2530b4e2aa88235e91114345b7d"
          "c66d190cbd98d02e35eda86c5f7aecad81b4fa3ebe2fbe6c86e809dddd5b5b24678b"
          "41f28c95ab4dd8ca6d599aad6232330ab6b4ee38ec96fd53086094882017b9711db9"
          "bb7844cc94b1c66260560edfd48f8d8336741038a01ca0aca6e3fa3c56b57c927d5b"
          "177afe3d3c27b218bc61eec2e89ee4c46185e507b72521512aae123ba63dbcb0af09"
          "97d3c7bad804a6c4e4725663dca42627c18788b2d2e2b0c2ee832a21f3016d73b52e"
          "b34de74765fa57fd1d483a0f510b02b5b7f331735ff56a56522cec6e7cbbbe6fc6e2"
          "f74849d7c28c362a6b06a446e9748f25907ebb39434d921eb8409e9f774eaea20ff1"
          "7c68669953ae9c31b54843ff82233523bc6ebeaf46297b15162f2f6ed5fc961f3755"
          "4037dd4387ce77c7f3924afd185e8ca34cfabc0fe613fb676870b85e43e392e6203b"
          "de82e72bce60df619b08f4e86ae12c01f964524dba94367d28b60d7fb57fd377f348"
          "9b2e7167fe1b630148b1c42c307d6195db956c38eefa3c420fcb9188cee3b9b890ea"
          "2b63341f0bfdcf6e620d3efbcc88f1643a67fd46488b46ff0f5db0ce4e3ef178e7b5"
          "9d15bb90b31334920996a96bcaaa9bc9614abe973426c0789d19e5e8dd712d8eae8f"
          "ad2b2984c2d58ec9028c058833355f9dbeb4320000000080059f04e8e081e3040000"
          "e0038a0392dca4990f38a7b36a000000000000000002e008a9070d00000000000000"
          "27286d02c510ecd05e36a2a481fa49357ca19e9f51f8c3773651feb5acfa2da7",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {record}}};
}

// The record is what refold wrote on 2026-12-28 of 70 frames of two channels,
// from an ADX file that FFmpeg made, in two chunks. Three are other bytes than
// sound has.
absl::StatusOr<std::vector<Use>> UsesOfAdx() {
  std::string record;
  if (!absl::HexStringToBytes(
          "ffd3cc83587c6b2c4ab05fb710a401f0d4d955d170977fc1a40cd4566172b04bce57"
          "067f712e40194fcec1cffc43fc16e479e1269065156c96d55c62b5289e67522bb59d"
          "ec2f12832acf93c89b363f9b250ccf0dcb5a80f870c82f5e8173d96fa71f18d4837e"
          "5600f58a4498f0bee65800214b19f0a92c3f2f698f1f68653262c06e7cc8abd84010"
          "f09625c04e240b96eee933f4d7fd6eeccdcf098ad6993b05710681d8e06c37aad11e"
          "21bcbce7f8d5b86e16f57e54b1ffc4e1c17700490856f33d8c6e6e0930ca4099d010"
          "3d671e58d8a77ce7b463fb8cec65243eb6ed0aae66b6119d3503c7bde34704edd443"
          "770c48dee4e386803cc3375ee5af7d916bff18bca0671d08e646d1b418b3f2392dc3"
          "fb0a544b9b6450ca1ea72fb34c8d3f3d19364585ec648e0b7c172810404f535483b9"
          "e72f534b27026e9e3e76e2202455fbdec23751bf1acd7d38b4bf578f1880cb6e7e54"
          "8a7ce4ff742297a81f2b3462a9a503bb827a4167d9d292095aee6dd7a68e82467286"
          "1e8d81079d537193f84d45f41f350c6e0dc96ff13b0cd85a2429eabd3c0b8cc6bc76"
          "3ed801707b866b03ccbe7dfa3682024b2b2473c77352f1526428808a5dd1762d8f59"
          "3db750b1151e2fbe45336015571cf9cecee8774fb8ee5230bf9dd6d41fefb9f7cb73"
          "7d8b94e12d1890c2714970849f0b039e69f49809bed69ab00e66833d95b04371d0fd"
          "80ecf6ce4f238cd92215522daf8ed0260b50396ef3d53e350d756ff298c22d4001c9"
          "028e283ecf2905397e90e5252d17ee5317b09534273a6f9646cc9fbf95ec82417493"
          "7052feabf59a45ebef648f7b7c4fcdfc83cbc9a4ee0902d188ef31ec2f61d98683f5"
          "28c239fffff0a9c834b6fee4df3375a277d36b84d05ac5b777093a1c64ad257e34e4"
          "5c759e587a77a5875977ae7e85455b6d02b4e097326252938016515fb42dc2b33122"
          "28db9bb5e3a3cf7a493b4e8b8f6ee375c44ce535c6de19cadfed6d761a066b9bc153"
          "e4729ea447f7c6ea0a62119a5db8b3ed92ae07d14c30fbb351b7762e86b6e4e613d3"
          "cf2a047460f3afe4c5ed12e17e520192f5ef33fafbcb215c68534cc3f6423f05f3c5"
          "d7facdfd2363c835c449c3e847a706f8396bab13376e6f9f892e1db48efe1beb3e71"
          "121643ea0ca0644c8c9ec4d6df2a34ba295bdfd248bb49af3c7480f13e46be36d90a"
          "b1ca249e6775e0db9582e7233832f5c7da5059de738a4a07534bc95a23a46cf13c83"
          "6b8c2448fd677bc349284372a74c350de74f24a20f35abe0a8c5a5b25fb354599e69"
          "0cbfd2c032b941d9e456d16adfb135ef2cbfcb3df02a5d7de5ed47b7a22809c36e74"
          "5fb8bdef6652090008659b344b5cead2046c9e99ab0ea77c7560332c09b2afb7ab37"
          "dc55db89ae3327c51c1d8453c0f64278d6bc624a74e48217712e00539c29714aef3a"
          "deceb2bdab61eddb9616292bd86812e47911223bdb89d7c34ac6e002c3f41115e92a"
          "3d118b7e20a635c11d2e8cee2432602edd84fc7111777bbd5cb1e177fb9c34dce2f3"
          "8c141b7068e0c275672377588baad0f1f9f0d96ba485c2d3e240482fca474401768e"
          "fe8aacc4c81b60c52e2e7c4800000000d005e704dfd1d31100009c048704eaceb58c"
          "0856af518a060000000000000002a639ade60302ec09ee0813000000000000007a7f"
          "23bd918236cea0bfba6d2e6ec10ddc3ee716456e9293045b6e9d4fd701ba",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {record}}};
}

// The record is what refold wrote on 2026-12-28 of 2,300 samples of two
// channels, all of them multiples of 3: notes with a little noise, and near the
// end 200 samples from the beginning again.
absl::StatusOr<std::vector<Use>> UsesOfSound() {
  std::string record;
  if (!absl::HexStringToBytes(
          "ffa382e84c4e3a4a58135e33ae05711c1ddbfb2a976f277c6e69b5ef09fdebae7070"
          "3ce83536bbfc500d886859175e1dc8bb124bbc1e76ae142c7147837e315b65c28d5e"
          "62c2de30bc992d209d4b9fd0fdca0f98d0e1f19610cdd77648a7cb22cd574916c557"
          "19847d3bd7a9b7beec4dcefed5eff3ae91b45ec1b6bb2aa64e188d76893c08d3364e"
          "49b603989d28893be6bab0392941f8dfa539c10a6143c16108b36ff60b617ff465e8"
          "73f1ba855f019da9ff23348d92130a0486dc8dcb5ccadde399ed93b28d00b2baa3fd"
          "5c7bb201bfddda84efc8b0665d305eaf98e4a9af1c55c74f9a5eb210c863c89687ff"
          "07e55f5d42909db75d8d31bd7b6eead52ff1f7437fa5d647d8f74a2f033fd812ba17"
          "06195b617dc7dc2c3349fca07eb0c789fe05503a68e14dd2a5db50caf85d530b9e63"
          "3f84c88d80ad8d1126c945d78b82c0bf2ee38e8d9022ad7acda28473929404d52b87"
          "27232149c013f9f9f5c2614695059b9406a0b7be31c8e2be066844fa8099ddbefdd4"
          "55d874d3c9f933b37e6339b65ae089b791748bfa5fe3d5256828b7448c07b17ed855"
          "a58512b4780099330f53152ab8e63fc3c58b790b68fb031e16a416e7e9ed39a340e5"
          "026cd5f9028874f0ae4b9c5fa3b9a10e6285fc104ef2decaf6f9f6b6213b79a18ac1"
          "08f868a8acf9663043adf7be31dbd792affb49da2b61c8fcc7fa8419a454c2c7ea42"
          "4918c44b3c60a4459c37026391dc7a10fac071d93ba34d3b48167d146d4594832588"
          "89166a4d5a6372121c5af0b3430f94fe703a1782ee59e458be4b305c952c3e0e0322"
          "73c899e51242b75a2a967b8211b01f69664bb84e86e8f49b4d84ed58a678c512abe1"
          "5eddcb595c50c211518ff1d116361ea5f97e85d1e567d8b8dc21f885a1b72514b98b"
          "770d90c5f06ea1de74c425cfe8341bcbb3538887dd9752618c5d8ad786deecb1f5fc"
          "5124dad4e2535dcc906c8e34ac7580d21106ae27b904d35554d74a31bdfdc71d6518"
          "2f375fbddcd79d42101a3fdcf6abb8fd854d96d08be39b6f9bc4a05ec2aa010c1fcf"
          "777f75ed4ae38e2a70efa0142c4ddde1e77f60621f0014386f119b22fbf855bc95a4"
          "991c9c6117ce6b39ae1996efee309866496155b3302cfb987cf0aebfb5ea6a7497d4"
          "d8fc762a920d3a211541d2891348e2f9ab97b2d17ec108d405b286430b7cb77a64da"
          "0004a86157be15f8a957a1317f3c8249467ad4685fd07a8725454c9c6ae9b225bf2c"
          "55e3af749e26c794427361e19f5175a0f31c967baf68821cef2983f6f48e279df03a"
          "3f643495782567dcef60f129501b5fd5ad48abf262cd5ba465577f244f113bd529d0"
          "1f601b07a528cf56e95cffcfca03db3fad4fea8cdcfa9b05151b9a74fbf6604a0a20"
          "1e37d519f4871650fba729ca58926b7b1e32a62c29e991d505b9b352b7fef5581e47"
          "52d64eaadd614b7bf2091577bbe10a5eebd8a92fa2bb3a140586628a2ac2aeac0aaf"
          "2845129c67dfad8a28d7f27f507a38a7cf8c9ba1f4aa5507acb8836e26d87c8d458e"
          "073c78e9e9415e671c498b05c7a1c9de9b02c13b81a0b77da4cdb9c0f54b3f882984"
          "95fea77add59ce5d9d2154e3709c8d311e9823c050e3c641f4567fe9600fda2fdaf1"
          "4689af1462eac1c2be4b123352688602adcede8d5ce9859e2cd8bfff5c3396cc35ba"
          "90e37ca34467f8db497cb397b7b83a38629a1d4e652224260d79597fa152dcef8141"
          "0d7ef4d4b221f43885ed7d50e713f629a6baf032e3f85dd8cfe24631a8274caa481a"
          "d651d77ddb2166ff7f244b1d12854037096d4754d74614afebb6053a643a9d8952f3"
          "f422e8a37153e3fb9f0492c908c6e9fe2c885e4fabf7c2584ef5aa7100a97bad3179"
          "9cbf46c9c4822a6c0b032cdf9bbccc62f1441bc806e56222d981e3606c1918f5da09"
          "93da72c197699f0643f6262cc2da56c64f484ab3808d200c6be0280edba3b4067eb6"
          "80b1af6e106621e78a59fd5b93e022b7f3a3cc5856fb054564827622223153ae244b"
          "35b0f87a826568e75cdec70f8d8c9152d7f3e9809a53e8d896e9587a41f577b8fd1b"
          "0f205af40bdc830173c5bab37f31e59664e80a129980342d54f742afcb01cd1950e5"
          "8961fef41072b748c072e9496f23bbd3d9e13c24988043e0cbe2b1f89eba528c796e"
          "fa198f61bc963c58430ed5083de3c726740dcd75065b0a2e05f0143d45b7392fc7bd"
          "d741905cc720edf45d3452511f3cff82cff299a2556af01dcdc30e2c16c6a416c3da"
          "afc7e03ec693a9112f4942f483c2600d9ff64cec1d2c77f8b922f8e2f5152b53257f"
          "46076b5820fc6b1794aafd672d0602cb55458e582b2330f9c37dc4afe01bb3b3687f"
          "1b403e37bc17823a44cf6c2d09f7c07386d203edac2679cb86482d34fea9a02b79b3"
          "8c22de7e9cc2396966ec88d9e43735aaf6457a77ce9fe8516c7a659ef62f66736b6c"
          "ca298c0d769438d254c5ff125ef4ab60f2aebd0515655d0ebe143c80be4dceac8227"
          "a14d347c40e75aa6f7cca8966655cf6710d54705ac570906a688c1d8b03fd77866d6"
          "a62d15a4769c091d33909cc31b8fe443c75c9fe5849b98072651286c33d6e0f715d9"
          "61c445c3b4a88781d1188b415a51414ac6d50dbebb6de0ef1deeb929d6276f0412bd"
          "d3e4ad400da09db329a1cfa5e1a9a59dbcd96734642b9ac3882c8b1e69fbba8cb7aa"
          "d4cd1f7dc11d8fdc65bb6962df93e9da6b0c5dc9abd33f78b0d41e20d1734b7f0d04"
          "152a3efa27cfc3bce225efec59cda3b81d34fda3a7a19e2354e0c6d63e542571f317"
          "2937240020ddc2e2c45ece26b5ca817177ba66be699ea5d99f965162556f5037a592"
          "99b701c6550482328ef43e68ba268abc56b7647883a65f86847921268545d110cae2"
          "206f8c1857cc8ca7f3244c5e8073ee5baaebfb8b6209f594f2c00ed7ee4fee14d091"
          "53d1011833147d9f07abce3efe6f3dd15f58ad36e4e07a2959957dfd1cf6d089918f"
          "fc85709c1c3da8b9ceb6f2b9b6875b4f78cd94619f1023853b73cd4963f6036b5a2e"
          "5a6c5c919dbd582253fdd2768f64deafc6f2bcfe86529223090f749a5ea08e7bcb94"
          "8827a1f408ff544f134df361d7a55c243f1205ac75bc60d57ed15684e20423d18449"
          "4b93b5913bf650d51c53b3a25fc7bd8f39157c56060b40a60e9332e97d04a2edee26"
          "88052d4a5ff3e8735dbb026c3347fffbb4ef279028f5db0d8a0b9344ba528b8da02d"
          "eb33c5f312f14c24bee6a48f4689c0a0ede47c60fbaec647862d1518d3a5b9e8f638"
          "6677c15b4185a4204b9db3299e20c23f6cce63db69b43312f8fc76a2917f0fe2db65"
          "d9fc4751e30b28f69d4f69e7660d76f694728e8c34c742786d1057b04257e075671f"
          "d41a275e0f93a29efad8650b2505eb8bf0250548af1a6abaa263d2f5e69560fe570e"
          "22cf0801314f7298ba998f2465cea24818efb9422f15437187c480eed29d489c3582"
          "623ff85269b47d63f131dcf7855fa841d3dd4aa1d2d5aff169b31e4aac4aed53a083"
          "0b713b2f96d9475389f1944787b25bca5a41b40c7a37621527f62f2e8011b10279e6"
          "99f5db4eafed85c8a91a8c9ac2be2ba203cce40bc543bbf8f390820d604944b69baf"
          "9f6dc7e43aadf57436a849b28ff2cca6c92b8dd9f8ab9924acb34a56cf91fa4e24dd"
          "97611d7df0e6c1a1d12e4a8011c1b9792cd83581c66bc9f8d72b3c948e4ce1acda4e"
          "3437d4fbe0dc7771e5b584dd88cd32f728bec641e626be15f1aaf3bda03062f752a0"
          "303f4f27b247fb96dc3ee8b989a40a54fbcea4b6a17ff4e0f6125d3dc3e995e82ceb"
          "06ec73f5fa6e20f293aeaf9ab6aef2289f68d790a2100974ce4100000000f0479815"
          "96cfcaef054c424a3e4201000000000000023901000000000000fffeea1ac93b0118"
          "2026f1912f44e3ed954f45ada36e2fe2275e6d82a958cc487dfe45dd11d2629a4784"
          "71106734b107bb6146c998669712a23c3fceb8fae6af7dc0015906b6f83860a22600"
          "203984636f45366e5950bc95e4ed4a2f1e9aa826cb37760dff0bc6900b5e2a5cbc54"
          "a2984fa041d920c24b274d0ae426e3917b2a82b015961175515395bd6bef59df98b2"
          "52704c203c5067dfbac15ea96c579bc86543288a8569fb3d6949bd6ac1fe470dd732"
          "7d1695f8d008d89e677f487c1469cd3516cfd0c09e45916ec2936d909ec04db3d445"
          "06afcc469f80571dc8f3e202102f72a88852920be7bf0a5d4b0dd656ee3d6a242fe8"
          "b43eaa0e14884aa78c8aded9ed3482b65c17a1347b3dd7d2f09da2aea0a3ee042bad"
          "f639a81914c4e309b17ffd20906e60b921a1cd8c26095ff0dc716748c908be864e01"
          "f04798154f01000000000000b53508da9ca12897b121310db7f593a92a94f0e9ec4d"
          "b9e087cbd93e155d6009",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {record}}};
}

// The same samples, in chunks of 1,000 and 1,300 of each channel.
absl::StatusOr<std::vector<Use>> UsesOfDeepSound() {
  std::string record;
  if (!absl::HexStringToBytes(
          "f12aa1bf2429db5ea7c5f9a7f3e0ad776955a22947906c3447570c8e54eeed99e4bf"
          "f83752844585b7509c6e2b6d5f8a9747801f976eb833b2abac6281fe160ae1b3d68a"
          "dd4533faa2253553c3e2112bd34e225df372849924fd420e50d6e5e01d0ce01bbb9c"
          "08b82881b9eecb36be9e9171e9da39b2b56c018c16f37ddef1631ec688ffb5555dc2"
          "ba6836de626ec7c335f43ecf2c1f6d9bf2c14290fdd5370768ae24ee8d00b3b7b658"
          "e4ad053b28e222dad2f2c6b91b15e5fe77dbbfd62ccd970d2cd11a1dc4074b32ecb9"
          "0fb22faa1bc5aa3f7d56d9a483de1cd9041d76ccb131aec6d89b6fd1b6a40b39d467"
          "557dbfa6a37c504d8408d1f8607f66d8651ba091672f5cce971666c8b87c325be8ca"
          "e286c67033f843fd82a528e1abbf2fc9958657923e9983de60452f8bf846dc952d66"
          "449f0f79e27947e7e0157f471b0936e0f0b1f381cbdc7ce2ea8560b1d3fff73c4a16"
          "fd7930c7b1016b4ad97dd5c63e587cb846a185eaf26b4b4bbd436c760a7fe1aebe4a"
          "2e1eb5f395528a17f0a6b647e14828195b35a84f3b319c735be1482bef6ac371153e"
          "e83a7b0cca1e34def8d77d52215a2e3aca7b6527a3324af58469c536ebb4821235ad"
          "d7647244727bac0cf7d57c6d2030274b72dc9e38461e44fb94b01afd1dd2b830f9df"
          "3da50f38d93bfe53faa5e4a08f724f38450e3c9d98f4bfce0dac519aa246ffd1ff5b"
          "f0f6a2354579491ed847f783015149f5ed0e5d5be97e22197eb29e92aed5af49b661"
          "b4a45c671bad3341205120a2f67ccb171c393ce2ce745b7dce86f70dc3ec7f0399ba"
          "7a44996b04a06c7ec7b87491323a090f629b1c695aac03aaa88d39fc55dfb0f92752"
          "318b4278ec560f00605df46c7029fc7b3123205ac4b319f32264a5cd6e68d84e608d"
          "8104836d980dc9379c11c094ece97bbe461309f852c4426053fea1721561c5cb3247"
          "e906d7d73a5365709ea682848b6e85ac72c14f1ba9df6878db860ff5478f042695b1"
          "0341f1c3b27dcf2bbee0bbc74aa84ea6d0fb65f45f20a3633fb33481dc69aeb21d78"
          "4e6d3b1adc8f8857b40ba400db185d101b386374877a5a37ecb821f66329b178b67a"
          "eb5e05a2c5767bfe0ca021f8a0989c62c53b441482716025a751f1771f81f4714401"
          "c5aa464cf2c856130af27b7305ef4b92e306d61ba7a35197ab6dbcc54c6679e2504b"
          "c8c9173487a4fa887fc88bc915e9479851f94377e735a1c1cc4cf720033e793bc2d1"
          "06f5c451a6b742a4a56ba790efe70c621cd4a70c271c13124de55d4348eff1972d50"
          "b978a2dc107b98fa6d599861c2bc0817cd766f660a1eef3623de98119816cb813dcd"
          "89ab504628d53984797affa85b5cdb9bed3f2519c75081a90f9825c574f53129e175"
          "82b077ca5e1ace4f6e685e0daf149a91d547913e9284e57fc091fe73946664e3b699"
          "1c527e92520bf9021f185eeb886a1e2ab47040426d4ca28824b161c99a93da849aac"
          "ce2bc4380d829b1c9c5900cd98efd0f78881c291f1c71dba3b5df202e8540d27f314"
          "f5c771509ffce06f217f64915d43caa2029bc0340cf7284450e74100e40686e0d6e2"
          "6ffe556540c5b16473463ca8e380628b06d3eac6f2d31e4ad9e3eabb18240127ca56"
          "4bfbe562dde8a92fac871424bd67edd954f7432fb12b26edb6cda31561475858c806"
          "49423b15c39c9b34b1aa7cf7217231f40b39a88829732e8c4242a45afd4817a7bf5b"
          "b5c1a8cb1c29350e1bea51718d9297f43f96d71d1f06eb44d1592b3f3d874c1a100a"
          "ceed3933363ae45fafe78d113acbc8534db6b5f2ddb5a61e6ebaa99291ca6c473f9d"
          "473ee58f39c3b14034d7182b94bd11add79e40ed164dde66ace836ca21f439d345ec"
          "bd89a4fa61eeee9133b6df46c1ef8fcb8a95871be26b143a46fec25936c492ecba7c"
          "2954b6a97c77812ef46350a5e463a1b84ca8c4c1f45be52b4a675523e74c7895a4a6"
          "166200422596299963b0c292343433791229beb769205d9da5ec012e6711465e5913"
          "b883fa57de4b39dfdcf73767a542cf2874ce8a75f864d3681d8f213e3b1afc01260b"
          "f7f06888d5e8952a40b463bda28c27c2804f2e07611a97222c8450ea0850269bb229"
          "5450d416ad64c65b946e559c6960add4aa5c2ff765bb09643164004c3b35df5d24c0"
          "db540fc509f28b86370c07eb23b319a19723628b1c2fbdfa1bea8dbf7bc2fa5be6b9"
          "0dbb37c6fcbdf96df7573d773f1e5b9d75e823fc40b8755f0ae8baf3e597d38d0754"
          "cdf12c07387fedbfbe194a522da420d6b1b3bc3848cc7163e5249122793281cba7a6"
          "e54f44883b01e4c4af35fd7d895fb2f925a96a04cb35be06c976e95d90d81a8a7756"
          "89053b4164791b07e5232bc0bd72d9209c033ecdbfbfc08e89e3263b245c919ff01b"
          "c4f0e14029e3122302621f704b6a83661c82117c3890cc9d5fbd38e35383c4fe6c3b"
          "b006d97b12a81ffeb9dce57db896bd9859fc9cc5929fc97d1b1e540a0ba411e6ef94"
          "296544176ed8338653e3f2c502007eddad1fa4955b90870973310e52accdaa004dc5"
          "6406cfd31af45785eaf9b8bc15bfc7e172a0ecc74457232a08d9f5b84012bcc5cf46"
          "7613ac35b9f687cf56b3702028669f9354e7c6666ff7016c6b55d59a8a0ed01d7d9d"
          "888246b6d68532d62854569db66b5ca1cf4eccd63ae3371e17e5a1ccb5af548cea0b"
          "8b61417362c18084373534cc46482de16c439fc54f69133946dfba7b62171bc6a6f5"
          "2ac31e02d0d81a295c6b18b9e569ce0630e2ace3df1b7066e1ec2a0515f0dcd73dc6"
          "c0de6973f04a880f60d94f743100c4009cb4448560b6bf1e6c0603c6de012a353d09"
          "bec5bf43d1c341bb8e98869e0bfebd4d1b3a586b267fd32ad76153b43e880325a9f4"
          "52a059beffce55438ee05a87469007e3e736d7b66d436c6ca9e2828f27f5960d091f"
          "95f843cda65e67ccbeeed4f96cf15a5d559577c1e9e37fb6e9ae961dfec445d98643"
          "5bd30eefc35fa39ddb3716aa88feb8ab0890dbc5e0192025c55ad5049adcb2be0667"
          "9151949744065f923c882c5a3ba7d569a1abde7eff6879fbe66dd3ef17d22b7aedd3"
          "fffffffbf902537dd9472e77871de8b7d491fa67a3e7b36e6e5764d56eba280bf883"
          "ff3932e62b0e8691f2bcf604b79d4c9d7481463431a171bd8bd9c22dd8b0da003c8f"
          "35a18bab2ff77bcdccae9f8a1f9deb008baf40323fde6e8342ee6aa099dd92dd53ee"
          "9320280200fa8d1fd4943076eb7522b5d8fed00bd55a397712df87a7963decf7c4d9"
          "9dee47120841f4e6ee8511d7717c2ec08b850bace7a046d4bd758e61672629a918a5"
          "e67468ec0536a475ce6ac8c7dc64eeeee4259448b154c20ea8aac8c3a88338fa03b5"
          "492ebb89acdce258670604ebc1f64aa8afc640b86475037afc32dd5963f136bf35f9"
          "747a7bf0f6747c35416aee350ffb2bb3aa9be2769d581371a19a98bcd2d18a1577d2"
          "bb4ff0dce377bd0c6d484731af82e441b28364f1b0904fbdea5a8191c5d8eae89463"
          "d6b0b40b00000000a01fe108d4b19f83090000d028d50aa8ab808e03b74adf514201"
          "000000000000023901000000000000fffeea1ac93b01182026f1912f44e3ed954f45"
          "ada36e2fe2275e6d82a958cc487dfe45dd11d2629a478471106734b107bb6146c998"
          "669712a23c3fceb8fae6af7dc0015906b6f83860a22600203984636f45366e5950bc"
          "95e4ed4a2f1e9aa826cb37760dff0bc6900b5e2a5cbc54a2984fa041d920c24b274d"
          "0ae426e3917b2a82b015961175515395bd6bef59df98b252704c203c5067dfbac15e"
          "a96c579bc86543288a8569fb3d6949bd6ac1fe470dd7327d1695f8d008d89e677f48"
          "7c1469cd3516cfd0c09e45916ec2936d909ec04db3d44506afcc469f80571dc8f3e2"
          "02102f72a88852920be7bf0a5d4b0dd656ee3d6a242fe8b43eaa0e14884aa78c8ade"
          "d9ed3482b65c17a1347b3dd7d2f09da2aea0a3ee042badf639a81914c4e309b17ffd"
          "20906e60b921a1cd8c26095ff0dc716748c908be864e02f047b6134f010000000000"
          "00b463bb8b7d6c9d71a01b65d77c4cd9a812a4d2438aaec418b84335eca565b606",
          &record)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {record}}};
}

// What refold wrote on 2026-12-28, in five chunks: lines of text; calls of x86,
// with the smallest table; calls of PowerPC; records of 40 bytes, without every
// third context; and 60 random bytes, twice.
absl::StatusOr<std::vector<Use>> UsesOfGeneralDeepPack() {
  std::string packed;
  if (!absl::HexStringToBytes(
          "ad1100000000000009010000000000000010ffffffffffffffffffffff0000000000"
          "b3848c40574cd5a20fa2e05129bd4237a8f2ad4139a8cd45f4a686e8090d6c0829e3"
          "f0f4c5f8bf86020be7f674855565ae9aedd34f15d69874d082cff711ef666e4c1c2b"
          "07c0aa3c095c89d466b0196a086f746ee4c600c9015ddf49130514020611d98d18e9"
          "a3ff7417eccd420f620f598a709fda6318016ebf97be5473e0e59412582b48d10316"
          "58f9717c59837a975300cbeb4eacfde0c6d63dae3366f56fee53c6f13ac7e1ee56c4"
          "a481ea15a749af9564d4ada35b08a375fff59735fd479f3b275865aca4cd405e758c"
          "de974bdec72491c852e13996e1dd21d12b3260df7567ce11888a43f3b70cfee409da"
          "93fac415909f982ce536fca811437ea3af862225d8f60d9efdb8e2581b0000000000"
          "008200000000000000010affffffffffffffffffffff00000000001725325eef7ba4"
          "14e8dbc3fd7791e38d232991e05807edd5b6e5edd999a03407bb7e9941b883993844"
          "a14b3dbbb1dbbced056dd902520f441192c597af1e9acf41bd87d428ed246fb6b6b9"
          "6af29a835558c7bdb7643ca01c1479c393ae82836639fee9e8927d94fc1de7ebc575"
          "8258d88ba804aa909be99c050105940447537d1a93800c0000000000002500000000"
          "000000020effffffffffffffffffffff0000000000b7ffff8534da3e267c6f227d39"
          "11e135ff61644472b7f4b953bf49022638cf900e7cb69d9a7017000000000000d302"
          "00000000000000126ddbb66ddbb66ddbb66ddb0000000000ffec2d553cd7dd21d246"
          "b12d5a468df25b051ff9f8053a979d41409cfe241685608075162f31b4d05ed2c100"
          "6037e15b6ac714cb94434aab98d2d712fe5b19d231df9768b63b699e941e00982153"
          "8a44bc9d8e4a12efca99c133cc0d28ec4a5b1a6038e6411f765c5cb1f720095da74a"
          "52663f196ec6e30282778e49f6e5a356da90371e5f8401339540cfe9d316c6d8b607"
          "44a46bea6fe799bede8201dd061ba769187c35de061398ea812cab936ac6e5f2aa2d"
          "73aba2618e869b82a3b31356544ef94abe26a267715525670d9bdd98138188648961"
          "5abc88477f9f2753280b8a21dd4101ce8d548df6b1234eb6c15146f890da9004c5bf"
          "9748e1c60b0bd9ab9d2eea2489d3f3876b9f45513da0f968ac4dc673d91396250cca"
          "33cf1cb8fdbd1d75588330bf1c19e6d403f11861f5e73bc088d72b7d0a8113d017cd"
          "2ff8dad13fdb89ff7a94a6117bfd84fcb4c9c9cbd7641d2469ef00ab25be6bfb1156"
          "fad34fe6995b0ff777e398f0c08193252b5fe017d2a4b488ec4fa3e7639936c925bc"
          "e20efff70417f4b599186887b0037f50a73520bf451d5aefe328f869b2e6dd3ed11e"
          "186d26122ea985d65fc1b28fa9ba167cf53f442e987e9db42dbba7db173081a1e8cf"
          "a80e629471ef34e106c08bfef7a1b40cd5c29f3261d6420995b3c916a48a47bc991b"
          "62a91dfb3e57418780087ef4c7235aac849b9481efe3dbfb6b310f94ccea876fedfe"
          "3a92b2ddaa209380903129e98be68a3829682b96ea293a02e7219887d94a4308b9f3"
          "ef372a06d891fcc019b0b2bf14a456a236f527e8f184abc4d793243f00ca3a2a7f0e"
          "44b54b76dac243935f70586f44b4a92c3451882be11d5e1399ea6856613f34bd38bd"
          "371493a2937a115c6128209b248116907b63b99c04fc1638455ee12cd105aff17d86"
          "c91fae24269284983c644491aa87ea07e17bef3eb078543e2eeabc3ed3f3140ebcc5"
          "7ed789223e19827c6908d664960bcf6da3fec9c371d00cb218b7474a9b5ab1d82078"
          "000000000000005800000000000000000affffffffffffffffffffff0000000000da"
          "1148f6fed1837bbdd16724bc856d88bb1c7c6ce1984fa8722f5236001b4f23cd327e"
          "d75cd1cbb74a5877dd89aceb77ad86bfcc9e04b50d33b4216a9795ab140644fc6e72"
          "6a1bb90215bcbadfe9e170f4c3f70873ea3733",
          &packed)) {
    return absl::InternalError("not hexadecimal");
  }
  return std::vector<Use>{{.parameters = "", .inputs = {packed}}};
}

// By name and version. A new function has to be here.
absl::StatusOr<std::map<std::string, std::vector<Use>>> AllUses() {
  std::map<std::string, std::vector<Use>> uses;
  uses["join 1"] = {{.parameters = "", .inputs = {"abc", "", "defg"}}};
  uses["slice 1"] = {
      {.parameters = SliceParameters(2, 3), .inputs = {"abcdefg"}}};
  const std::array kParts = {GatheredPart{0, 5, 2}, GatheredPart{1, 0, 4},
                             GatheredPart{0, 1, 1}};
  uses["gather 1"] = {
      {.parameters = GatherParameters(kParts), .inputs = {"abcdefg", "0123"}}};
  uses["gather 2"] = {{.parameters = ShortGatherParameters(kParts),
                       .inputs = {"abcdefg", "0123"}}};
  ASSIGN_OR_RETURN(uses["unxz 1"], UsesOfUnxz());
  ASSIGN_OR_RETURN(uses["deflate-pack 2"], UsesOfDeflatePack());
  ASSIGN_OR_RETURN(uses["deflate-pack 3"], UsesOfDeflatePackWithSearched());
  ASSIGN_OR_RETURN(uses["rar4-pack 3"], UsesOfRar4Pack());
  ASSIGN_OR_RETURN(uses["h264-fast-pack 1"], UsesOfH264FastPack());
  ASSIGN_OR_RETURN(uses["h264-pack 3"], UsesOfH264Pack());
  ASSIGN_OR_RETURN(uses["general-deep-pack 1"], UsesOfGeneralDeepPack());
  ASSIGN_OR_RETURN(uses["h264-deep-pack 2"], UsesOfH264DeepPack());
  ASSIGN_OR_RETURN(uses["h265-fast-pack 1"], UsesOfH265FastPack());
  ASSIGN_OR_RETURN(uses["h265-pack 2"], UsesOfH265Pack());
  ASSIGN_OR_RETURN(uses["jpeg-pack 4"], UsesOfJpegPack());
  ASSIGN_OR_RETURN(uses["jpeg-pack 5"], UsesOfQuickJpegPack());
  ASSIGN_OR_RETURN(uses["jpeg-scans 1"], UsesOfJpegScans());
  ASSIGN_OR_RETURN(uses["lens-picture 2"], UsesOfLensPicture());
  ASSIGN_OR_RETURN(uses["lossless-tiles 2"], UsesOfLosslessTiles());
  ASSIGN_OR_RETURN(uses["sensor-picture 2"], UsesOfSensorPicture());
  ASSIGN_OR_RETURN(uses["transport-stream 2"], UsesOfTransportStream());
  ASSIGN_OR_RETURN(uses["program-stream 2"], UsesOfProgramStream());
  ASSIGN_OR_RETURN(uses["adpcm 2"], UsesOfAdpcm());
  ASSIGN_OR_RETURN(uses["adx 2"], UsesOfAdx());
  ASSIGN_OR_RETURN(uses["sound 2"], UsesOfSound());
  ASSIGN_OR_RETURN(uses["sound-deep 2"], UsesOfDeepSound());
  ASSIGN_OR_RETURN(uses["unpack 1"], UsesOfUnpack());
  ASSIGN_OR_RETURN(uses["unpack 2"], UsesOfCheckpointedUnpack());
  ASSIGN_OR_RETURN(uses["unrar 1"], UsesOfUnrar());
  uses["unrar 2"] = {UseOfUnrar5(3), UseOfUnrar5(4)};
  ASSIGN_OR_RETURN(uses["unrar 3"], UsesOfCheckpointedUnrar5());
  uses["unrar4 1"] = UsesOfUnrar4(0);
  ASSIGN_OR_RETURN(uses["unrar4 2"], UsesOfCheckpointedUnrar4());
  ASSIGN_OR_RETURN(uses["chd-image 1"], UsesOfChdImage());
  ASSIGN_OR_RETURN(uses["subchannel 1"], UsesOfSubchannel());
  ASSIGN_OR_RETURN(uses["cd-image 1"], UsesOfCdImage());
  ASSIGN_OR_RETURN(uses["gamecube-disc 1"], UsesOfGameCubeDisc());
  ASSIGN_OR_RETURN(uses["gcz 1"], UsesOfGcz());
  return uses;
}

void Add(Blake3 &hash, std::string_view text) {
  // Its size too, so that no two lists of texts are the same.
  hash.Update(bedrock::BlobOf(absl::StrCat(text.size(), " ")));
  hash.Update(bedrock::BlobOf(text));
}

struct Pin {
  std::string_view function;
  // The hashes of all that it was given and of all that it made.
  std::string_view inputs;
  std::string_view outputs;
};
constexpr Pin kPins[] = {
    {"adpcm 2",
     "8dbcc9811d2f4ab0f9b4ea0bd1ba5f3e851704e576933809073e3f5fb66db1f1",
     "2be6eeeec80c3f286d0f6568c7eb136672e61fbad8c351804b851447a1e08a65"},
    {"adx 2",
     "7947e5ac6633955d401e74e002c0d34267514a2570575f225737ec3506565402",
     "eff3ef57da153871cbb2917a69048883402735bd190d34a6ce139eeb6176d052"},
    {"cd-image 1",
     "efce54a69e252ab52dd7733d8b13327c2b8fa86e150759af31851da35fa56b1d",
     "82ccb4bc9a0dbb15d301489d58214e976032cecca91b990458dc05a838fec685"},
    {"chd-image 1",
     "706edb8674f372ca3fe76e6f52131225477a6d35b5619624e4dfb964b623bf64",
     "68503abf1b3f7fb04f79e30cd96690db64e91c2d25355e2581f0d2798b248813"},
    {"deflate-pack 2",
     "8afbc3f7d07a38d86ff50d8b47309777935f25188630ec1365f90ac6a6f8792b",
     "668685ff3156162def1eaabdafc07643c831b770af7f596d61d99fef7d9717fa"},
    {.function = "deflate-pack 3",
     .inputs =
         "af2e32b4397c252d3d3e9405a3945a54df456e0f629f9baa5ca79a8067681bc2",
     .outputs =
         "668685ff3156162def1eaabdafc07643c831b770af7f596d61d99fef7d9717fa"},
    {"gather 1",
     "80cf64c9e96dad25d991acac670cae528e65d4b78367bed9e29cbdd7ca0aae91",
     "22a0663dd6654e53bfb4a89fe822b664b59be0695f5088fc0adc62ccbd8b4730"},
    {"gather 2",
     "745f1c700cc9485a5fe4efc4bbe4aac678fa78337538e3f6f81c362d0716b333",
     "22a0663dd6654e53bfb4a89fe822b664b59be0695f5088fc0adc62ccbd8b4730"},
    {"gamecube-disc 1",
     "7a0fad17c03edbbbe7152a33a652eac376461b915779a4284fa07bf9ba12f84c",
     "57e18ed5b49d2f06169b8b668af00663b75c561195299f37518abba93a2e239d"},
    {"gcz 1",
     "03509e996acca267f31560e36cc78487d0947bcd11d70e6769a8a513e7ac8728",
     "1511f3cdb7082b2a7d8e22c90cdc710498a7729c274e432b1d4e8c361b310c00"},
    {"general-deep-pack 1",
     "e98495daa50ac19a342da02da0d67e0285861404a59b3f489b47cf82fe8e3c57",
     "6a95f9fa8eb6b6615fca9af0d4f696820eb3600e8b13edf903f449bf422f78a3"},
    {"h264-deep-pack 2",
     "1900a1870e613e870aaac8f160fe43d0613ccc632341cc9df652128f7c42006d",
     "74bb405d8d491422b31bafdcfd7980f4cee58236ef810bc6a8abe37d9d4a1552"},
    {"h264-fast-pack 1",
     "aa72d52cbdeef58bf1c731dba939189f10b4a1c5eb7196b652bac1027668fcf9",
     "74bb405d8d491422b31bafdcfd7980f4cee58236ef810bc6a8abe37d9d4a1552"},
    {"h264-pack 3",
     "c0323957fb0e4582202431715cd696feec6051ee6d8066032aea7c8dfc4ad2f2",
     "74bb405d8d491422b31bafdcfd7980f4cee58236ef810bc6a8abe37d9d4a1552"},
    {"h265-fast-pack 1",
     "abde7062664005ad040e9e1daee6913dbe97a2ba61347af4016368bb0166f841",
     "931528bab353c04abab3c6f4211ae609b02494e0fc5341d291b7f5946c671728"},
    {"h265-pack 2",
     "35a8d5b3f8592ac1ea06e7bcb17544e889e6bc1c0a661c0b964a52a8d14eb5f2",
     "931528bab353c04abab3c6f4211ae609b02494e0fc5341d291b7f5946c671728"},
    {"join 1",
     "186efc3168ae59f288adff680575ebb2876bf7ad434ac13754726e2796c90859",
     "dedf867d93ccb697c139df729589ee9723634096566d06a97279b600234711cc"},
    {"jpeg-pack 4",
     "73a5abdfc094d60ef5b57e2480a52408cf6734811ce7709389e7419c47b36466",
     "557d7f12b6db538e860a140773f8d39dee16c9b36284dd35963c071ec21b020d"},
    {"jpeg-pack 5",
     "ac85e1cf0600263e11238a7cda39ee9a3f5e664e432bd5af25e1b19b284ea257",
     "5a13a3195d3af5d3c606a6bf9974f347158d06a7d4df2e34686ad327a8aa083b"},
    {"jpeg-scans 1",
     "0357abe2dea43c6ef591ec04c1225bb38172ffaa7691b86918fda617991f1fba",
     "470f991a309c5d4ad481657c7271973d4cfcd4d0156187c122975ecccf3fa7a7"},
    {"lens-picture 2",
     "0e9d58f02ad14562b79f492506d63d0a8d3bb7f84fbe3533ed138d6a68f51a39",
     "41591c9c5d9620ed9ec335bafa676e288a7d282ec426702f846a194ef151f9e4"},
    {"lossless-tiles 2",
     "2d68894ef9b3ee5f07039bb09e2deb96a21bc4ab03ad31e97309982cae806e03",
     "d0ea3b500ccc8bd44a26f9c8c81c332a413a290a3b2bb3d0ed50f139381546b1"},
    {"program-stream 2",
     "378a17ade4d0b792e7a826b968bbee91bea75a84753fcd027c3e78c0999fef8d",
     "54aab9a477833fd8f8ce7c02485605e24ecac2fda565c7dad5fbac0000701834"},
    {"rar4-pack 3",
     "6783aed78d857e958ec181ddf2c4f7e46f2512c4ef6702603c275df287cdcd2b",
     "005beefe55d311c2b4b9a9dcd98d35fdfbb0c3af3b0f3d3f3c5291888b95a1c5"},
    {"sensor-picture 2",
     "9129ce37710b2e29a37cc33406dbcaf5b4a7b885232e02fe93c5085aac5d5cd7",
     "ecbc99a60b953ecded9573b8a12deea726b50a4c5a8154da33d93969595e60e2"},
    {"slice 1",
     "1f643f8b95ff1293071980598df72e8bbcebbf058ceeda2ea7598ab2cd667d93",
     "f8f73a3b9b0f5ac5630d038d9d44815f9d89e72e4b18939bfd0c099dd034f254"},
    {"sound 2",
     "7d6eb2c76a24a7c6ad5c5d89fb658a4c3d3df42f201bb2e1c4b478d96b38a24d",
     "3e171f9850da18795a8995eef89d2222158371b0258b101d1c3156595428a44f"},
    {"sound-deep 2",
     "b192abd3b2ec2b9a0b07a6002bd6224d50136747b8108ce820c277410566246d",
     "3e171f9850da18795a8995eef89d2222158371b0258b101d1c3156595428a44f"},
    {"subchannel 1",
     "05f7d95ed545a784b2fdb28ac1ee7b68b97f21128e10043bf330d3dc3709d073",
     "d22db05974346b80e0f1524ae85195a692490763dfb7e3267e5bed49c7814816"},
    {"transport-stream 2",
     "99a0283f0caf115b99941bd1a257bb1e84f62b419e41525fc9c88fb9a415a4e6",
     "63e51540bacb6aa8ff39af468d725ec77695688b90bf62b9bae64648c66e9ea1"},
    {"unpack 1",
     "5e2e723504705136901667a2336bd1ef968a4e376ca508ffc28d5cda547d87d7",
     "983103d9ea7e081e0da175abe358a036b3437d5164aee6424160713eb687f00d"},
    {"unpack 2",
     "2cec4eb4456df3091146e826b0091c7788248ecf61fbfaf1d7358303998e8a25",
     "76f373af331d23af990c69c400f65b1573531dba71153c57487656b067f16907"},
    {"unrar 1",
     "934531b58e5ebd67c69a01521a23199b7e5dd85dcba85f6c1a5e6f59191de3e6",
     "67c6d415bbc885cf832d9892181878d5532ced57efdc20617cb7c62f2db0edd3"},
    {"unrar 2",
     "c877e0efa1f5f5fedbe78b624384c9c6c48dd86b67367083cf2b8a3f1e9115f6",
     "0872186df153ccffb35507e13506de7ee6e6e68d3939b9d21420bbe536595d46"},
    {"unrar 3",
     "5d1edd624e7c589ba3fb764fe2bc3f702b40046a0d3dadc7b981f6abfbf4e965",
     "3dbfcbfd305aa869d4fd6fa7fa41936d60c8e5bbc140a1930ef20c6bb7d6c9b1"},
    {"unrar4 1",
     "aea10ef9a7ce738116f0206e7f1f09e96d7f1b46040a0b4db092f954a71e21f4",
     "bb9b23d70b18ed9b232cabe6e21da2b0258d8c0c5dd47ab89b5726dfdc7b5806"},
    {"unrar4 2",
     "82eaa205a22466d14891f68367c2f700ff5cde1a1878cbfe7fff90beb5e77bc5",
     "d5c891eccb80d3c2023ed5fcfad9cbae080dc8e8d87a153fd6097d86563838bd"},
    {"unxz 1",
     "8575152df4485819780517705392cdb6f867ce82291893f98d04bf35abebbc42",
     "4a7e3fa554953ae64b931299e3faf76f2b77112f0a012ea7489ada65d280db9c"},
};

// Of all processes, those whose parent is `parent`.
std::vector<pid_t> ChildrenOf(pid_t parent) {
  std::vector<pid_t> children;
  for (const auto &entry : std::filesystem::directory_iterator("/proc")) {
    pid_t process = 0;
    if (!absl::SimpleAtoi(entry.path().filename().string(), &process)) continue;
    // Its number, its name in brackets, its state and its parent. It may be
    // gone by now.
    absl::StatusOr<std::string> read =
        bedrock::ReadFileToString((entry.path() / "stat").string());
    bedrock::LogIfFailed(read.status(), "the parent of a process that ended");
    std::string stat = read.value_or("");
    std::vector<std::string_view> fields =
        absl::StrSplit(std::string_view(stat).substr(stat.rfind(')') + 1), ' ');
    int its_parent = 0;
    if (fields.size() > 2 && absl::SimpleAtoi(fields[2], &its_parent) &&
        its_parent == parent) {
      children.push_back(process);
    }
  }
  return children;
}

TEST(FunctionOutputsTest, NeverChange) {
  ASSERT_OK_AND_ASSIGN(auto uses, AllUses());
  const std::set<std::string_view> kInThisProcess = {"gather", "join", "slice"};
  const std::set<std::string_view> kDeep = {"general-deep-pack",
                                            "h264-deep-pack", "sound-deep"};
  std::set<std::string> found;
  Functions functions = AllFunctions(testing::TempDir());
  // Which starts the others.
  std::vector<pid_t> starter = ChildrenOf(::getpid());
  ASSERT_EQ(starter.size(), 1);
  for (const auto &function : functions) {
    std::string name = absl::StrCat(function->name(), " ", function->version());
    SCOPED_TRACE(name);
    EXPECT_TRUE(found.insert(name).second)
        << "The store takes the first of two, whatever it makes";
    // The store has to know those that are slow to read.
    EXPECT_EQ(function->is_deep(), kDeep.contains(function->name()));
    Blake3 inputs;
    Blake3 outputs;
    for (const Use &use : uses[name]) {
      Add(inputs, use.parameters);
      std::vector<std::unique_ptr<const Bytes>> opened;
      for (const std::string &input : use.inputs) {
        Add(inputs, input);
        opened.push_back(InMemory(input));
      }
      ASSERT_OK_AND_ASSIGN(
          std::unique_ptr<const Bytes> bytes,
          OpenOwning(*function, use.parameters, std::move(opened)));
      // Those that only put bytes in another order need no process.
      bool has_process = !ChildrenOf(starter[0]).empty();
      EXPECT_EQ(has_process, !kInThisProcess.contains(function->name()));
      ASSERT_OK_AND_ASSIGN(std::string output, ReadAll(*bytes));
      EXPECT_FALSE(output.empty());
      Add(outputs, output);
    }
    auto pin = absl::c_find_if(
        kPins, [&](const Pin &one) { return one.function == name; });
    ASSERT_NE(pin, std::end(kPins)) << "A new function has no pin";
    EXPECT_EQ(outputs.Hex(), pin->outputs) << "It makes other bytes";
    EXPECT_EQ(inputs.Hex(), pin->inputs) << "It is given other bytes";
  }
  for (const Pin &pin : kPins) {
    EXPECT_TRUE(found.contains(std::string(pin.function)))
        << pin.function << " is gone, and with it what it makes";
  }
}

}  // namespace
}  // namespace refold

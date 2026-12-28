// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/store_sample.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "refold/archive_functions.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/pieces.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/hash.h"
#include "refold/store.h"
#include "refold/testonly/file_bytes.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

constexpr std::string_view kFirstLine = "refold store sample 1";
constexpr std::string_view kHas = "has ";
constexpr std::string_view kFile = "file ";
constexpr size_t kBytesInALine = 32;

ObjectId IdOfText(std::string_view text) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(text));
  return {.hash = hash.Digest()};
}

// Longer than the parts that the store keeps hashes of.
std::string Numbers() {
  std::string numbers;
  for (uint64_t i = 0; i < 100'000; ++i) absl::StrAppend(&numbers, i % 7, "\n");
  return absl::StrCat(numbers, numbers);
}

absl::StatusOr<std::string> Pack(const std::string &contents,
                                 const std::string &scratch) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, scratch,
                                O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
  const std::array<uint64_t, 1> kGroups = {contents.size()};
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(
      WriteXzBlocks(*computing, *InMemory(contents), kGroups, out).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed, BytesOf(out));
  return ReadAll(*packed);
}

// One of each type, and everything that an inode may have.
Tree MakeTree(const ObjectId &contents, uint64_t size) {
  Tree tree;
  tree.info = {.written_by = "a sample",
               .file_systems = {{.major = 8,
                                 .minor = 1,
                                 .type = 0x9123683E,
                                 .name = "btrfs",
                                 .options = "compress=zstd"},
                                {.major = 0,
                                 .minor = 40,
                                 .type = 0xEF53,
                                 .name = "ext4",
                                 .options = ""}},
               .not_looked_for = {"trusted attributes"}};
  auto add = [&](uint32_t mode, uint64_t links) -> Inode & {
    Inode &inode = tree.nodes.emplace_back().inode;
    inode.mode = mode;
    inode.owner = 1000;
    inode.group = 4'294'967'294;
    inode.owner_name = "someone";
    inode.group_name = "some group";
    inode.links = links;
    inode.modified = {.seconds = -5, .nanoseconds = 999'999'999};
    inode.accessed = {.seconds = 1'700'000'000, .nanoseconds = 1};
    inode.changed = {.seconds = 1'700'000'001, .nanoseconds = 0};
    inode.number = 256 + tree.nodes.size();
    return inode;
  };
  add(S_IFDIR | 01755, 2).flags = 0;
  tree.nodes[0].entries = {{.name = "a", .inode = 2, .place = 1},
                           {.name = "b", .inode = 2, .place = 0},
                           {.name = "disk", .inode = 3, .place = 2},
                           {.name = "elsewhere", .inode = 4, .place = 4},
                           {.name = "hole", .inode = 5, .place = 8},
                           {.name = "link\xFF", .inode = 6, .place = 3},
                           {.name = "long", .inode = 7, .place = 9},
                           {.name = "pipe", .inode = 8, .place = 7},
                           {.name = "socket", .inode = 9, .place = 6},
                           {.name = "terminal", .inode = 10, .place = 5}};
  Inode &file = add(S_IFREG | 04640, 2);
  file.size = size;
  file.blocks = 8;
  file.born = {.seconds = 1'600'000'000, .nanoseconds = 7};
  file.flags = 0x10;
  file.extended_flags = {
      .flags = 1, .extent_size = 4096, .project = 42, .copy_extent_size = 8192};
  file.attributes = {{.name = "security.capability", .value = "\1\2"},
                     {.name = "user.note", .value = std::string("\0x", 2)}};
  file.content = contents;
  file.data = {{.offset = 0, .size = 4096}, {.offset = 8192, .size = 4096}};
  file.shares = 1;
  file.verity = "1:00ff";
  Inode &disk = add(S_IFBLK | 0600, 1);
  disk.major = 259;
  disk.minor = 7;
  Inode &elsewhere = add(S_IFREG | 0444, 1);
  elsewhere.size = 3;
  elsewhere.content = ObjectId{};
  elsewhere.not_kept = "it stays where it is";
  elsewhere.shares = 1;
  Inode &hole = add(S_IFREG | 0600, 1);
  hole.size = uint64_t{5} << 40;
  hole.content = ObjectId{};
  hole.not_kept = "it is too long";
  hole.data.emplace();
  add(S_IFLNK | 0777, 1).target = "../a";
  Inode &long_file = add(S_IFREG | 0600, 1);
  long_file.size = (uint64_t{5} << 40) + 4096;
  long_file.content = ObjectId{};
  long_file.not_kept = "it is too long";
  long_file.data = {{.offset = uint64_t{5} << 40, .size = 4096}};
  add(S_IFIFO | 0600, 1).file_system = 1;
  add(S_IFSOCK | 02755, 1);
  Inode &terminal = add(S_IFCHR | 0620, 1);
  terminal.major = 4;
  terminal.minor = 64;
  return tree;
}

struct MadeObject {
  Recipe recipe;
  std::string content;
};

MadeObject Made(const std::string &object, std::string function,
                uint32_t version, std::string parameters,
                std::vector<ObjectId> inputs) {
  return {.recipe = {.object = IdOfText(object),
                     .size = object.size(),
                     .function = std::move(function),
                     .version = version,
                     .parameters = std::move(parameters),
                     .inputs = std::move(inputs)},
          .content = object};
}

absl::Status Fill(Store &store, const std::string &outside,
                  const std::string &scratch) {
  const std::string kNumbers = Numbers();
  ASSIGN_OR_RETURN(std::string packed, Pack(kNumbers, scratch));
  auto put = [&](const std::string &bytes) {
    return store.Put(*InMemory(bytes));
  };
  auto commit = [&](const MadeObject &made) {
    std::unique_ptr<const Bytes> original = InMemory(made.content);
    const Conversion one = {.recipe = made.recipe, .original = original.get()};
    return store.Commit(std::span(&one, 1));
  };
  // Never stored itself, so that the sample is small.
  ASSIGN_OR_RETURN(ObjectId xz, put(packed));
  RETURN_IF_ERROR(commit(Made(kNumbers, "unxz", 1, "", {xz})));
  // Stored itself first, and then a step to another, which is made in one way
  // after another.
  RETURN_IF_ERROR(put("cde").status());
  ASSIGN_OR_RETURN(ObjectId letters, put("abcdefg"));
  ASSIGN_OR_RETURN(ObjectId digits, put("0123"));
  RETURN_IF_ERROR(
      commit(Made("cde", "slice", 1, SliceParameters(2, 3), {letters})));
  RETURN_IF_ERROR(
      commit(Made("cde0123", "join", 1, "", {IdOfText("cde"), digits})));
  const std::array kParts = {GatheredPart{0, 2, 3}, GatheredPart{1, 0, 4}};
  RETURN_IF_ERROR(commit(Made("cde0123", "gather", 1, GatherParameters(kParts),
                              {letters, digits})));
  RETURN_IF_ERROR(
      commit(Made("cde0123", "gather", 2, ShortGatherParameters(kParts),
                  {letters, digits})));
  RETURN_IF_ERROR(store.AddRoot(IdOfText("cde")));
  // Stored itself, and then made in one way after another.
  RETURN_IF_ERROR(put("bcd").status());
  RETURN_IF_ERROR(
      commit(Made("bcd", "slice", 1, SliceParameters(1, 3), {letters})));
  const std::array kPart = {GatheredPart{0, 1, 3}};
  RETURN_IF_ERROR(
      commit(Made("bcd", "gather", 1, GatherParameters(kPart), {letters})));
  RETURN_IF_ERROR(store.AddRoot(IdOfText("bcd")));
  RETURN_IF_ERROR(store.NoteTried(IdOfText("cde0123"), "contents", 9));
  RETURN_IF_ERROR(store.NoteTried(IdOfText("cde0123"), "another", 1));
  RETURN_IF_ERROR(
      store.AddRoot(IdOfText("cde0123"), /*is_manifest=*/false, Mode::kDeep));
  RETURN_IF_ERROR(put("").status());

  RETURN_IF_ERROR(bedrock::WriteStringToFile(outside, "a file outside"));
  ASSIGN_OR_RETURN(ObjectId located, store.Locate(outside));
  RETURN_IF_ERROR(store.AddRoot(located));

  ASSIGN_OR_RETURN(
      std::string manifest,
      EncodeManifest(MakeTree(IdOfText(kNumbers), kNumbers.size())));
  ASSIGN_OR_RETURN(ObjectId tree, put(manifest));
  RETURN_IF_ERROR(store.AddRoot(tree, /*is_manifest=*/true));
  // Another one, for the deep archive.
  Tree empty;
  empty.info.file_systems.emplace_back();
  Inode &root = empty.nodes.emplace_back().inode;
  root.mode = S_IFDIR | 0755;
  root.links = 2;
  ASSIGN_OR_RETURN(manifest, EncodeManifest(empty));
  ASSIGN_OR_RETURN(tree, put(manifest));
  return store.AddRoot(tree, /*is_manifest=*/true, Mode::kDeep);
}

std::string_view NameOf(Mode mode) {
  return mode == Mode::kDeep ? "deep" : "normal";
}

// Any bytes as one word.
std::string Word(std::string_view bytes) {
  return absl::StrCat("=", absl::BytesToHexString(bytes));
}

std::string Describe(const Recipe &recipe) {
  std::string text = absl::StrCat(
      recipe.object.Hex(), " size ", recipe.size, " by ", recipe.function, " ",
      recipe.version, " parameters ", Word(recipe.parameters), " proved by ",
      Word(recipe.proved_by), " from");
  for (const ObjectId &input : recipe.inputs) {
    absl::StrAppend(&text, " ", input.Hex());
  }
  return text;
}

std::string Describe(const TimeStamp &time) {
  return absl::StrCat(time.seconds, "/", time.nanoseconds);
}

std::string Describe(const Inode &inode) {
  std::string text =
      absl::StrCat("mode ", absl::Hex(inode.mode), " owner ", inode.owner, " ",
                   Word(inode.owner_name), " group ", inode.group, " ",
                   Word(inode.group_name), " size ", inode.size, " blocks ",
                   inode.blocks, " links ", inode.links);
  absl::StrAppend(&text, " modified ", Describe(inode.modified), " accessed ",
                  Describe(inode.accessed), " changed ",
                  Describe(inode.changed));
  if (inode.born.has_value()) {
    absl::StrAppend(&text, " born ", Describe(*inode.born));
  }
  absl::StrAppend(&text, " at ", inode.file_system, " ", inode.number,
                  " device ", inode.major, " ", inode.minor);
  if (inode.flags.has_value()) absl::StrAppend(&text, " flags ", *inode.flags);
  if (inode.extended_flags.has_value()) {
    const ExtendedFlags &flags = *inode.extended_flags;
    absl::StrAppend(&text, " extended ", flags.flags, " ", flags.extent_size,
                    " ", flags.project, " ", flags.copy_extent_size);
  }
  for (const Attribute &one : inode.attributes) {
    absl::StrAppend(&text, " attribute ", Word(one.name), " ", Word(one.value));
  }
  absl::StrAppend(&text, " target ", Word(inode.target));
  if (inode.content.has_value()) {
    absl::StrAppend(&text, " content ", inode.content->Hex(), " ",
                    Word(inode.not_kept));
  }
  if (inode.data.has_value()) {
    absl::StrAppend(&text, " holes");
    for (const Stretch &one : *inode.data) {
      absl::StrAppend(&text, " data ", one.offset, " ", one.size);
    }
  }
  absl::StrAppend(&text, " shares ", inode.shares, " verity ",
                  Word(inode.verity));
  return text;
}

absl::Status DescribeManifest(std::unique_ptr<const Bytes> bytes,
                              const std::string &hex,
                              std::vector<std::string> &lines) {
  ASSIGN_OR_RETURN(std::unique_ptr<Manifest> manifest,
                   Manifest::Open(std::move(bytes)));
  RETURN_IF_ERROR(manifest->CheckWhole());
  const std::string kOf = absl::StrCat(" of ", hex, " ");
  const ManifestInfo &info = manifest->info();
  lines.push_back(absl::StrCat("written", kOf, Word(info.written_by)));
  for (const FileSystem &one : info.file_systems) {
    lines.push_back(absl::StrCat("file-system", kOf, one.major, " ", one.minor,
                                 " ", one.type, " ", Word(one.name), " ",
                                 Word(one.options)));
  }
  for (const std::string &one : info.not_looked_for) {
    lines.push_back(absl::StrCat("not-looked-for", kOf, Word(one)));
  }
  for (uint64_t i = 1; i <= manifest->inodes(); ++i) {
    ASSIGN_OR_RETURN(Manifest::Found found, manifest->Get(i));
    lines.push_back(absl::StrCat("inode", kOf, i, " ", Describe(found.inode)));
    for (uint64_t j = 0; j < found.entries; ++j) {
      ASSIGN_OR_RETURN(Entry entry, manifest->GetEntry(found, j));
      lines.push_back(absl::StrCat("entry", kOf, i, " ", j, " ",
                                   Word(entry.name), " ", entry.inode, " ",
                                   entry.place));
    }
  }
  return absl::OkStatus();
}

// The object by a read of its parts and as a whole, and what is noted of it,
// but not with what a better form was looked for: that is a hint, which a later
// refold may drop.
absl::Status DescribeObject(Store &store, const ObjectId &id,
                            std::vector<std::string> &lines) {
  const std::string kHex = id.Hex();
  ASSIGN_OR_RETURN(std::optional<Place> place, store.FindPlace(id));
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store.FindRecipe(id));
  ASSIGN_OR_RETURN(bool is_stored, store.IsStored(id));
  if (place.has_value()) {
    lines.push_back(absl::StrCat("place ", kHex, " size ", place->size,
                                 " modified ", place->modified_seconds, "/",
                                 place->modified_nanoseconds, " path ",
                                 Word(place->path)));
  }
  if (recipe.has_value()) {
    lines.push_back(absl::StrCat("recipe ", Describe(*recipe)));
  }
  if (is_stored || recipe.has_value()) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, store.Get(id));
    RETURN_IF_ERROR(ReadWhole(
        *bytes, id,
        [](uint64_t, std::span<const uint8_t>) { return absl::OkStatus(); }));
    lines.push_back(absl::StrCat("object ", kHex, " size ", bytes->size(),
                                 is_stored ? " stored" : " made"));
  }
  ASSIGN_OR_RETURN(std::optional<Former> former, store.FindFormer(id));
  if (former.has_value()) {
    lines.push_back(absl::StrCat("former ", kHex,
                                 former->has_bytes ? " bytes" : " no-bytes"));
    if (former->recipe.has_value()) {
      lines.push_back(
          absl::StrCat("former-recipe ", Describe(*former->recipe)));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<std::string>> DescribeStore(
    const std::string &directory, const std::string &scratch) {
  ASSIGN_OR_RETURN(
      std::unique_ptr<Store> store,
      Store::Open(directory, AllFunctions(scratch), Store::IfMissing::kFail));
  std::vector<std::string> lines;
  ASSIGN_OR_RETURN(std::vector<ObjectId> objects, store->List());
  for (const ObjectId &id : objects) {
    RETURN_IF_ERROR(DescribeObject(*store, id, lines));
  }
  ASSIGN_OR_RETURN(std::vector<ObjectId> asked_for, store->AskedFor());
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> needed, store->Needed());
  for (const ObjectId &id : objects) {
    if (absl::c_linear_search(asked_for, id)) {
      lines.push_back(absl::StrCat("asked-for ", id.Hex()));
    }
    if (needed.contains(id)) {
      lines.push_back(absl::StrCat("needed ", id.Hex()));
    }
  }
  ASSIGN_OR_RETURN(std::vector<Root> roots, store->Roots());
  for (const Root &root : roots) {
    lines.push_back(absl::StrCat("root ", root.object.Hex(),
                                 root.is_manifest ? " manifest " : " file ",
                                 NameOf(root.mode)));
    if (!root.is_manifest) continue;
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                     store->Get(root.object));
    RETURN_IF_ERROR(
        DescribeManifest(std::move(bytes), root.object.Hex(), lines));
  }
  return lines;
}

absl::StatusOr<StoreSample> MakeStoreSample(const std::string &scratch) {
  ASSIGN_OR_RETURN(std::string made,
                   bedrock::MakeTempDirectory(scratch, "sample"));
  const std::string kDirectory = absl::StrCat(made, "/store");
  {
    ASSIGN_OR_RETURN(std::unique_ptr<Store> store,
                     Store::Open(kDirectory, AllFunctions(made),
                                 Store::IfMissing::kMake, "sample"));
    RETURN_IF_ERROR(Fill(*store, absl::StrCat(made, "/outside"), made));
  }
  StoreSample sample;
  ASSIGN_OR_RETURN(sample.has, DescribeStore(kDirectory, made));
  std::error_code error;
  for (auto file =
           std::filesystem::recursive_directory_iterator(kDirectory, error);
       file != std::filesystem::recursive_directory_iterator();
       file.increment(error)) {
    if (error) break;
    if (file->is_directory()) continue;
    std::string path = file->path().string();
    ASSIGN_OR_RETURN(sample.files[std::string(absl::StripPrefix(
                         path, absl::StrCat(kDirectory, "/")))],
                     bedrock::ReadFileToString(path));
  }
  if (error) return absl::ErrnoToStatus(error.value(), kDirectory);
  bedrock::RemoveAll(made);
  return sample;
}

std::string EncodeStoreSample(const StoreSample &sample) {
  std::string text = absl::StrCat(kFirstLine, "\n");
  for (const std::string &line : sample.has) {
    absl::StrAppend(&text, kHas, line, "\n");
  }
  for (const auto &[path, contents] : sample.files) {
    absl::StrAppend(&text, kFile, path, "\n");
    for (std::string_view rest = contents; !rest.empty();
         rest = absl::ClippedSubstr(rest, kBytesInALine)) {
      absl::StrAppend(
          &text, absl::BytesToHexString(rest.substr(0, kBytesInALine)), "\n");
    }
  }
  return text;
}

absl::StatusOr<StoreSample> DecodeStoreSample(std::string_view text) {
  if (!absl::ConsumeSuffix(&text, "\n")) {
    return absl::InvalidArgumentError("The sample has no end");
  }
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  if (lines[0] != kFirstLine) {
    return absl::InvalidArgumentError("This is no sample of a store");
  }
  StoreSample sample;
  std::string *file = nullptr;
  for (std::string_view line : std::span(lines).subspan(1)) {
    if (absl::ConsumePrefix(&line, kHas)) {
      sample.has.emplace_back(line);
    } else if (absl::ConsumePrefix(&line, kFile)) {
      file = &sample.files[std::string(line)];
    } else if (std::string bytes;
               file != nullptr && absl::HexStringToBytes(line, &bytes)) {
      *file += bytes;
    } else {
      return absl::InvalidArgumentError(
          absl::StrCat("Not a line of a sample: ", line));
    }
  }
  return sample;
}

absl::Status UnpackStoreSample(const StoreSample &sample,
                               const std::string &directory) {
  for (const auto &[path, contents] : sample.files) {
    std::filesystem::path whole = absl::StrCat(directory, "/", path);
    std::error_code error;
    std::filesystem::create_directories(whole.parent_path(), error);
    if (error) return absl::ErrnoToStatus(error.value(), whole.string());
    RETURN_IF_ERROR(bedrock::WriteStringToFile(whole.string(), contents));
  }
  return absl::OkStatus();
}

}  // namespace refold

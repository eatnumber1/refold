// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/manifest.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/recipe.h"
#include "refold/hash.h"

namespace refold {
namespace {

// The number is the version of this form.
constexpr std::string_view kMagic = "refold manifest 1\n";
constexpr uint64_t kNumber = 8;
constexpr uint64_t kHeader = 5 * kNumber;
constexpr uint64_t kEntry = 2 * kNumber;
constexpr uint64_t kHash = 32;
constexpr size_t kBlock = size_t{1} << 20;
// No file system has longer names.
constexpr uint64_t kLongestName = 4096;

absl::Status Damaged(std::string_view what) {
  return absl::DataLossError(absl::StrCat("A manifest is damaged: ", what));
}

bool IsName(std::string_view name) {
  return !name.empty() && name != "." && name != ".." &&
         name.size() <= kLongestName &&
         name.find_first_of(std::string_view("/\0", 2)) ==
             std::string_view::npos;
}

void AppendTime(std::string &out, const TimeStamp &time) {
  AppendNumber(out, static_cast<uint64_t>(time.seconds));
  AppendNumber(out, time.nanoseconds);
}
TimeStamp TakeTime(Decoder &decoder) {
  auto seconds = static_cast<int64_t>(decoder.Number());
  return {.seconds = seconds, .nanoseconds = decoder.Number32()};
}

// 1 and what `append` writes, or 0.
template <typename T, typename Append>
void AppendOptional(std::string &out, const std::optional<T> &value,
                    Append append) {
  AppendNumber(out, value.has_value() ? 1 : 0);
  if (value.has_value()) append(*value);
}
template <typename T, typename Take>
void TakeOptional(Decoder &decoder, std::optional<T> &value, Take take) {
  uint64_t has = decoder.Number();
  if (has > 1) decoder.ok = false;
  if (has == 1) value = take();
}

template <typename T, typename Append>
void AppendList(std::string &out, const std::vector<T> &list, Append append) {
  AppendNumber(out, list.size());
  for (const T &item : list) append(item);
}
template <typename T, typename Take>
void TakeList(Decoder &decoder, std::vector<T> &list, Take take) {
  for (uint64_t count = decoder.Number(); count != 0 && decoder.ok; --count) {
    list.push_back(take());
  }
}

std::string EncodeInfo(const ManifestInfo &info) {
  std::string out;
  AppendText(out, info.written_by);
  AppendList(out, info.file_systems, [&](const FileSystem &file_system) {
    AppendNumber(out, file_system.major);
    AppendNumber(out, file_system.minor);
    AppendNumber(out, file_system.type);
  });
  AppendList(out, info.not_looked_for,
             [&](const std::string &what) { AppendText(out, what); });
  return out;
}

std::optional<ManifestInfo> DecodeInfo(std::string_view bytes) {
  Decoder decoder = {.left = bytes};
  ManifestInfo info;
  info.written_by = decoder.Text();
  TakeList(decoder, info.file_systems, [&] {
    FileSystem file_system;
    file_system.major = decoder.Number32();
    file_system.minor = decoder.Number32();
    file_system.type = decoder.Number();
    return file_system;
  });
  TakeList(decoder, info.not_looked_for,
           [&] { return std::string(decoder.Text()); });
  if (!decoder.ok || !decoder.left.empty()) return std::nullopt;
  return info;
}

std::string EncodeInode(const Inode &inode, uint64_t first_entry,
                        uint64_t entries) {
  std::string out;
  AppendNumber(out, first_entry);
  AppendNumber(out, entries);
  AppendNumber(out, inode.mode);
  AppendNumber(out, inode.owner);
  AppendNumber(out, inode.group);
  AppendText(out, inode.owner_name);
  AppendText(out, inode.group_name);
  AppendNumber(out, inode.size);
  AppendNumber(out, inode.blocks);
  AppendNumber(out, inode.links);
  AppendTime(out, inode.modified);
  AppendTime(out, inode.accessed);
  AppendTime(out, inode.changed);
  AppendOptional(out, inode.born,
                 [&](const TimeStamp &time) { AppendTime(out, time); });
  AppendNumber(out, inode.file_system);
  AppendNumber(out, inode.number);
  AppendNumber(out, inode.major);
  AppendNumber(out, inode.minor);
  AppendOptional(out, inode.flags,
                 [&](uint32_t flags) { AppendNumber(out, flags); });
  AppendOptional(out, inode.extended_flags, [&](const ExtendedFlags &flags) {
    AppendNumber(out, flags.flags);
    AppendNumber(out, flags.extent_size);
    AppendNumber(out, flags.project);
    AppendNumber(out, flags.copy_extent_size);
  });
  AppendList(out, inode.attributes, [&](const Attribute &attribute) {
    AppendText(out, attribute.name);
    AppendText(out, attribute.value);
  });
  AppendText(out, inode.target);
  AppendOptional(out, inode.content,
                 [&](const ObjectId &id) { AppendText(out, id.Hex()); });
  AppendText(out, inode.not_kept);
  AppendOptional(out, inode.data, [&](const std::vector<Stretch> &data) {
    AppendList(out, data, [&](const Stretch &stretch) {
      AppendNumber(out, stretch.offset);
      AppendNumber(out, stretch.size);
    });
  });
  AppendNumber(out, inode.shares);
  return out;
}

// Whether `data` ascends without touching itself and ends within the file.
bool IsMap(const std::vector<Stretch> &data, uint64_t size) {
  uint64_t end = 0;
  bool first = true;
  for (const Stretch &stretch : data) {
    if (stretch.size == 0 || stretch.offset > size ||
        stretch.size > size - stretch.offset ||
        (!first && stretch.offset <= end)) {
      return false;
    }
    end = stretch.offset + stretch.size;
    first = false;
  }
  return true;
}

// Whether everything in it fits its type.
bool IsSound(const Inode &inode, const ManifestInfo &info) {
  bool is_file = S_ISREG(inode.mode);
  constexpr uint32_t kNanoseconds = 1'000'000'000;
  auto is_time = [](const TimeStamp &time) {
    return time.nanoseconds < kNanoseconds;
  };
  return (is_file || S_ISDIR(inode.mode) || S_ISLNK(inode.mode) ||
          S_ISCHR(inode.mode) || S_ISBLK(inode.mode) || S_ISFIFO(inode.mode) ||
          S_ISSOCK(inode.mode)) &&
         is_time(inode.modified) && is_time(inode.accessed) &&
         is_time(inode.changed) && is_time(inode.born.value_or(TimeStamp())) &&
         inode.file_system < info.file_systems.size() &&
         absl::c_is_sorted(
             inode.attributes,
             [](const Attribute &a, const Attribute &b) {
               return a.name < b.name;
             }) &&
         S_ISLNK(inode.mode) == !inode.target.empty() &&
         (is_file ? inode.content.has_value() == inode.not_kept.empty()
                  : !inode.content.has_value() && inode.not_kept.empty()) &&
         (!inode.data.has_value() ||
          (is_file && IsMap(*inode.data, inode.size)));
}

std::optional<Manifest::Found> DecodeInode(std::string_view bytes) {
  Decoder decoder = {.left = bytes};
  Manifest::Found found;
  found.first_entry = decoder.Number();
  found.entries = decoder.Number();
  Inode &inode = found.inode;
  inode.mode = decoder.Number32();
  inode.owner = decoder.Number32();
  inode.group = decoder.Number32();
  inode.owner_name = decoder.Text();
  inode.group_name = decoder.Text();
  inode.size = decoder.Number();
  inode.blocks = decoder.Number();
  inode.links = decoder.Number();
  inode.modified = TakeTime(decoder);
  inode.accessed = TakeTime(decoder);
  inode.changed = TakeTime(decoder);
  TakeOptional(decoder, inode.born, [&] { return TakeTime(decoder); });
  inode.file_system = decoder.Number();
  inode.number = decoder.Number();
  inode.major = decoder.Number32();
  inode.minor = decoder.Number32();
  TakeOptional(decoder, inode.flags, [&] { return decoder.Number32(); });
  TakeOptional(decoder, inode.extended_flags, [&] {
    ExtendedFlags flags;
    flags.flags = decoder.Number32();
    flags.extent_size = decoder.Number32();
    flags.project = decoder.Number32();
    flags.copy_extent_size = decoder.Number32();
    return flags;
  });
  TakeList(decoder, inode.attributes, [&] {
    Attribute attribute;
    attribute.name = decoder.Text();
    attribute.value = decoder.Text();
    return attribute;
  });
  inode.target = decoder.Text();
  TakeOptional(decoder, inode.content, [&] {
    std::optional<ObjectId> id = ObjectId::FromHex(decoder.Text());
    if (!id.has_value()) decoder.ok = false;
    return id.value_or(ObjectId());
  });
  inode.not_kept = decoder.Text();
  TakeOptional(decoder, inode.data, [&] {
    std::vector<Stretch> data;
    TakeList(decoder, data, [&] {
      Stretch stretch;
      stretch.offset = decoder.Number();
      stretch.size = decoder.Number();
      return stretch;
    });
    return data;
  });
  inode.shares = decoder.Number();
  if (!decoder.ok || !decoder.left.empty()) return std::nullopt;
  return found;
}

// The checks of a whole tree, node by node.
class TreeCheck {
 public:
  TreeCheck(const ManifestInfo &info, uint64_t inodes)
      : info_(info), names_(static_cast<size_t>(inodes)) {
    if (!names_.empty()) names_.front() = 1;
  }

  absl::Status Add(uint64_t number, const Inode &inode) {
    if (!IsSound(inode, info_)) return Wrong(number, "it contradicts itself");
    if (number == Manifest::kRoot && !S_ISDIR(inode.mode)) {
      return Wrong(number, "the root is no directory");
    }
    is_directory_.push_back(S_ISDIR(inode.mode));
    links_.push_back(inode.links);
    return absl::OkStatus();
  }
  // Those of one directory in their order.
  absl::Status AddEntry(uint64_t directory, const Entry &entry,
                        const std::string &before) {
    if (!IsName(entry.name) || entry.name <= before) {
      return Wrong(directory, "a name in it is wrong or not in its place");
    }
    if (entry.inode <= Manifest::kRoot || entry.inode > names_.size()) {
      return Wrong(directory, "a name in it is of nothing");
    }
    ++names_[static_cast<size_t>(entry.inode - 1)];
    edges_.push_back({.directory = directory, .inode = entry.inode});
    return absl::OkStatus();
  }
  absl::Status Finish() const {
    if (names_.empty()) return Damaged("it has no root");
    for (size_t i = 0; i < names_.size(); ++i) {
      if (names_[i] == 0) return Wrong(i + 1, "it has no name");
      if (names_[i] > (is_directory_[i] ? 1 : links_[i])) {
        return Wrong(i + 1, "it has more names than links");
      }
    }
    // With one name each, and that in a directory before it, every directory
    // is below the root.
    for (const Edge &edge : edges_) {
      if (is_directory_[static_cast<size_t>(edge.inode - 1)] &&
          edge.inode <= edge.directory) {
        return Wrong(edge.inode, "it comes before the directory it is in");
      }
    }
    return absl::OkStatus();
  }

 private:
  struct Edge {
    uint64_t directory;
    uint64_t inode;
  };
  static absl::Status Wrong(uint64_t inode, std::string_view what) {
    return Damaged(absl::StrCat("inode ", inode, ": ", what));
  }

  const ManifestInfo &info_;
  std::vector<uint64_t> names_;
  std::vector<bool> is_directory_;
  std::vector<uint64_t> links_;
  std::vector<Edge> edges_;
};

absl::Status CheckTree(const Tree &tree) {
  TreeCheck check(tree.info, tree.nodes.size());
  uint64_t number = 0;
  for (const Tree::Node &node : tree.nodes) {
    ++number;
    RETURN_IF_ERROR(check.Add(number, node.inode));
    if (!node.entries.empty() && !S_ISDIR(node.inode.mode)) {
      return Damaged("what is no directory has entries");
    }
    std::string before;
    for (const Entry &entry : node.entries) {
      RETURN_IF_ERROR(check.AddEntry(number, entry, before));
      before = entry.name;
    }
  }
  return check.Finish();
}

std::string TextOf(std::span<const uint8_t> bytes) {
  return {bytes.begin(), bytes.end()};
}

}  // namespace

absl::StatusOr<std::string> EncodeManifest(const Tree &tree) {
  if (absl::Status status = CheckTree(tree); !status.ok()) {
    return absl::InvalidArgumentError(status.message());
  }
  std::string info = EncodeInfo(tree.info);
  std::string inode_ends;
  std::string inodes;
  std::string entries;
  std::string names;
  for (const Tree::Node &node : tree.nodes) {
    inodes +=
        EncodeInode(node.inode, entries.size() / kEntry, node.entries.size());
    AppendNumber(inode_ends, inodes.size());
    for (const Entry &entry : node.entries) {
      names += entry.name;
      AppendNumber(entries, names.size());
      AppendNumber(entries, entry.inode);
    }
  }
  std::string out(kMagic);
  AppendNumber(out, info.size());
  AppendNumber(out, inodes.size());
  AppendNumber(out, names.size());
  AppendNumber(out, tree.nodes.size());
  AppendNumber(out, entries.size() / kEntry);
  absl::StrAppend(&out, info, inode_ends, inodes, entries, names);
  Blake3 hash;
  hash.Update(bedrock::BlobOf(out));
  out += TextOf(hash.Digest());
  return out;
}

absl::StatusOr<std::string> Manifest::Read(uint64_t offset,
                                           uint64_t size) const {
  // Before the memory is taken: the size may be any number.
  RETURN_IF_ERROR(CheckRange(bytes_->size(), offset, size));
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  RETURN_IF_ERROR(bytes_->ReadAt(offset, bytes));
  return TextOf(bytes);
}

absl::StatusOr<std::unique_ptr<Manifest>> Manifest::Open(
    std::shared_ptr<const Bytes> bytes) {
  auto manifest = std::unique_ptr<Manifest>(new Manifest(std::move(bytes)));
  if (manifest->bytes_->size() < kMagic.size() + kHeader) {
    return absl::InvalidArgumentError("This is no manifest");
  }
  ASSIGN_OR_RETURN(std::string header,
                   manifest->Read(0, kMagic.size() + kHeader));
  Decoder decoder = {.left = header};
  if (decoder.Bytes(kMagic.size()) != kMagic) {
    return absl::InvalidArgumentError("This is no manifest");
  }
  uint64_t info_size = decoder.Number();
  manifest->inodes_size_ = decoder.Number();
  manifest->names_size_ = decoder.Number();
  manifest->inodes_ = decoder.Number();
  manifest->entries_ = decoder.Number();

  // Each part has to fit into what the parts before it leave.
  uint64_t left = manifest->bytes_->size() - header.size();
  uint64_t offset = header.size();
  auto take = [&](uint64_t count, uint64_t each, uint64_t &begin) {
    if (count > left / each) return false;
    begin = offset;
    offset += count * each;
    left -= count * each;
    return true;
  };
  uint64_t info_at = 0;
  if (!take(info_size, 1, info_at) ||
      !take(manifest->inodes_, kNumber, manifest->inode_ends_at_) ||
      !take(manifest->inodes_size_, 1, manifest->inodes_at_) ||
      !take(manifest->entries_, kEntry, manifest->entries_at_) ||
      !take(manifest->names_size_, 1, manifest->names_at_) ||
      !take(kHash, 1, manifest->hash_at_) || left != 0) {
    return Damaged("its parts do not make up its size");
  }
  ASSIGN_OR_RETURN(std::string info, manifest->Read(info_at, info_size));
  std::optional<ManifestInfo> decoded = DecodeInfo(info);
  if (!decoded.has_value()) return Damaged("its beginning");
  manifest->info_ = *std::move(decoded);
  return manifest;
}

absl::StatusOr<std::string> Manifest::ReadPart(uint64_t ends, uint64_t step,
                                               uint64_t index, uint64_t parts,
                                               uint64_t parts_size) const {
  uint64_t begin = 0;
  uint64_t end = 0;
  if (index == 0) {
    ASSIGN_OR_RETURN(std::string bytes, Read(ends, kNumber));
    end = Decoder{.left = bytes}.Number();
  } else {
    ASSIGN_OR_RETURN(std::string bytes,
                     Read(ends + (index - 1) * step, step + kNumber));
    begin = Decoder{.left = bytes}.Number();
    end = Decoder{.left =
                      std::string_view(bytes).substr(static_cast<size_t>(step))}
              .Number();
  }
  if (begin > end || end > parts_size) return Damaged("the end of a part");
  return Read(parts + begin, end - begin);
}

absl::StatusOr<Manifest::Found> Manifest::Get(uint64_t inode) const {
  if (inode < kRoot || inode > inodes_) {
    return absl::NotFoundError(absl::StrCat("There is no inode ", inode));
  }
  ASSIGN_OR_RETURN(
      std::string bytes,
      ReadPart(inode_ends_at_, kNumber, inode - 1, inodes_at_, inodes_size_));
  std::optional<Found> found = DecodeInode(bytes);
  if (!found.has_value() || !IsSound(found->inode, info_) ||
      found->first_entry > entries_ ||
      found->entries > entries_ - found->first_entry ||
      (found->entries != 0 && !S_ISDIR(found->inode.mode))) {
    return Damaged(absl::StrCat("inode ", inode));
  }
  return *std::move(found);
}

absl::StatusOr<Entry> Manifest::GetEntry(const Found &directory,
                                         uint64_t index) const {
  if (index >= directory.entries) {
    return absl::OutOfRangeError("The directory has no such entry");
  }
  uint64_t at = directory.first_entry + index;
  Entry entry;
  ASSIGN_OR_RETURN(entry.name,
                   ReadPart(entries_at_, kEntry, at, names_at_, names_size_));
  ASSIGN_OR_RETURN(std::string inode,
                   Read(entries_at_ + at * kEntry + kNumber, kNumber));
  entry.inode = Decoder{.left = inode}.Number();
  if (!IsName(entry.name) || entry.inode <= kRoot || entry.inode > inodes_) {
    return Damaged("an entry of a directory");
  }
  return entry;
}

absl::StatusOr<std::optional<uint64_t>> Manifest::Find(
    const Found &directory, std::string_view name) const {
  uint64_t first = 0;
  uint64_t last = directory.entries;
  while (first < last) {
    uint64_t middle = first + (last - first) / 2;
    ASSIGN_OR_RETURN(Entry entry, GetEntry(directory, middle));
    if (entry.name == name) return entry.inode;
    if (entry.name < name) {
      first = middle + 1;
    } else {
      last = middle;
    }
  }
  return std::nullopt;
}

absl::Status Manifest::CheckWhole() const {
  Blake3 hash;
  std::vector<uint8_t> block(kBlock);
  for (uint64_t offset = 0; offset < hash_at_;) {
    std::span<uint8_t> data = std::span(block).first(static_cast<size_t>(
        std::min<uint64_t>(block.size(), hash_at_ - offset)));
    RETURN_IF_ERROR(bytes_->ReadAt(offset, data));
    hash.Update(data);
    offset += data.size();
  }
  ASSIGN_OR_RETURN(std::string recorded, Read(hash_at_, kHash));
  if (recorded != TextOf(hash.Digest())) return Damaged("its hash is wrong");

  TreeCheck check(info_, inodes_);
  uint64_t next_entry = 0;
  for (uint64_t number = kRoot; number <= inodes_; ++number) {
    ASSIGN_OR_RETURN(Found found, Get(number));
    RETURN_IF_ERROR(check.Add(number, found.inode));
    if (found.first_entry != next_entry) return Damaged("entries of nothing");
    next_entry += found.entries;
    std::string before;
    for (uint64_t i = 0; i < found.entries; ++i) {
      ASSIGN_OR_RETURN(Entry entry, GetEntry(found, i));
      RETURN_IF_ERROR(check.AddEntry(number, entry, before));
      before = std::move(entry.name);
    }
  }
  if (next_entry != entries_) return Damaged("entries of nothing");
  return check.Finish();
}

}  // namespace refold

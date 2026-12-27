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
#include "absl/container/flat_hash_set.h"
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
constexpr uint64_t kEntry = 3 * kNumber;
constexpr uint64_t kHash = 32;
constexpr size_t kBlock = size_t{1} << 20;
// No file system has longer names.
constexpr uint64_t kLongestName = 4096;
// Of an inode and of the info. An inode is large only by its map of holes: this
// is one of 16 million. A damaged size must not take all of the memory.
constexpr uint64_t kLargestRecord = uint64_t{1} << 28;
constexpr uint32_t kModeBits = S_IFMT | 07777;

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
    AppendText(out, file_system.name);
    AppendText(out, file_system.options);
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
    file_system.name = decoder.Text();
    file_system.options = decoder.Text();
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
  AppendText(out, inode.verity);
  return out;
}

// Whether it ascends, leaves a hole somewhere, and ends within the file.
bool IsMap(const std::vector<Stretch> &data, uint64_t size) {
  uint64_t end = 0;
  bool has_hole = false;
  for (const Stretch &stretch : data) {
    if (stretch.size == 0 || stretch.offset > size ||
        stretch.size > size - stretch.offset || stretch.offset < end ||
        (stretch.offset == end && end != 0)) {
      return false;
    }
    has_hole = has_hole || stretch.offset != end;
    end = stretch.offset + stretch.size;
  }
  return has_hole || end != size;
}

bool AreAttributes(const std::vector<Attribute> &attributes) {
  std::string_view before;
  for (const Attribute &attribute : attributes) {
    if (attribute.name <= before ||
        attribute.name.find('\0') != std::string::npos) {
      return false;
    }
    before = attribute.name;
  }
  return true;
}

// Whether it is what a file system can have, written in the one way.
bool IsSound(const Inode &inode, const ManifestInfo &info) {
  bool is_file = S_ISREG(inode.mode);
  bool is_device = S_ISCHR(inode.mode) || S_ISBLK(inode.mode);
  constexpr uint32_t kNanoseconds = 1'000'000'000;
  auto is_time = [](const TimeStamp &time) {
    return time.nanoseconds < kNanoseconds;
  };
  if ((inode.mode & ~kModeBits) != 0 ||
      !(is_file || is_device || S_ISDIR(inode.mode) || S_ISLNK(inode.mode) ||
        S_ISFIFO(inode.mode) || S_ISSOCK(inode.mode)) ||
      !is_time(inode.modified) || !is_time(inode.accessed) ||
      !is_time(inode.changed) || !is_time(inode.born.value_or(TimeStamp())) ||
      inode.file_system >= info.file_systems.size() ||
      !AreAttributes(inode.attributes) ||
      S_ISLNK(inode.mode) != !inode.target.empty() ||
      inode.target.find('\0') != std::string::npos ||
      (!is_device && (inode.major != 0 || inode.minor != 0)) ||
      is_file != inode.content.has_value()) {
    return false;
  }
  if (!is_file) {
    return inode.not_kept.empty() && !inode.data.has_value() &&
           inode.shares == 0 && inode.verity.empty();
  }
  return !inode.data.has_value() || IsMap(*inode.data, inode.size);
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
  inode.verity = decoder.Text();
  if (!decoder.ok || !decoder.left.empty()) return std::nullopt;
  return found;
}

// The checks of a whole tree, for which each inode and then its entries are
// given in their order.
class TreeCheck {
 public:
  TreeCheck(const ManifestInfo &info, uint64_t inodes)
      : info_(info), inodes_(inodes) {}

  absl::Status Add(const Inode &inode) {
    RETURN_IF_ERROR(CheckPlaces());
    ++number_;
    if (!IsSound(inode, info_)) return Wrong("it contradicts itself");
    if (number_ == Manifest::kRoot && !S_ISDIR(inode.mode)) {
      return Wrong("the root is no directory");
    }
    if (number_ > named_) return Wrong("it has no name before it");
    if (S_ISDIR(inode.mode) && named_again_.contains(number_)) {
      return Wrong("it is a directory with two names");
    }
    is_directory_.push_back(S_ISDIR(inode.mode));
    if (inode.file_system > file_systems_) {
      return Wrong("its file system is not the next one");
    }
    if (inode.file_system == file_systems_) ++file_systems_;
    if (inode.shares > sharing_.size() + 1) {
      return Wrong("its group of shared extents is not the next one");
    }
    if (inode.shares == sharing_.size() + 1) sharing_.push_back(0);
    if (inode.shares != 0) ++sharing_[static_cast<size_t>(inode.shares - 1)];
    before_.clear();
    return absl::OkStatus();
  }
  // Of the inode before.
  absl::Status AddEntry(const Entry &entry) {
    if (!is_directory_.back()) {
      return Wrong("it has entries and is no directory");
    }
    if (!IsName(entry.name) || entry.name <= before_) {
      return Wrong("a name in it is wrong or not in its place");
    }
    before_ = entry.name;
    places_.push_back(entry.place);
    if (entry.inode <= Manifest::kRoot || entry.inode > inodes_ ||
        entry.inode > named_ + 1) {
      return Wrong("a name in it is not of the next inode, nor one before it");
    }
    if (entry.inode == named_ + 1) {
      ++named_;
      return absl::OkStatus();
    }
    // With one name each, given by one before it, every directory is below the
    // root.
    named_again_.insert(entry.inode);
    if (entry.inode <= number_ &&
        is_directory_[static_cast<size_t>(entry.inode - 1)]) {
      return Wrong("a directory in it has another name");
    }
    return absl::OkStatus();
  }
  absl::Status Finish() {
    RETURN_IF_ERROR(CheckPlaces());
    if (number_ == 0) return Damaged("it has no root");
    if (file_systems_ != info_.file_systems.size()) {
      return Damaged("a file system has no inodes");
    }
    if (absl::c_linear_search(sharing_, 1)) {
      return Damaged("a file shares extents with none");
    }
    return absl::OkStatus();
  }

 private:
  // Of the entries of the inode before: from 0 on, each once.
  absl::Status CheckPlaces() {
    absl::c_sort(places_);
    uint64_t next = 0;
    for (uint64_t place : places_) {
      if (place != next++) return Wrong("its entries have no order");
    }
    places_.clear();
    return absl::OkStatus();
  }
  absl::Status Wrong(std::string_view what) const {
    return Damaged(absl::StrCat("inode ", number_, ": ", what));
  }

  const ManifestInfo &info_;
  uint64_t inodes_;
  // The inode that was added last.
  uint64_t number_ = 0;
  // How many have a name. They are named in their order.
  uint64_t named_ = Manifest::kRoot;
  absl::flat_hash_set<uint64_t> named_again_;
  std::vector<bool> is_directory_;
  std::string before_;
  std::vector<uint64_t> places_;
  uint64_t file_systems_ = 0;
  // How many files are in each group.
  std::vector<uint64_t> sharing_;
};

absl::Status CheckTree(const Tree &tree) {
  TreeCheck check(tree.info, tree.nodes.size());
  for (const Tree::Node &node : tree.nodes) {
    RETURN_IF_ERROR(check.Add(node.inode));
    for (const Entry &entry : node.entries) {
      RETURN_IF_ERROR(check.AddEntry(entry));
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
  if (info.size() > kLargestRecord) {
    return absl::InvalidArgumentError("The info is too large for a manifest");
  }
  std::string inode_ends;
  std::string inodes;
  std::string entries;
  std::string names;
  for (const Tree::Node &node : tree.nodes) {
    std::string inode =
        EncodeInode(node.inode, entries.size() / kEntry, node.entries.size());
    if (inode.size() > kLargestRecord) {
      return absl::InvalidArgumentError("An inode is too large for a manifest");
    }
    inodes += inode;
    AppendNumber(inode_ends, inodes.size());
    for (const Entry &entry : node.entries) {
      names += entry.name;
      AppendNumber(entries, names.size());
      AppendNumber(entries, entry.inode);
      AppendNumber(entries, entry.place);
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
    return Damaged("its first bytes are not those of one");
  }
  ASSIGN_OR_RETURN(std::string header,
                   manifest->Read(0, kMagic.size() + kHeader));
  Decoder decoder = {.left = header};
  if (decoder.Bytes(kMagic.size()) != kMagic) {
    return Damaged("its first bytes are not those of one");
  }
  uint64_t info_size = decoder.Number();
  Parts &inodes = manifest->inode_parts_;
  Parts &names = manifest->name_parts_;
  inodes.step = kNumber;
  inodes.size = decoder.Number();
  inodes.largest = kLargestRecord;
  names.step = kEntry;
  names.size = decoder.Number();
  names.largest = kLongestName;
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
  if (info_size > kLargestRecord || !take(info_size, 1, info_at) ||
      !take(manifest->inodes_, kNumber, inodes.ends) ||
      !take(inodes.size, 1, inodes.begin) ||
      !take(manifest->entries_, kEntry, manifest->entries_at_) ||
      !take(names.size, 1, names.begin) ||
      !take(kHash, 1, manifest->hash_at_) || left != 0) {
    return Damaged("its parts do not make up its size");
  }
  names.ends = manifest->entries_at_;
  ASSIGN_OR_RETURN(std::string info, manifest->Read(info_at, info_size));
  std::optional<ManifestInfo> decoded = DecodeInfo(info);
  if (!decoded.has_value()) return Damaged("its beginning");
  manifest->info_ = *std::move(decoded);
  return manifest;
}

absl::StatusOr<Stretch> Manifest::FindPart(const Parts &parts,
                                           uint64_t index) const {
  uint64_t begin = 0;
  uint64_t end = 0;
  if (index == 0) {
    ASSIGN_OR_RETURN(std::string bytes, Read(parts.ends, kNumber));
    end = Decoder{.left = bytes}.Number();
  } else {
    ASSIGN_OR_RETURN(
        std::string bytes,
        Read(parts.ends + (index - 1) * parts.step, parts.step + kNumber));
    begin = Decoder{.left = bytes}.Number();
    end = Decoder{.left = std::string_view(bytes).substr(
                      static_cast<size_t>(parts.step))}
              .Number();
  }
  if (begin > end || end > parts.size || end - begin > parts.largest) {
    return Damaged("the end of a part");
  }
  return Stretch{.offset = begin, .size = end - begin};
}

absl::StatusOr<std::string> Manifest::ReadPart(const Parts &parts,
                                               uint64_t index) const {
  ASSIGN_OR_RETURN(Stretch part, FindPart(parts, index));
  return Read(parts.begin + part.offset, part.size);
}

absl::StatusOr<Manifest::Found> Manifest::Get(uint64_t inode) const {
  if (inode < kRoot || inode > inodes_) {
    return absl::NotFoundError(absl::StrCat("There is no inode ", inode));
  }
  ASSIGN_OR_RETURN(std::string bytes, ReadPart(inode_parts_, inode - 1));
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
  ASSIGN_OR_RETURN(entry.name, ReadPart(name_parts_, at));
  ASSIGN_OR_RETURN(std::string numbers,
                   Read(entries_at_ + at * kEntry + kNumber, 2 * kNumber));
  Decoder decoder = {.left = numbers};
  entry.inode = decoder.Number();
  entry.place = decoder.Number();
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

  // No part may have an end that belongs to nothing.
  auto is_used_up = [&](const Parts &parts,
                        uint64_t count) -> absl::StatusOr<bool> {
    if (count == 0) return parts.size == 0;
    ASSIGN_OR_RETURN(Stretch last, FindPart(parts, count - 1));
    return last.offset + last.size == parts.size;
  };
  ASSIGN_OR_RETURN(bool inodes_used, is_used_up(inode_parts_, inodes_));
  ASSIGN_OR_RETURN(bool names_used, is_used_up(name_parts_, entries_));
  if (!inodes_used || !names_used) return Damaged("bytes of nothing");

  TreeCheck check(info_, inodes_);
  uint64_t next_entry = 0;
  for (uint64_t number = kRoot; number <= inodes_; ++number) {
    ASSIGN_OR_RETURN(Found found, Get(number));
    RETURN_IF_ERROR(check.Add(found.inode));
    if (found.first_entry != next_entry) return Damaged("entries of nothing");
    next_entry += found.entries;
    for (uint64_t i = 0; i < found.entries; ++i) {
      ASSIGN_OR_RETURN(Entry entry, GetEntry(found, i));
      RETURN_IF_ERROR(check.AddEntry(entry));
    }
  }
  if (next_entry != entries_) return Damaged("entries of nothing");
  return check.Finish();
}

}  // namespace refold

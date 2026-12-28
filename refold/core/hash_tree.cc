// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/hash_tree.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "blake3.h"
#include "blake3_impl.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/recipe.h"
#include "refold/hash.h"

namespace refold {
namespace {

// The number is the version of this form.
constexpr std::string_view kMagic = "refold hashes 1\n";
constexpr size_t kHashBytes = sizeof(NodeHash);
constexpr uint64_t kHeaderBytes = kMagic.size() + kHashBytes + sizeof(uint64_t);

enum class Node : uint8_t { kRoot, kInner };

NodeHash HashOfTwo(const NodeHash &left, const NodeHash &right, Node node) {
  std::array<uint8_t, BLAKE3_BLOCK_LEN> block;
  static_assert(sizeof(block) == 2 * kHashBytes);
  absl::c_copy(right, absl::c_copy(left, block.begin()));
  std::array<uint32_t, 8> words;
  absl::c_copy(IV, words.begin());
  blake3_compress_in_place(
      words.data(), block.data(), BLAKE3_BLOCK_LEN, /*counter=*/0,
      static_cast<uint8_t>(node == Node::kRoot ? PARENT | ROOT : PARENT));
  NodeHash hash;
  store_cv_words(hash.data(), words.data());
  return hash;
}

// The nodes above these, of which there are 2 at least. One that is left over
// is a node of the next level as it is: BLAKE3 has the same tree, where the
// left side of each node is the largest whole one.
std::vector<NodeHash> LevelAbove(std::span<const NodeHash> level) {
  Node node = level.size() == 2 ? Node::kRoot : Node::kInner;
  std::vector<NodeHash> above;
  above.reserve(level.size() / 2 + 1);
  for (; level.size() >= 2; level = level.subspan(2)) {
    above.push_back(HashOfTwo(level[0], level[1], node));
  }
  if (!level.empty()) above.push_back(level[0]);
  return above;
}

// Of a last chunk that is not whole. As the reference has it: in blocks, of
// which the last one is filled up with zeros.
NodeHash HashOfShortChunk(uint64_t number, std::span<const uint8_t> data) {
  std::array<uint32_t, 8> words;
  absl::c_copy(IV, words.begin());
  uint8_t start = CHUNK_START;
  while (!data.empty()) {
    std::span<const uint8_t> now =
        data.first(std::min<size_t>(data.size(), BLAKE3_BLOCK_LEN));
    data = data.subspan(now.size());
    std::array<uint8_t, BLAKE3_BLOCK_LEN> block{};
    absl::c_copy(now, block.begin());
    uint8_t end = data.empty() ? CHUNK_END : 0;
    blake3_compress_in_place(words.data(), block.data(),
                             static_cast<uint8_t>(now.size()), number,
                             static_cast<uint8_t>(start | end));
    start = 0;
  }
  NodeHash hash;
  store_cv_words(hash.data(), words.data());
  return hash;
}

// Hashes `inputs`, each of `blocks` blocks, as many at once as the machine can.
void HashMany(std::span<const uint8_t *const> inputs, size_t blocks,
              uint64_t counter, bool counts, uint8_t flags, uint8_t start,
              uint8_t end, std::span<NodeHash> out) {
  if (inputs.empty()) return;
  blake3_hash_many(inputs.data(), inputs.size(), blocks, std::data(IV), counter,
                   counts, flags, start, end, out.front().data());
}

// Of a part that is not the only one. It depends on where the part is.
NodeHash HashOfPart(uint64_t part, std::span<const uint8_t> data) {
  constexpr size_t kChunks = kPartBytes / BLAKE3_CHUNK_LEN;
  uint64_t first = part * kChunks;
  std::array<const uint8_t *, kChunks> inputs;
  std::array<NodeHash, kChunks> hashes;
  size_t count = 0;
  for (; data.size() >= BLAKE3_CHUNK_LEN;
       data = data.subspan(BLAKE3_CHUNK_LEN)) {
    inputs[count++] = data.data();
  }
  HashMany(std::span(inputs).first(count), BLAKE3_CHUNK_LEN / BLAKE3_BLOCK_LEN,
           first, /*counts=*/true, /*flags=*/0, CHUNK_START, CHUNK_END, hashes);
  if (!data.empty()) {
    hashes[count] = HashOfShortChunk(first + count, data);
    ++count;
  }
  // The same tree as that of the parts.
  while (count > 1) {
    std::array<NodeHash, kChunks> above;
    size_t pairs = count / 2;
    for (size_t i = 0; i < pairs; ++i) inputs[i] = hashes[2 * i].data();
    HashMany(std::span(inputs).first(pairs), /*blocks=*/1, /*counter=*/0,
             /*counts=*/false, PARENT, /*start=*/0, /*end=*/0, above);
    if (count % 2 == 1) above[pairs] = hashes[count - 1];
    hashes = above;
    count = pairs + count % 2;
  }
  return hashes[0];
}

ObjectId HashOfAll(std::span<const uint8_t> data) {
  Blake3 hash;
  hash.Update(data);
  return {.hash = hash.Digest()};
}

std::string HeaderOf(const ObjectId &id, uint64_t size) {
  std::string header(kMagic);
  AppendId(header, id);
  AppendNumber(header, size);
  return header;
}

}  // namespace

uint64_t PartsOf(uint64_t size) {
  return size == 0 ? 1 : (size - 1) / kPartBytes + 1;
}

bool HasTree(uint64_t size) { return PartsOf(size) > 1; }

uint64_t TreeBytes(uint64_t size) {
  if (!HasTree(size)) return 0;
  uint64_t hashes = 0;
  for (uint64_t nodes = PartsOf(size); nodes > 1;
       nodes = nodes / 2 + nodes % 2) {
    hashes += nodes;
  }
  return kHeaderBytes + hashes * kHashBytes;
}

void TreeHasher::Update(std::span<const uint8_t> data) {
  size_ += data.size();
  while (!data.empty()) {
    if (last_.size() == kPartBytes) {
      parts_.push_back(HashOfPart(parts_.size(), last_));
      last_.clear();
    }
    // Without a copy where that can be done.
    if (last_.empty() && data.size() > kPartBytes) {
      parts_.push_back(HashOfPart(parts_.size(), data.first(kPartBytes)));
      data = data.subspan(kPartBytes);
      continue;
    }
    std::span<const uint8_t> more =
        data.first(std::min(data.size(), kPartBytes - last_.size()));
    last_.insert(last_.end(), more.begin(), more.end());
    data = data.subspan(more.size());
  }
}

TreeHasher::Tree TreeHasher::Finish() const {
  if (parts_.empty()) return {.id = HashOfAll(last_), .kept = ""};
  std::vector<NodeHash> level = parts_;
  level.push_back(HashOfPart(parts_.size(), last_));
  std::string hashes;
  while (level.size() > 1) {
    for (const NodeHash &hash : level) AppendId(hashes, {.hash = hash});
    level = LevelAbove(level);
  }
  ObjectId id = {.hash = level[0]};
  return {.id = id, .kept = HeaderOf(id, size_) + hashes};
}

absl::StatusOr<PartChecker> PartChecker::Create(
    const ObjectId &id, uint64_t size, std::unique_ptr<const Bytes> tree) {
  if (!HasTree(size)) return PartChecker(id, size, nullptr);
  std::string expected = HeaderOf(id, size);
  std::vector<uint8_t> header(expected.size());
  if (tree->size() == TreeBytes(size)) {
    RETURN_IF_ERROR(tree->ReadAt(0, header));
  }
  if (std::string(header.begin(), header.end()) != expected) {
    return absl::DataLossError(
        absl::StrCat("The hashes kept for object ", id.Hex(),
                     " are not those of one of ", size, " bytes"));
  }
  return PartChecker(id, size, std::move(tree));
}

absl::StatusOr<NodeHash> PartChecker::HashOf(uint64_t part) const {
  struct Level {
    uint64_t offset = 0;
    uint64_t nodes = 0;
  };
  std::vector<Level> levels;
  uint64_t offset = kHeaderBytes;
  for (uint64_t nodes = PartsOf(size_); nodes > 1;
       nodes = nodes / 2 + nodes % 2) {
    levels.push_back({.offset = offset, .nodes = nodes});
    offset += nodes * kHashBytes;
  }
  NodeHash proven = id_.hash;
  Node above = Node::kRoot;
  for (size_t i = levels.size(); i-- > 0;) {
    uint64_t node = part >> i;
    uint64_t left = node - node % 2;
    // One that was left over has the hash of the node above it.
    if (left + 1 == levels[i].nodes) continue;
    std::array<uint8_t, 2 * kHashBytes> bytes;
    RETURN_IF_ERROR(tree_->ReadAt(levels[i].offset + left * kHashBytes, bytes));
    std::array<NodeHash, 2> two;
    absl::c_copy(std::span(bytes).first<kHashBytes>(), two[0].begin());
    absl::c_copy(std::span(bytes).last<kHashBytes>(), two[1].begin());
    if (HashOfTwo(two[0], two[1], above) != proven) {
      return absl::FailedPreconditionError(absl::StrCat(
          "The hashes kept for object ", id_.Hex(), " are damaged"));
    }
    proven = two[node % 2];
    above = Node::kInner;
  }
  return proven;
}

absl::Status PartChecker::Check(uint64_t part,
                                std::span<const uint8_t> data) const {
  uint64_t parts = PartsOf(size_);
  bool is_whole =
      part < parts &&
      data.size() == std::min<uint64_t>(kPartBytes, size_ - part * kPartBytes);
  if (is_whole) {
    ASSIGN_OR_RETURN(NodeHash expected, HashOf(part));
    NodeHash found = parts == 1 ? HashOfAll(data).hash : HashOfPart(part, data);
    if (found == expected) return absl::OkStatus();
  }
  return absl::DataLossError(absl::StrCat("Part ", part, " of object ",
                                          id_.Hex(), " has other bytes"));
}

}  // namespace refold

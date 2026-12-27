// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/type_names.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace refold {
namespace {

// An entry of the dump.
struct Entry {
  size_t depth = 0;
  std::string_view tag;
  std::string_view name = {};
  std::string_view file = {};
  uint64_t line = 0;
  std::optional<uint64_t> size = {};
  bool is_declaration = false;
  bool is_c = false;
  // The entry of the type that it has, or points to. 0 for none.
  uint64_t type = 0;
  // The entry that it is in. 0 for none.
  uint64_t within = 0;
  // The types of its template's arguments, or of a function type's parameters.
  std::vector<uint64_t> arguments = {};
  // As IsHidden found it.
  std::optional<bool> is_hidden = {};
};

bool IsType(std::string_view tag) {
  return tag == "class_type" || tag == "structure_type" ||
         tag == "union_type" || tag == "enumeration_type";
}

// The text between the outermost quotes of `("text")`.
std::string_view Quoted(std::string_view value) {
  size_t first = value.find('"');
  size_t last = value.rfind('"');
  if (first == last) return {};
  return value.substr(first + 1, last - first - 1);
}

// Of `(0x1f)`, `(31)` or `(0x1f "name")`.
uint64_t Number(std::string_view value) {
  uint64_t number = 0;
  absl::ConsumePrefix(&value, "(");
  value = value.substr(0, value.find_first_of(" )"));
  if (absl::StartsWith(value, "0x")) {
    return absl::SimpleHexAtoi(value, &number) ? number : 0;
  }
  return absl::SimpleAtoi(value, &number) ? number : 0;
}

// Without what stands for the directory of the build, and for the output
// directory of one configuration.
std::string_view PathInBuild(std::string_view path) {
  absl::ConsumePrefix(&path, "/proc/self/cwd/");
  absl::ConsumePrefix(&path, "./");
  if (absl::StartsWith(path, "bazel-out/")) {
    size_t bin = path.find("/bin/");
    if (bin != std::string_view::npos) path.remove_prefix(bin + 5);
  }
  return path;
}

class Reader {
 public:
  void Read(std::string_view line) {
    if (absl::StartsWith(line, "0x")) {
      open_ = nullptr;
      size_t colon = line.find(':');
      uint64_t offset = 0;
      if (colon == std::string_view::npos ||
          !absl::SimpleHexAtoi(line.substr(0, colon), &offset)) {
        return;
      }
      line.remove_prefix(colon + 1);
      size_t depth = line.find_first_not_of(' ');
      if (depth == std::string_view::npos) return;
      line.remove_prefix(depth);
      // Of NULL, which ends a list, there is nothing to know.
      if (!absl::ConsumePrefix(&line, "DW_TAG_")) return;
      while (!within_.empty() && entries_.at(within_.back()).depth >= depth) {
        within_.pop_back();
      }
      open_ = &entries_[offset];
      *open_ = Entry{.depth = depth,
                     .tag = line,
                     .within = within_.empty() ? 0 : within_.back()};
      within_.push_back(offset);
      return;
    }
    if (open_ == nullptr) return;
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, "DW_AT_")) return;
    std::pair<std::string_view, std::string_view> attribute =
        absl::StrSplit(line, absl::MaxSplits('\t', 1));
    const auto &[key, value] = attribute;
    if (key == "name") {
      open_->name = Quoted(value);
    } else if (key == "decl_file") {
      open_->file = PathInBuild(Quoted(value));
    } else if (key == "decl_line") {
      open_->line = Number(value);
    } else if (key == "byte_size") {
      open_->size = Number(value);
    } else if (key == "declaration") {
      open_->is_declaration = true;
    } else if (key == "type") {
      open_->type = Number(value);
    } else if (key == "language") {
      open_->is_c = !absl::StrContains(value, "C_plus_plus");
    }
  }

  std::set<DefinedType> Types() && {
    for (auto &[offset, entry] : entries_) {
      AddArgument(entry);
      NameByTypedef(entry);
    }
    std::set<DefinedType> types;
    for (const auto &[offset, entry] : entries_) {
      if (IsType(entry.tag) && !entry.name.empty() && !entry.is_declaration &&
          entry.size.has_value() && !IsHidden(offset)) {
        types.insert({.name = NameOf(entry),
                      .file = std::string(entry.file),
                      .line = entry.line,
                      .size = *entry.size});
      }
    }
    return types;
  }

 private:
  // Of an argument, tells the template or the function type.
  void AddArgument(const Entry &entry) {
    if (entry.type == 0 || (entry.tag != "template_type_parameter" &&
                            entry.tag != "template_value_parameter" &&
                            entry.tag != "formal_parameter")) {
      return;
    }
    Entry *owner = &entries_.at(entry.within);
    if (owner->tag == "GNU_template_parameter_pack") {
      owner = &entries_.at(owner->within);
    }
    owner->arguments.push_back(entry.type);
  }

  // `typedef struct {} Name;` names the struct for the linker too. A typedef in
  // another place, such as the value_type of a container, does not.
  void NameByTypedef(const Entry &entry) {
    if (entry.tag != "typedef") return;
    auto named = entries_.find(entry.type);
    if (named != entries_.end() && IsType(named->second.tag) &&
        named->second.name.empty() && named->second.within == entry.within) {
      named->second.name = entry.name;
    }
  }

  // Whether no other file can name the type: it, what it is in or an argument
  // of its template is in a function or an unnamed namespace, or is of C.
  bool IsHidden(uint64_t offset) {
    auto found = entries_.find(offset);
    if (found == entries_.end()) return false;
    Entry &entry = found->second;
    if (entry.is_hidden.has_value()) return *entry.is_hidden;
    // For a type that has itself as an argument.
    entry.is_hidden = false;
    bool is_hidden = entry.is_c;
    if (entry.tag == "namespace") {
      is_hidden |= entry.name.empty();
    } else if (IsType(entry.tag)) {
      // Not for a type without a name: what a typedef names may have no entry
      // for the typedef, and is an argument by that name. Of a template that is
      // only declared, clang does not tell the arguments, so nobody can say.
      is_hidden |= absl::StrContains(entry.name, "(anonymous") ||
                   absl::StrContains(entry.name, "(unnamed") ||
                   absl::StrContains(entry.name, "(lambda") ||
                   (entry.is_declaration && entry.arguments.empty() &&
                    absl::StrContains(entry.name, "<"));
    } else if (entry.tag == "subprogram" || entry.tag == "lexical_block" ||
               entry.tag == "inlined_subroutine") {
      is_hidden = true;
    } else {
      // A pointer, a typedef and the like.
      is_hidden |= entry.type != 0 && IsHidden(entry.type);
    }
    if (entry.within != 0) {
      const Entry &around = entries_.at(entry.within);
      is_hidden |=
          IsHidden(entry.within) || (IsType(around.tag) && around.name.empty());
    }
    for (uint64_t argument : entry.arguments) is_hidden |= IsHidden(argument);
    entry.is_hidden = is_hidden;
    return is_hidden;
  }

  std::string NameOf(const Entry &entry) const {
    const Entry &around = entries_.at(entry.within);
    if (around.tag == "compile_unit") return std::string(entry.name);
    return absl::StrCat(NameOf(around), "::", entry.name);
  }

  // By their offsets.
  std::map<uint64_t, Entry> entries_;
  // Those that the next one may be in.
  std::vector<uint64_t> within_;
  Entry *open_ = nullptr;
};

}  // namespace

std::set<DefinedType> TypesOf(std::string_view dump) {
  Reader reader;
  for (std::string_view line : absl::StrSplit(dump, '\n')) reader.Read(line);
  return std::move(reader).Types();
}

std::vector<std::string> SharedNames(const std::set<DefinedType> &types) {
  std::vector<std::string> found;
  const DefinedType *before = nullptr;
  // They are in the order of their names.
  for (const DefinedType &type : types) {
    if (before != nullptr && before->name == type.name) {
      found.push_back(
          absl::StrFormat("%s has %d bytes at %s:%d and %d bytes at %s:%d",
                          type.name, before->size, before->file, before->line,
                          type.size, type.file, type.line));
    }
    before = &type;
  }
  return found;
}

std::string FormatTypes(const std::set<DefinedType> &types) {
  std::string lines;
  for (const DefinedType &type : types) {
    absl::StrAppend(&lines, type.name, "\t", type.file, "\t", type.line, "\t",
                    type.size, "\n");
  }
  return lines;
}

bool ParseTypes(std::string_view lines, std::set<DefinedType> &types) {
  for (std::string_view line : absl::StrSplit(lines, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> parts = absl::StrSplit(line, '\t');
    DefinedType type;
    if (parts.size() != 4 || !absl::SimpleAtoi(parts[2], &type.line) ||
        !absl::SimpleAtoi(parts[3], &type.size)) {
      return false;
    }
    type.name = parts[0];
    type.file = parts[1];
    types.insert(std::move(type));
  }
  return true;
}

}  // namespace refold

// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/changed_code.h"

#include <cxxabi.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace refold {
namespace {

// A word of the text.
struct Token {
  enum class Kind {
    // Says what it says: compared as it is.
    kText,
    // Names something of the module, in `text`.
    kReference,
    // A value or a label of a function, by the order in which they appear.
    kLocal,
  };

  Kind kind = Kind::kText;
  std::string_view text = {};
  size_t number = 0;
};

bool IsNameCharacter(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '-' ||
         c == '_' || c == '.' || c == '$';
}

// Takes the next word off `line`: a name with what says of what kind it is, a
// text in quotes, a word, or one other character. Empty at the end of the line
// or where a comment begins.
std::string_view NextWord(std::string_view &line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  if (line.empty() || line[0] == ';') return {};
  // A quote in a text is \22, so the next one ends it.
  auto quoted = [&line](size_t begin) {
    size_t end = line.find('"', begin + 1);
    return end == std::string_view::npos ? line.size() : end + 1;
  };
  auto named = [&line](size_t begin) {
    while (begin < line.size() && IsNameCharacter(line[begin])) ++begin;
    return begin;
  };
  size_t size = 1;
  if (line[0] == '"') {
    size = quoted(0);
  } else if (absl::StrContains("@%$!#", line[0])) {
    size = line.size() > 1 && line[1] == '"' ? quoted(1) : named(1);
  } else if (absl::StartsWith(line, "c\"")) {
    size = quoted(1);
  } else if (IsNameCharacter(line[0])) {
    size = named(0);
  }
  std::string_view word = line.substr(0, size);
  line.remove_prefix(size);
  return word;
}

// How a thing is linked, and whether its address counts. One that comes from a
// header may be linked in another way as soon as another file has it too.
bool IsLinkage(std::string_view word) {
  static const auto *const kWords = new absl::flat_hash_set<std::string_view>{
      "available_externally",
      "comdat",
      "common",
      "dso_local",
      "external",
      "hidden",
      "internal",
      "linkonce",
      "linkonce_odr",
      "local_unnamed_addr",
      "private",
      "protected",
      "unnamed_addr",
      "weak",
      "weak_odr",
  };
  return kWords->contains(word);
}

// Whether it is mangled as a name in refold is.
bool IsOwn(std::string_view name) {
  return absl::StartsWith(name, "@_Z") &&
         (absl::StrContains(name, "N6refold") ||
          absl::StrContains(name, "NK6refold"));
}

// Something that has a name in the module.
struct Entity {
  // The text behind its name, or all of a function.
  std::string_view text;
  // It is in another program or library.
  bool is_outside = false;
  // A constant of which no one asks where it is, so that two may be one.
  bool has_no_address = false;
};

class Module {
 public:
  static absl::StatusOr<Module> Read(std::string_view text) {
    Module module;
    while (!text.empty()) {
      std::string_view line = text.substr(0, text.find('\n'));
      size_t size = std::min(line.size() + 1, text.size());
      bool is_definition = absl::StartsWith(line, "define ");
      if (is_definition) {
        // The first line that is only a brace ends it.
        size_t end = text.find("\n}\n");
        if (end == std::string_view::npos) {
          return absl::InvalidArgumentError("A function does not end.");
        }
        size = end + 3;
      }
      std::string_view whole = text.substr(0, size);
      text.remove_prefix(size);
      if (is_definition || absl::StartsWith(line, "declare ")) {
        std::string_view rest = line;
        std::string_view word = NextWord(rest);
        while (!word.empty() && word[0] != '@') word = NextWord(rest);
        RETURN_IF_ERROR(
            module.Add(word, {.text = whole, .is_outside = !is_definition}));
      } else if (!line.empty() && absl::StrContains("@%!", line[0])) {
        RETURN_IF_ERROR(module.ReadNamed(whole));
      } else if (absl::ConsumePrefix(&line, "attributes ")) {
        std::string_view name = NextWord(line);
        module.attributes_[name] = line;
      }
    }
    return module;
  }

  // Null if there is none.
  const Entity *Find(std::string_view name) const {
    auto found = entities_.find(name);
    return found == entities_.end() ? nullptr : &found->second;
  }

  // The words of what is called `name`, without its own.
  const std::vector<Token> &Tokens(std::string_view name) {
    auto [found, is_new] = tokens_.try_emplace(name);
    if (is_new) found->second = MakeTokens(name);
    return found->second;
  }

  // All functions of this C++ name, whatever they are given.
  std::vector<std::string_view> Overloads(std::string_view function) const {
    std::string prefix =
        absl::StrCat("@_ZN6refold", function.size(), function, "E");
    std::vector<std::string_view> found;
    for (const auto &[name, entity] : entities_) {
      if (absl::StartsWith(name, prefix)) found.push_back(name);
    }
    return found;
  }

 private:
  absl::Status Add(std::string_view name, Entity entity) {
    if (!name.empty() && entities_.emplace(name, entity).second) {
      return absl::OkStatus();
    }
    return absl::InvalidArgumentError(absl::StrCat("There are two of ", name));
  }

  // NAME = ...: a variable, another name of something, a type or metadata.
  absl::Status ReadNamed(std::string_view line) {
    std::string_view name = NextWord(line);
    if (NextWord(line) != "=") return absl::OkStatus();
    Entity entity = {.text = line};
    if (name[0] == '%') {
      size_t number = 0;
      if (absl::SimpleAtoi(name.substr(1), &number)) {
        // In a function it would be one of its values.
        return absl::InvalidArgumentError("A type has no name.");
      }
    }
    if (name[0] == '@') {
      bool may_move = false;
      for (std::string_view word = NextWord(line); !word.empty();
           word = NextWord(line)) {
        if (word == "external" || word == "extern_weak") {
          entity.is_outside = true;
        } else if (word == "unnamed_addr") {
          may_move = true;
        } else if (word == "constant") {
          entity.has_no_address = may_move;
          break;
        } else if (word == "global" || word == "alias" || word == "ifunc") {
          break;
        }
      }
    }
    return Add(name, entity);
  }

  std::vector<Token> MakeTokens(std::string_view name) const {
    const Entity *entity = Find(name);
    // Clang gives this name only to what __builtin_source_location makes.
    if (entity == nullptr || absl::StartsWith(name, "@.constant") ||
        absl::StartsWith(name, "@_ZTS")) {
      return {};
    }
    std::vector<Token> tokens;
    std::map<std::string_view, size_t> locals;
    auto add_local = [&](std::string_view local) {
      tokens.push_back(
          {.kind = Token::Kind::kLocal,
           .number = locals.emplace(local, locals.size()).first->second});
    };
    bool is_function = absl::StartsWith(entity->text, "define ");
    bool is_first_line = true;
    for (std::string_view line : absl::StrSplit(entity->text, '\n')) {
      bool is_first_word = true;
      for (std::string_view word = NextWord(line); !word.empty();
           word = NextWord(line)) {
        if (is_function && !is_first_line && is_first_word &&
            absl::StartsWith(line, ":")) {
          add_local(word);
        } else if (word == name) {
          tokens.push_back({.text = "itself"});
        } else if (word.size() > 1 && absl::StrContains("@%!", word[0]) &&
                   (word[0] == '@' || Find(word) != nullptr)) {
          tokens.push_back({.kind = Token::Kind::kReference, .text = word});
        } else if (word.size() > 1 && word[0] == '%') {
          add_local(word.substr(1));
        } else if (auto attribute = attributes_.find(word);
                   attribute != attributes_.end()) {
          tokens.push_back({.text = attribute->second});
        } else if (word == "!srcloc") {
          // Where in the source an instruction of assembly is.
          NextWord(line);
        } else if (word[0] != '$' &&
                   !(is_first_line && name[0] == '@' && IsLinkage(word))) {
          tokens.push_back({.text = word});
        }
        is_first_word = false;
      }
      is_first_line = false;
    }
    return tokens;
  }

  absl::flat_hash_map<std::string_view, Entity> entities_;
  absl::flat_hash_map<std::string_view, std::string_view> attributes_;
  // References to it stay valid when it grows.
  std::unordered_map<std::string_view, std::vector<Token>> tokens_;
};

// A name in the module of before, and one in that of now.
using Pair = std::pair<std::string_view, std::string_view>;

std::string Readable(std::string_view name) {
  int status = 0;
  std::string mangled(name.substr(1));
  // It allocates what it gives.
  std::unique_ptr<char, decltype(&std::free)> text(
      abi::__cxa_demangle(mangled.c_str(), nullptr, nullptr, &status),
      &std::free);
  return status == 0 ? std::string(text.get()) : std::string(name);
}

class Comparison {
 public:
  Comparison(Module &before, Module &now) : before_(before), now_(now) {}

  // Compares both, and all that they reach.
  void Compare(Pair root) {
    std::vector<Pair> waiting = {root};
    while (!waiting.empty()) {
      Pair pair = waiting.back();
      waiting.pop_back();
      auto [found, is_new] = below_.try_emplace(pair);
      if (!is_new) continue;
      if (!IsSame(pair)) changed_.insert(pair);
      found->second = References(pair);
      waiting.insert(waiting.end(), found->second.begin(), found->second.end());
    }
  }

  // What Compare found to be changed of all that `root` reaches.
  std::set<Pair> ChangedBelow(Pair root) const {
    std::set<Pair> changed;
    std::set<Pair> seen = {root};
    std::vector<Pair> waiting = {root};
    while (!waiting.empty()) {
      Pair pair = waiting.back();
      waiting.pop_back();
      if (changed_.contains(pair)) changed.insert(pair);
      for (const Pair &next : below_.at(pair)) {
        if (seen.insert(next).second) waiting.push_back(next);
      }
    }
    return changed;
  }

 private:
  // Whether they are the same but for what they refer to.
  bool IsSame(const Pair &pair) {
    const Entity *before = before_.Find(pair.first);
    const Entity *now = now_.Find(pair.second);
    if (before == nullptr || now == nullptr) {
      return before == now && pair.first == pair.second;
    }
    if (before->is_outside || now->is_outside) {
      return before->is_outside && now->is_outside &&
             pair.first == pair.second && !IsOwn(pair.first);
    }
    if (pair.first[0] == '@' &&
        !(before->has_no_address && now->has_no_address)) {
      // What is one thing here may not be two there: they may be written to.
      bool is_partner = partner_now_.emplace(pair).first->second == pair.second;
      is_partner &=
          partner_before_.emplace(pair.second, pair.first).first->second ==
          pair.first;
      if (!is_partner) return false;
    }
    return HaveSameWords(pair);
  }

  bool HaveSameWords(const Pair &pair) {
    return std::ranges::equal(
        before_.Tokens(pair.first), now_.Tokens(pair.second),
        [](const Token &before, const Token &now) {
          if (before.kind != now.kind) return false;
          if (before.kind == Token::Kind::kReference) {
            return before.text[0] == now.text[0];
          }
          return before.text == now.text && before.number == now.number;
        });
  }

  // What stands at the same places of both. If they differ, what has the same
  // name in both, so that all that changed is found.
  std::vector<Pair> References(const Pair &pair) {
    const Entity *before = before_.Find(pair.first);
    const Entity *now = now_.Find(pair.second);
    if (before == nullptr || now == nullptr || before->is_outside ||
        now->is_outside) {
      return {};
    }
    const std::vector<Token> &old_words = before_.Tokens(pair.first);
    const std::vector<Token> &new_words = now_.Tokens(pair.second);
    std::vector<Pair> pairs;
    if (HaveSameWords(pair)) {
      for (size_t i = 0; i < old_words.size(); ++i) {
        if (old_words[i].kind == Token::Kind::kReference) {
          pairs.emplace_back(old_words[i].text, new_words[i].text);
        }
      }
      return pairs;
    }
    std::set<std::string_view> names;
    for (const Token &word : old_words) {
      // Those of LLVM's own making have a number that says nothing.
      if (word.kind == Token::Kind::kReference && word.text[0] != '!' &&
          !absl::StartsWith(word.text, "@.") &&
          !absl::StartsWith(word.text, "@__const") &&
          !absl::StartsWith(word.text, "@constinit")) {
        names.insert(word.text);
      }
    }
    for (const Token &word : new_words) {
      if (word.kind == Token::Kind::kReference && names.erase(word.text) == 1) {
        pairs.emplace_back(word.text, word.text);
      }
    }
    return pairs;
  }

  Module &before_;
  Module &now_;
  absl::flat_hash_map<Pair, std::vector<Pair>> below_;
  absl::flat_hash_set<Pair> changed_;
  absl::flat_hash_map<std::string_view, std::string_view> partner_now_;
  absl::flat_hash_map<std::string_view, std::string_view> partner_before_;
};

// All that AllFunctions of `module` reaches.
absl::StatusOr<absl::flat_hash_set<std::string_view>> Reached(Module &module) {
  std::vector<std::string_view> waiting = module.Overloads("AllFunctions");
  if (waiting.size() != 1) {
    return absl::InvalidArgumentError("There is not one AllFunctions.");
  }
  absl::flat_hash_set<std::string_view> reached(waiting.begin(), waiting.end());
  while (!waiting.empty()) {
    std::string_view name = waiting.back();
    waiting.pop_back();
    for (const Token &word : module.Tokens(name)) {
      if (word.kind == Token::Kind::kReference &&
          reached.insert(word.text).second) {
        waiting.push_back(word.text);
      }
    }
  }
  return reached;
}

// The one function of this name. Null if there is none, or more, or if it is
// given anything but a std::string.
std::optional<std::string_view> TheOne(const Module &module,
                                       std::string_view function) {
  std::vector<std::string_view> overloads = module.Overloads(function);
  if (overloads.size() != 1 || module.Find(overloads[0])->is_outside) {
    return std::nullopt;
  }
  std::string_view given = overloads[0].substr(
      absl::StrCat("@_ZN6refold", function.size(), function, "E").size());
  if (given != "v" &&
      given !=
          "NSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE") {
    return std::nullopt;
  }
  return overloads[0];
}

}  // namespace

absl::StatusOr<std::vector<std::string>> FunctionsIn(std::string_view text) {
  ASSIGN_OR_RETURN(Module module, Module::Read(text));
  ASSIGN_OR_RETURN(auto reached, Reached(module));
  std::set<std::string> functions;
  for (std::string_view name : reached) {
    size_t size = 0;
    if (!absl::ConsumePrefix(&name, "@_ZN6refold")) continue;
    size_t digits = name.find_first_not_of("0123456789");
    if (!absl::SimpleAtoi(name.substr(0, digits), &size)) continue;
    name.remove_prefix(digits);
    if (name.size() > size && name[size] == 'E' &&
        absl::EndsWith(name.substr(0, size), "Function")) {
      functions.emplace(name.substr(0, size));
    }
  }
  return std::vector<std::string>(functions.begin(), functions.end());
}

absl::StatusOr<std::string> ChangedCode(
    std::string_view before, std::string_view now,
    const std::vector<std::string> &functions,
    const std::vector<std::string> &not_frozen) {
  ASSIGN_OR_RETURN(Module old_module, Module::Read(before));
  ASSIGN_OR_RETURN(Module new_module, Module::Read(now));
  ASSIGN_OR_RETURN(auto reached, Reached(new_module));
  ASSIGN_OR_RETURN(std::vector<std::string> all, FunctionsIn(before));
  std::string changes;
  for (const std::string &function : all) {
    if (!absl::c_linear_search(functions, function) &&
        !absl::c_linear_search(not_frozen, function)) {
      absl::StrAppend(&changes, function, " is not said to be frozen or not\n");
    }
  }
  Comparison comparison(old_module, new_module);
  std::vector<std::pair<std::string, Pair>> roots;
  for (const std::string &function : functions) {
    std::optional<std::string_view> old_root = TheOne(old_module, function);
    std::optional<std::string_view> new_root = TheOne(new_module, function);
    if (!old_root.has_value()) {
      return absl::InvalidArgumentError(
          absl::StrCat("Before, there was not one ", function));
    }
    if (!new_root.has_value() || !reached.contains(*new_root)) {
      absl::StrAppend(
          &changes, function,
          " is gone from AllFunctions, or is given something else\n");
      continue;
    }
    roots.emplace_back(function, Pair(*old_root, *new_root));
    comparison.Compare(roots.back().second);
  }
  std::map<std::string, std::set<std::string>> reached_by;
  for (const auto &[function, root] : roots) {
    for (const auto &[old_name, new_name] : comparison.ChangedBelow(root)) {
      std::string what = Readable(old_name);
      if (std::string other = Readable(new_name); other != what) {
        absl::StrAppend(&what, " -> ", other);
      }
      reached_by[what].insert(function);
    }
  }
  for (const auto &[what, by] : reached_by) {
    absl::StrAppend(&changes, what, " changed: ", absl::StrJoin(by, ", "),
                    "\n");
  }
  return changes;
}

}  // namespace refold

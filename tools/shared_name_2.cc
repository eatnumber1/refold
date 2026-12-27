// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Types that shared_name_1.cc has too (type_names_test.cc).
#include "tools/shared_name.h"

namespace shared_name {

struct Clash {
  long number = 0;
};

typedef struct {
  long number;
} ClashingTypedef;

typedef struct {
  long number;
} OnlyAnArgument;

enum class ClashingEnum : int { kOne };

namespace {
struct Unnamed {
  long number = 0;
};
}  // namespace

long Second() {
  struct Local {
    long number = 0;
  };
  Clash clash;
  Unnamed unnamed;
  Local local;
  Same same;
  Pair<Unnamed> pair;
  Pair<Local *> local_pair = {.second = &local};
  Pair<Pair<Local>> local_pairs;
  Pair<long (*)(Local)> function = {.second = nullptr};
  Pair<OnlyAnArgument> argument;
  Holder<OnlyDeclared<Local>> holder;
  ClashingTypedef named = {.number = 0};
  return clash.number + static_cast<long>(ClashingEnum::kOne) + unnamed.number +
         local.number + same.number + pair.second.number +
         local_pair.second->number + local_pairs.second.second.number +
         (function.second == nullptr ? 0 : 1) + named.number +
         argument.second.number + holder.held.number;
}

}  // namespace shared_name

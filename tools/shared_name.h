// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What shared_name_1.cc and shared_name_2.cc rightly share.
#ifndef TOOLS_SHARED_NAME_H_
#define TOOLS_SHARED_NAME_H_

namespace shared_name {

struct Same {
  int number = 0;
};

template <typename T>
struct Pair {
  int first = 0;
  T second = {};
};

// Clang does not tell what its argument is.
template <typename T>
struct OnlyDeclared;

template <typename Declared>
struct Holder;

template <typename T>
struct Holder<OnlyDeclared<T>> {
  T held = {};
};

int First();
long Second();

}  // namespace shared_name

#endif  // TOOLS_SHARED_NAME_H_

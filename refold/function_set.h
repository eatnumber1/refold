// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions of a store.
#ifndef REFOLD_FUNCTION_SET_H_
#define REFOLD_FUNCTION_SET_H_

#include <cstddef>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#include "refold/core/pieces.h"

namespace refold {

// It owns them. All that they opened goes before it does.
class Functions {
 public:
  // What several of the functions use.
  class Common {
   public:
    Common() = default;
    virtual ~Common();
    Common(const Common &) = delete;
    Common &operator=(const Common &) = delete;
  };

  template <class... F>
  explicit Functions(std::unique_ptr<F>... functions) {
    (Add(std::move(functions)), ...);
  }
  Functions(Functions &&) = default;
  // The functions here would go after what they use.
  Functions &operator=(Functions &&) = delete;

  void Add(std::unique_ptr<const Function> function) {
    functions_.push_back(std::move(function));
  }
  // Takes over all of the others.
  void Add(Functions others) {
    std::ranges::move(others.common_, std::back_inserter(common_));
    std::ranges::move(others.functions_, std::back_inserter(functions_));
  }
  // It goes after the functions.
  void Keep(std::unique_ptr<const Common> common) {
    common_.push_back(std::move(common));
  }

  auto begin() const { return functions_.begin(); }
  auto end() const { return functions_.end(); }
  size_t size() const { return functions_.size(); }
  const Function &operator[](size_t number) const {
    return *functions_[number];
  }

 private:
  std::vector<std::unique_ptr<const Common>> common_;
  std::vector<std::unique_ptr<const Function>> functions_;
};

}  // namespace refold

#endif  // REFOLD_FUNCTION_SET_H_

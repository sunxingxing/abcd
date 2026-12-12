// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_IN_CHECKS_H_
#define ABCD_SOURCE_FOR_IN_CHECKS_H_
#include <memory_resource>
#include "for_in_plan.h"
#include "method_timing.h"
#include <limits>

namespace abcd::source::detail {
struct ForInChecks {
  std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
  ForInFailure witness{ForInError::kCorrespondence};
  [[noreturn]] void Fail(ForInError kind) {
    witness.kind = kind; throw witness;
  }
  template<class T> void Require(const T& condition, ForInError kind = ForInError::kCorrespondence) {
    if (!condition) Fail(kind);
  }
  template<class T> void Reserve(std::vector<T>& values, std::size_t count) {
    Require(count <= UINT32_MAX, ForInError::kResourceLimit);
    values.reserve(count);
  }
  template<class T> void Array(std::vector<T>& values, std::size_t count) {
    Reserve(values, count); values.resize(count);
  }
};
inline bool Inert(const analysis::ValueOp& op) {
  return op.normal == analysis::LanguageEffect::kNone &&
      op.before_throw == analysis::LanguageEffect::kNone &&
      op.exceptional == analysis::ExceptionalCompletion::kImpossible &&
      !std::holds_alternative<analysis::ValueReturn>(op.operation) &&
      !std::holds_alternative<analysis::ValueAwait>(op.operation) &&
      !std::holds_alternative<analysis::ValueYield>(op.operation);
}
}  // namespace abcd::source::detail
#endif

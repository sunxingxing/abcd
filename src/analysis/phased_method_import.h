// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHASED_METHOD_IMPORT_H_
#define ABCD_ANALYSIS_PHASED_METHOD_IMPORT_H_

#include "method_analysis_context.h"
#include "phased_value_import.h"

namespace abcd::analysis::detail {
// One attempt owns both the imported graph and the verifier context.
// Only immutable views escape during planning. A retry destroys both.
class PhasedMethodImport final {
 public:
  explicit PhasedMethodImport(const PhasedValueInput&);
  const ValueImportFailure* Failure() const & { return failure_ ? &*failure_ : nullptr; }
  const ImportedPhases& Values() const & { return values_; }
  ValueProgram TakeGraph() && {
    analysis_.reset();
    return std::move(values_.graph);
  }

 private:
  ImportedPhases values_;
  std::optional<MethodAnalysisContext> analysis_;
  std::optional<ValueImportFailure> failure_;
};
}  // namespace abcd::analysis::detail
#endif

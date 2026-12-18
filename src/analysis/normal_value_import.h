// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_NORMAL_VALUE_IMPORT_H_
#define ABCD_ANALYSIS_NORMAL_VALUE_IMPORT_H_

#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include "method_analysis_context.h"

namespace abcd::analysis::detail {
// The importer verifies its final graph at the same address used by the
// independent input verifier and simplifier. No detached proof can be
// attached to another graph, even if its revision counters match.
class NormalValueImport final {
 public:
  NormalValueImport(const abc::MethodBody&, const SemanticMethod&,
                    const SemanticProof&, const abc::FrameLayout&);
  ValueProgram* Graph() & { return failure_ ? nullptr : &graph_; }
  const ValueImportFailure& Failure() const & { return failure_.value(); }
  [[nodiscard]] std::variant<ValueSimplifyStats, ValueSimplifyError> Simplify();
  void ResumeAfterMotion() {
    if (!MethodAnalysisContext::ActiveFor(graph_)) scope_.emplace(graph_);
  }
  void FinishVerification() { scope_.reset(); }

 private:
  ValueProgram graph_;
  std::optional<ValueImportFailure> failure_;
  std::optional<MethodAnalysisContext> scope_;
};
}  // namespace abcd::analysis::detail
#endif

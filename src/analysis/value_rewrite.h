// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_REWRITE_H_
#define ABCD_ANALYSIS_VALUE_REWRITE_H_

#include <span>
#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
enum class ValueRewriteError : std::uint8_t {
  kRevision, kShape, kDefinition, kAlias, kUnanchored, kOperand,
  kEffect, kOrigin, kWorkLimit, kResourceLimit
};
struct ValueRewriteProof {
  IrRevision input_revision;
  CfgRevision cfg_revision;
  std::uint64_t work;
};
// A standalone graph carries its own evidence. Only the private normal
// rewrite can borrow the original input and exception columns, which never
// enter its mutable state. Both paths use the same precommit checks.
class ValueRewriteView {
 public:
  ValueRewriteView(const ValueProgram& graph) : work(graph), evidence(graph) {}
  const ValueProgram& work;
  const ValueProgram& evidence;
  bool UsesChecked() const { return checked_; }

 private:
  friend class NormalRewrite;
  ValueRewriteView(const ValueProgram& edits, const ValueProgram& base, bool checked)
      : work(edits), evidence(base), checked_(checked) {}
  bool checked_ = false;
};
// Independent precommit checker, not a replay of the optimizer. Both graphs
// have already passed normal-flow verification. Revisions remain unchanged until
// commit. Every alias needs an identity equation AND a path to its fixed root;
// cyclic equations alone cannot justify replacing an uninitialized phi ring.
[[nodiscard]] std::variant<ValueRewriteProof, ValueRewriteError> VerifyValueRewrite(
    const ValueProgram& before, ValueRewriteView target,
    std::span<const ValueId> representatives);
}  // namespace abcd::analysis
#endif

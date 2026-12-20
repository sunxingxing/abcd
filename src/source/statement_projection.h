// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_STATEMENT_PROJECTION_H_
#define ABCD_SOURCE_STATEMENT_PROJECTION_H_

#include "binding_initializer.h"
#include "loop_syntax.h"
#include "nullish_syntax.h"

namespace abcd::source {

// The original statement remains in the cursor for source mapping. Only
// binding-owned expressions disappear from the visible statement list.
inline bool BindingElidesExpression(const FunctionTree& tree, const BindingInitializers& bindings,
                                    StmtId id) {
  return bindings.omitted[id.value] &&
         std::holds_alternative<ExpressionStmt>(tree.statements[id.value].statement);
}

inline bool HasStatementProjection(StmtId id, const BindingInitializers& bindings,
                                   const NullishSyntax& nullish) {
  return bindings.statement_values[id.value] || bindings.declaration_values[id.value] ||
      bindings.declaration_completions[id.value] ||
      (!nullish.statement_projections.empty() && nullish.statement_projections[id.value]) ||
      nullish.Omission(id).has_value();
}

inline bool ReplacedStatement(StmtId id, const BindingInitializers& bindings,
                              const NullishSyntax& nullish, const LoopSyntax& loops) {
  return bindings.omitted[id.value] || loops.initializer_owners[id.value] ||
      loops.tail_starts[id.value] || HasStatementProjection(id, bindings, nullish);
}

inline bool Projected(StmtId id, const BindingInitializers& bindings, const NullishSyntax& nullish,
                      const LoopSyntax& loops) {
  return bindings.statements[id.value] || ReplacedStatement(id, bindings, nullish, loops);
}
}  // namespace abcd::source
#endif

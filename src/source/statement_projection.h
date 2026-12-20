// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_STATEMENT_PROJECTION_H_
#define ABCD_SOURCE_STATEMENT_PROJECTION_H_

#include "../phase_arena.h"
#include "binding_initializer.h"
#include "discarded_read.h"
#include "loop_syntax.h"
#include "nullish_syntax.h"

namespace abcd::source {

// A single immutable preparation owns this index. The bound column
// outlives each nested scratch scope, never the two surface passes.
// Independent verification constructs a fresh projection.
struct StatementProjection final {
  const FunctionTree& tree;
  const BindingInitializers& bindings;
  const NullishSyntax& nullish;
  const LoopSyntax& loops;

 private:
  PhaseArena storage_;

 public:
  std::pmr::vector<std::uint8_t> bound;
  StatementProjection(const FunctionTree& t, const BindingInitializers& b,
                      const NullishSyntax& n, const LoopSyntax& l)
      : tree(t), bindings(b), nullish(n), loops(l), bound(t.scopes.size(), &storage_) {
    for (const auto& symbol : tree.symbols) bound.at(symbol.scope.value) = 1;
    if (tree.capture_scope) bound.at(tree.capture_scope->value) = 1;
  }
};

// A lexical control boundary remains braced even when projection hides
// every declaration. Guard propagation and brace selection must agree.
inline bool StructuralScope(const FunctionTree& tree, StmtId id) {
  const auto& origin = tree.origins.at(tree.statements[id.value].origin.value);
  return std::holds_alternative<LoopOrigin>(origin) || std::holds_alternative<TryOrigin>(origin) ||
      std::holds_alternative<BindingOrigin>(origin) || std::holds_alternative<RegionOrigin>(origin);
}

struct BracePlan;
struct ReadableStatements;
struct OriginalFlow;
[[nodiscard]] BracePlan BuildBracePlan(const StatementProjection&);
[[nodiscard]] ReadableStatements BuildReadableStatements(const StatementProjection&, const OriginalFlow*);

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
// A boundary-only cursor entry still owns its original source position.
// Do not let a competing statement or loop projection disappear with it.
inline bool BoundaryOnlyExpression(const FunctionTree& tree, const BindingInitializers& bindings,
                                   const NullishSyntax& nullish, const LoopSyntax& loops, StmtId id) {
  if (!std::holds_alternative<ExpressionStmt>(tree.statements[id.value].statement)) return false;
  return (bindings.omitted[id.value] || DiscardedInvocationRead(tree,id).has_value()) &&
      !bindings.statements[id.value] && !HasStatementProjection(id,bindings,nullish) &&
      !loops.initializer_owners[id.value] && !loops.tail_starts[id.value];
}
}  // namespace abcd::source
#endif

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_SURFACE_H_
#define ABCD_SOURCE_ARRAY_PATTERN_SURFACE_H_
#include "binding_initializer.h"
#include "loop_syntax.h"
#include "readable_statements.h"
namespace abcd::source {
struct OriginalFlow;
struct ArrayTargetPreparation { StmtId statement; ExprId value; };
struct ArrayPatternCarriedTarget {
  ExprId write, wrapper;
  SymbolId storage;
};
struct ArrayPatternStore {
  StmtId statement;
  ExprId assignment;
};
enum class ArrayTargetKind : std::uint8_t { kElement, kOpen, kClose, kOpenObject, kCloseObject };
struct ArrayPatternTarget {
  StmtId statement;
  // With neither destination the printer supplies private storage to
  // preserve IteratorValue.
  std::optional<SymbolId> symbol;
  std::optional<DeclarationKind> declaration;
  std::optional<ExprId> member_assignment;
  // Present when a private Step or field result came from a separate statement.
  std::optional<StmtId> step_statement;
  std::optional<ArrayTargetPreparation> base, key;
  std::optional<TreeLiteral> fallback;
  ArrayTargetKind kind = ArrayTargetKind::kElement;
  std::optional<NameId> property = {};
  std::optional<ArrayPatternCarriedTarget> carried = {};
  // Checked stores that must follow this element before another Step or Close.
  std::uint32_t first_store = 0, store_count = 0;
  std::optional<ExprId> initializer = {};
};
// One certified contiguous run `r = Acquire(e); [t_k =] Step(r)...; Close(r)`
// of acquisition, target preparations, bindings and close in one block
// (array-patterns.md). It prints as
// native `[t_0, t_1, t_n] = e` or, when every bound target is a declaration
// initializer, as one `let`/`const` pattern declaration at the acquire.
// A mixed assignment can introduce only private temporary storage before it.
struct ArrayPatternSurface {
  StmtId acquire, close;
  ExprId iterable;
  std::uint32_t first_target = 0, target_count = 0, discard_count = 0;
  std::optional<DeclarationKind> declaration;
  bool initialize_private_targets = false;
  bool strict_rest = false;
  bool stage_rest_declarations = false;
};
struct FoldedArrayPatternMember {};
// An expression is retained inside its target at the acquisition.
using ArrayPatternMember = std::variant<std::monostate, FoldedArrayPatternMember, ExprId>;
struct ArrayPatternSurfaces {
  std::vector<ArrayPatternSurface> patterns;
  std::vector<ArrayPatternTarget> targets;
  std::vector<ArrayPatternStore> stores;
  bool needs_discard_bindings = false;  // Includes setter parameters and staged targets.
  // Statement indexed: acquire statement -> pattern; folded step/close members.
  std::vector<std::optional<std::uint32_t>> statements;
  std::vector<ArrayPatternMember> members;
};
// Printer-only projection over the final binding/readable plans. Runs that do
// not match exactly are left out; their ArrayPatternExpr nodes then refuse to
// print. The O(S + E) traversal additionally looks up certified save IDs.
[[nodiscard]] ArrayPatternSurfaces PlanArrayPatternSurfaces(const FunctionTree&,
    const BindingInitializers&, const LoopSyntax&, const ReadableStatements&, const OriginalFlow* = nullptr);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_ARRAY_PATTERN_SURFACE_H_

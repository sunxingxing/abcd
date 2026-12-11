// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_CHECKS_H_
#define ABCD_SOURCE_TREE_CHECKS_H_

#include "tree_structure.h"
#include "tree_print_trace.h"
#include "method_timing.h"
#include <algorithm>

namespace abcd::source {
inline void RequireTree(bool condition, TreeStructureError error) {
  if (!condition) throw error;
}
class TreeCheckBudget {
 public:
  explicit TreeCheckBudget(analysis::SemanticBudget budget) : initial_(budget), remaining_(budget) {}
  void Step(std::uint64_t count = 1) {
    // Check at the first visit of every traversal and amortize thread-local
    // lookup on its hot path. Work still decrements at every visit.
    if (!--visits_until_poll_) {
      visits_until_poll_ = kTimingPollVisits;
      MethodTiming::Poll<kTimingPollVisits>();
    }
    if(count>remaining_.work) {
      PrintCharge(TreePrintBudgetKind::kWork,count,remaining_.work,initial_.work);
      throw TreeStructureError::kWorkLimit;
    }
    remaining_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    if(count>remaining_.bytes/width) {
      PrintByteCharge(count,width,remaining_.bytes,initial_.bytes,peak_bytes_);
      throw TreeStructureError::kResourceLimit;
    }
    remaining_.bytes -= count * width;
    peak_bytes_ = std::max(peak_bytes_,initial_.bytes-remaining_.bytes);
  }
  // Release only a destroyed owner's admitted storage. Peak admission and
  // cumulative work survive release; credit is not permission to reuse facts.
  void Release(std::size_t bytes) {
    RequireTree(bytes<=ActiveBytes(),TreeStructureError::kOwnership);
    remaining_.bytes+=bytes;
  }
  template <class T> void Array(std::vector<T>& values, std::size_t count) {
    Admit(count, sizeof(T));
    Step(count);
    values.resize(count);
    Admit(values.capacity() - count, sizeof(T));
  }
  [[nodiscard]] std::size_t Bytes() const { return peak_bytes_; }
  [[nodiscard]] std::size_t ActiveBytes() const {return initial_.bytes-remaining_.bytes;}
  [[nodiscard]] std::uint64_t Work() const { return initial_.work - remaining_.work; }
  [[nodiscard]] analysis::SemanticBudget Remaining() const { return remaining_; }
 private:
  static constexpr unsigned kTimingPollVisits = 32;
  analysis::SemanticBudget initial_;
  analysis::SemanticBudget remaining_;
  std::size_t peak_bytes_=0;
  unsigned visits_until_poll_ = 1;
};

// Scope activation uses one slot per distinct spelling. SymbolId references
// resolve in O(1), free spellings in O(log B), without per-use parent walks.
class TreeScopeCheck {
 public:
  TreeScopeCheck(const FunctionTree& tree, TreeCheckBudget& budget,
      std::span<const SourceBindingPresence> presence = {});
  void Enter(ScopeId scope);
  void Leave(ScopeId scope);
  void Reference(SymbolId symbol, bool assignment = false);
  [[nodiscard]] bool Resolves(SymbolId symbol);
  // A printing preference only. Duplicate spellings remain valid bindings and
  // still use actual occurrence resolution; uniqueness never proves lifetime.
  [[nodiscard]] bool UniqueSpelling(SymbolId symbol);
  [[nodiscard]] SourceSpellingId BindingSpelling(SymbolId symbol);
  [[nodiscard]] std::optional<SourceSpellingId> NameSpelling(NameId name);
  // Query while the binding's own scope is active; identity, not name text.
  [[nodiscard]] std::optional<SymbolId> ShadowedBinding(SymbolId symbol);
  void EnclosingReference(std::u16string_view name, const ModuleSymbol* module = nullptr);
  void FreeReference(std::u16string_view name);
  [[nodiscard]] bool ResolvesFree(NameId name);
  void Declare(SymbolId symbol, ScopeId scope, bool initializer);
  void CatchParameter(SymbolId symbol, ScopeId scope);
  void Finish();
 private:
  [[nodiscard]] std::optional<SymbolId> ActiveBinding(std::u16string_view name);
  const FunctionTree& tree_;
  TreeCheckBudget& budget_;
  std::span<const SourceBindingPresence> presence_;
  std::vector<SymbolId> ordered_;
  std::vector<std::size_t> groups_;
  std::vector<std::size_t> group_counts_;
  std::vector<std::optional<SymbolId>> heads_;
  std::vector<std::optional<SymbolId>> next_;
  std::vector<std::optional<SymbolId>> active_;
  std::vector<std::optional<SymbolId>> previous_;
  std::vector<std::uint8_t> declared_;
  std::vector<std::uint8_t> entered_;
  std::vector<std::optional<ModuleSymbol>> modules_;
};

struct TreeScopedReference { SymbolId symbol; ScopeId scope; };
struct TreeScopedName { NameId name; ScopeId scope; };
// Nearest enclosing binding with the same spelling, indexed once by canonical
// scope activation. Absence means no enclosing shadow, not global uniqueness.
struct TreeSpellingFacts {
  std::vector<std::optional<SymbolId>> shadowed;
  std::vector<std::uint8_t> unique;
  std::vector<SourceSpellingId> bindings;
  std::vector<std::optional<SourceSpellingId>> names;
};
[[nodiscard]] TreeSpellingFacts AnalyzeTreeSpellings(const FunctionTree&,TreeCheckBudget&);
// Resolve a batch through the same spelling/activation model as structural
// checking. Indexed scope/query adjacency avoids an ancestor walk per read.
// The caller supplies a checked tree and the actual occurrence's lexical scope.
[[nodiscard]] std::vector<std::uint8_t> ResolveTreeReferences(
    const FunctionTree&, std::span<const TreeScopedReference>, TreeCheckBudget&,
    std::span<const SourceBindingPresence> = {});
[[nodiscard]] std::vector<std::uint8_t> ResolveTreeNames(
    const FunctionTree&, std::span<const TreeScopedName>, TreeCheckBudget&,
    std::span<const SourceBindingPresence> = {});

// Canonical origin arenas own contiguous part ranges, referencing only earlier
// origins. Sharing uses origin IDs, never overlapping part-list storage.
void CheckTreeOrigins(const FunctionTree& tree, TreeCheckBudget& budget);
inline bool SameLiteral(const TreeLiteral& syntax, const analysis::ValueOperand& value) {
  return std::visit([&](const auto& literal) {
    using T = std::decay_t<decltype(literal)>;
    if constexpr (std::is_same_v<T, IntegerLiteral>) {
      const auto* expected = std::get_if<analysis::IntegerLiteral>(&value);
      return expected && literal.value == expected->value;
    } else if constexpr (std::is_same_v<T, NumberLiteral>) {
      const auto* expected = std::get_if<analysis::Float64Bits>(&value);
      return expected && literal.bits == expected->value;
    } else if constexpr (std::is_same_v<T, TextId>) {
      return false; // Pool-backed default strings need a separate resolution proof.
    } else {
      const auto* expected = std::get_if<analysis::SpecialValue>(&value);
      if (!expected) return false;
      if constexpr (std::is_same_v<T, UndefinedLiteral>) return *expected == analysis::SpecialValue::kUndefined;
      else if constexpr (std::is_same_v<T, NullLiteral>) return *expected == analysis::SpecialValue::kNull;
      else {
        static_assert(std::is_same_v<T, BooleanLiteral>);
        return *expected == (literal.value ? analysis::SpecialValue::kTrue : analysis::SpecialValue::kFalse);
      }
    }
  }, syntax);
}

}  // namespace abcd::source
#endif

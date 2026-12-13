// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CAPTURE_TREE_H_
#define ABCD_SOURCE_CAPTURE_TREE_H_

#include "capture_cells.h"
#include "tree_flow.h"
#include <algorithm>
#include <functional>

namespace abcd::source {
class FunctionContext;
enum class CaptureSlotLifetime : std::uint8_t { kRenewed, kAllocated };
// Static source ownership of a carried slot. Each creation still captures the
// actual live generation of that binding. Neither this lineage nor the source
// symbol establishes which generation is current or whether it is initialized.
struct CarriedCellOrigin {
  CapturedSymbol binding;
  CellId cell;
  analysis::EnvironmentId family;
  analysis::LexicalSlot slot;
  CaptureSlotLifetime lifetime = CaptureSlotLifetime::kRenewed;
  bool operator==(const CarriedCellOrigin& other) const {
    return binding == other.binding && cell == other.cell &&
        family == other.family && slot.value == other.slot.value && lifetime == other.lifetime;
  }
};
struct CarriedCapture {
  CellId cell; // Child incoming cell.
  CapturedSymbol target; // Actual immediate parent symbol, possibly an alias.
  CarriedCellOrigin origin;
  bool operator==(const CarriedCapture&) const = default;
};
// Borrowed, unchanged products of the common structure/flow/operand checks.
// Revisions are necessary, not a substitute for those checks. In particular
// ordinary FunctionExpr structure proves visibility at the creation site.
// A class layout alone does not: final enclosing ClassExpr structure checks
// must resolve the composed roots' captures, and family writes stay independent.
struct CaptureTree {
  const FunctionTree& tree;
  const TreeFlow& flow;
  std::span<const CarriedCapture> carried{}; // Verified incoming rows, sorted by CellId.
  // Subset whose earlier owner proved a source carrier and the immediate
  // alias transition. Raw ancestry alone cannot activate source lowering.
  std::span<const CarriedCapture> source_carried{};
  // Set only by the record loader or a verified module-entry context.
  bool module_entry = false;
};
// Resolve a creation in a verified parent without treating moved signature
// operations as body evaluations. Sealed original defaults own the sorted
// occurrence index. Lookup uses logarithmic comparisons and constant scratch.
template<class Less = std::less<>>
[[nodiscard]] std::optional<ExprId> FunctionCreationExpression(
    CaptureTree parent, analysis::OpId operation, Less less = {}) {
  const auto& flow = parent.flow;
  const auto body = operation.value < flow.expressions.size() ? flow.expressions[operation.value] : std::nullopt;
  if (!flow.original || !flow.original->parameter_defaults) return body;
  const auto& source = *flow.original->parameter_defaults;
  const auto at = std::lower_bound(source.creation_entries.begin(), source.creation_entries.end(), operation,
      [&](std::size_t index, analysis::OpId wanted) {
        return index < source.entries.size() && less(source.entries[index].proof.Initializer(), wanted);
      });
  if (at == source.creation_entries.end()) return body;
  if (*at >= source.entries.size()) return std::nullopt;
  const auto& entry = source.entries[*at];
  if (entry.proof.Initializer() != operation) return body;
  const auto* function = std::get_if<CellParameterFunction>(&entry.proof.source);
  if (body || !function || !std::holds_alternative<OriginalParameterFunction>(entry.source) ||
      entry.proof.parameter >= parent.tree.parameters.size()) return std::nullopt;
  const auto& parameter = parent.tree.parameters[entry.proof.parameter];
  if (parameter.symbol != entry.parameter || parameter.initializer != entry.initializer || parameter.rest)
    return std::nullopt;
  return entry.initializer;
}
// The FunctionExpr creating child at a creation operation's own expression:
// that expression itself, or one method property of its object literal (the
// literal evaluates its methods at the same position). Reject ambiguous matches.
[[nodiscard]] inline const FunctionExpr* CreationFunctionExpr(const FunctionTree& tree,
    ExprId expression, FunctionOwnerId child) {
  if (expression.value >= tree.expressions.size()) return nullptr;
  const auto& node = tree.expressions[expression.value].expression;
  if (const auto* function = std::get_if<FunctionExpr>(&node))
    return function->child == child ? function : nullptr;
  const auto* object = std::get_if<ObjectExpr>(&node);
  if (!object || object->kind != AggregateKind::kObject ||
      object->properties.first > tree.properties.size() ||
      object->properties.count > tree.properties.size() - object->properties.first) return nullptr;
  const FunctionExpr* found = nullptr;
  for (std::uint32_t p = 0; p < object->properties.count; ++p) {
    const auto& property = tree.properties[object->properties.first + p];
    if (property.kind == ObjectPropertyKind::kData || property.value.value >= tree.expressions.size()) continue;
    const auto* function = std::get_if<FunctionExpr>(&tree.expressions[property.value.value].expression);
    if (!function || function->child != child) continue;
    if (found) return nullptr;
    found = function;
  }
  return found;
}
// A genuine class-root occurrence projected into this actual ClassExpr.
// Borrowed for synchronous construction only; original cell binding and the
// eventual enclosing-scope/write checks remain independent obligations.
struct ClassCaptureAnchor {
  analysis::OpId creation;
  const FunctionContext& owner;
};
struct ClassCaptureParent {
  CaptureTree tree;
  analysis::OpId creation;
};
// Borrow the unchanged final parent whose structure traversal checked the
// composed ClassExpr's lexical references. Revisions/names/occurrence are
// rechecked per root; visibility is checked once in the parent traversal,
// never by replaying the whole parent for each member. No printer CFG inference.
struct ClassCaptureDestination {
  const FunctionTree& tree;
  ExprId expression;
};
enum class CaptureTreeError : std::uint8_t {
  kOwner, kRevision, kCreation, kCoverage, kCell, kTarget, kName,
  kOuterCapture, kWorkLimit, kResourceLimit
};
struct IncomingCaptureTree {
  // Borrowed only during synchronous construction; the child owns copied names
  // and typed symbol targets, never references to these parent arenas.
  const CaptureCells& cells;
  CaptureTree parent;
  std::optional<ClassCaptureAnchor> class_anchor;
  // Sealed occurrence, borrowed spelling: consume before the child/parent
  // capture check, so nested closures never alias a projected source cache.
  std::shared_ptr<const ClassInnerScopeProof> class_inner;
  std::u16string_view class_name;
  std::span<const CarriedCapture> carried{}; // This child's rows, borrowed during construction.
};
struct CarriedCaptures {
  std::vector<CarriedCapture> rows;
};
// Given the unchanged verified parent flow and creator-site cell proof,
// propagate only the carried bindings captured at this creation. Incoming
// lineage is accepted only from a previously checked parent edge. Local
// lineage is derived from the parent's actual renewal and binding products.
[[nodiscard]] std::variant<CarriedCaptures, CaptureTreeError> ProjectCarriedCaptures(
    const CaptureCells&, CaptureTree parent, FunctionOwnerId child, const ClassCaptureAnchor* = nullptr);
// Re-derive the handoff and compare the actual child alias and storage. Caller
// independently checks the raw creation and all resulting reads and writes.
[[nodiscard]] std::variant<TreeStorage, CaptureTreeError> VerifyCarriedCaptures(
    const CaptureCells&, CaptureTree parent, CaptureTree child, const ClassCaptureAnchor* = nullptr);

// A checked creator flow, not an allow flag: each requested store must own the
// real lexical declaration. Does not grant an activation proof to recovery.
[[nodiscard]] bool HasDeferredDeclaration(CaptureTree, CellId);
[[nodiscard]] std::variant<std::uint64_t, CaptureTreeError> VerifyDeferredCaptureTree(
    const CaptureCells&, CaptureTree, std::optional<std::size_t>* rejected = nullptr);
[[nodiscard]] std::variant<std::uint64_t, CaptureTreeError> VerifyClassCaptureAnchor(
    const CaptureCells& cells, CaptureTree parent, const ClassCaptureAnchor& anchor);
[[nodiscard]] std::variant<std::uint64_t, CaptureTreeError> VerifyClassCaptureDestination(
    const CaptureCells&, const FunctionTree& child, ClassCaptureDestination,
    const FunctionContext& owner);
// Connects a previously verified CaptureCells proof to actual parent/child
// syntax. No tree reconstruction or symbol-number agreement is assumed.
// O(captures + compared UTF-16 units), constant scratch. Caller admits both
// trees/flows and capture proof. This does not certify callable metadata,
// strictness, free globals, transitive writes or complete family ownership.
[[nodiscard]] std::variant<std::uint64_t, CaptureTreeError> VerifyCaptureTree(
    const CaptureCells& cells, CaptureTree parent, CaptureTree child, const ClassCaptureAnchor* class_anchor = nullptr);
}  // namespace abcd::source
#endif

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_INITIALIZATION_H_
#define ABCD_SOURCE_ARRAY_INITIALIZATION_H_
#include "expression_constants.h"
#include "abcd/source/evaluation_plan_cause.h"
#include "abcd/source/source_contract.h"
#include "member_update.h"
#include <functional>
namespace abcd::source {
struct EvaluationPlan;
struct LiteralPlan;
// Lazily borrow the field plan when an array operand contains an object
// construction. The caller owns the plan and shares the array's scratch quota.
using PrepareLiteralFields = std::function<const LiteralPlan&(
    std::span<const std::optional<analysis::OpId>>,
    std::span<const std::optional<std::uint32_t>>)>;
// A cursor is the end of a spread followed by a fixed number of own elements;
// absent spread means an absolute index. It is not an executable source value.
struct ArrayCursor {
  std::optional<analysis::OpId> spread;
  std::uint64_t offset = 0;
  bool operator==(const ArrayCursor&) const = default;
};
enum class ArrayStepKind : std::uint8_t { kElement, kSpread, kLength, kAdvance, kExtend, kOffsetSpread };
struct ArrayInitializationStep {
  analysis::OpId operation;
  ArrayStepKind kind;
  ArrayCursor before, after;
  std::optional<analysis::UseId> value;
  std::uint32_t elisions_before = 0;
  bool operator==(const ArrayInitializationStep&) const = default;
};
// Shared constant-index own-definition equation. Callers separately prove the
// allocation identity, private activation, operand order and catch state.
enum class ArrayIndexPlacement : std::uint8_t { kConsecutive, kElisions };
[[nodiscard]] std::variant<ArrayInitializationStep, ArrayInitializationError>
IndexedArrayElement(const analysis::ValueProgram&, analysis::OpId, ArrayCursor,
    ArrayIndexPlacement = ArrayIndexPlacement::kConsecutive);
// Original value occurrence of a construction event. Array ownership and
// cursor correspondence must be established before using it as a syntax edge.
[[nodiscard]] std::optional<analysis::UseId> ArrayInitializationOperand(
    const analysis::ValueProgram&, analysis::OpId);
// Ark RuntimeStOwnByIndex defines a data property. Once the caller proves
// a private fresh array, this valid own index has only resource failures.
[[nodiscard]] bool PrivateArrayIndexDefinition(const analysis::ValueProgram&, analysis::OpId);
struct ArrayInitialization {
  analysis::OpId allocation;
  std::uint32_t first, count, buffered;
  bool has_spread = false;
  // Conditional operands use a composed span rather than a linear corridor.
  // Only the outer allocation owns the count across the nested forest.
  bool composed = false;
  std::uint32_t selected_inputs = 0;
  std::uint32_t first_selection = 0;
  std::uint32_t trailing_elisions = 0;
  bool operator==(const ArrayInitialization&) const = default;
};
enum class ArrayLengthAccess : std::uint8_t { kNone, kRead, kWrite };
struct ArrayInitializationMetadata {
  std::vector<std::optional<std::uint32_t>> buffers;
  std::vector<ArrayLengthAccess> lengths;
  bool operator==(const ArrayInitializationMetadata&) const = default;
};
// Classify only original length accesses. The caller must separately prove
// the receiver identity and the array's private construction interval.
[[nodiscard]] ArrayLengthAccess ArrayLengthOperation(const analysis::ValueOp&,
    const ExpressionConstant&, std::span<const std::u16string> names);
// Dense constant-prefix length of each buffered array literal (OpId-indexed),
// decoded from the regional pool exactly as array initialization does.
[[nodiscard]] std::variant<std::vector<std::optional<std::uint32_t>>, ArrayInitializationError>
ArrayBufferCounts(const analysis::ValueProgram&, ExpressionConstants, std::span<const std::u16string> names);
struct ArrayInitializationPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  SourceContract contract;
  ArrayInitializationMetadata metadata;
  std::vector<ArrayInitialization> arrays;
  std::vector<ArrayInitializationStep> steps;
  // OpId -> allocation, including private length/cursor calculations.
  std::vector<std::optional<analysis::OpId>> owners;
  // Unique syntax consumers of late RHS expressions; guard peers retain their events.
  std::vector<std::optional<analysis::UseId>> nested;
  std::vector<std::optional<analysis::OpId>> guards;
  // Native updates share a single expression across all effect ports.
  std::vector<MemberMutationProof> mutations;
  std::vector<std::optional<std::size_t>> mutation_events;
  const MemberMutationProof* Mutation(analysis::OpId id) const {
    if (id.value >= mutation_events.size() || !mutation_events[id.value]) return nullptr;
    return &mutations.at(*mutation_events[id.value]);
  }
  // Original eager occurrence -> selected phi. Structural construction does
  // not place the selection. Phase composition seals every such occurrence
  // against its own join, original effect path and exceptional snapshots.
  std::vector<std::optional<analysis::ValueId>> selection_inputs;
  // The same occurrences in eager evaluation order, grouped by outer array.
  std::vector<analysis::UseId> selection_order;
  [[nodiscard]] std::span<const analysis::UseId> Selections(const ArrayInitialization& array) const {
    return std::span(selection_order).subspan(array.first_selection, array.selected_inputs);
  }
  // Late primitive copies replay as literals rather than reading a snapshot
  // that did not yet exist at allocation. OpId-indexed, empty if unused.
  std::vector<std::uint8_t> repeated_immediates;
  std::size_t allocated_bytes = 0, peak_bytes = 0;
  std::uint64_t work = 0;
};
// Common copy/phi identities and full-flow availability first; all-path effect
// successors then prove once-per-allocation execution across arbitrary CFG
// splits. One use census proves private identity and unobservable cursors.
// Constants/names are the adapter's original pool evidence, checked again at
// tree correspondence. Late RHS forests use the same eager expression shapes as literal operands;
// exact must-reach event successors prove each operand and commit in source order.
[[nodiscard]] std::variant<ArrayInitializationPlan, ArrayInitializationError>
BuildArrayInitializations(const analysis::ValueProgram&, SourceContract,
    ExpressionConstants, std::span<const std::u16string> names, const EvaluationPlan* phases = nullptr,
    EvaluationInputSite* failure = nullptr, const PrepareLiteralFields& fields = {});
// Structural check with supplied pool facts. Tree semantics must separately
// check those facts against resolved constants before using its placements.
[[nodiscard]] std::variant<std::uint64_t, ArrayInitializationError>
VerifyArrayInitializationStructure(const analysis::ValueProgram&, const ArrayInitializationPlan&, const EvaluationPlan* phases = nullptr);
// Compares the original buffer lengths and property names in place. The
// caller must already have checked the structure of this exact graph and plan.
[[nodiscard]] std::variant<std::uint64_t, ArrayInitializationError>
VerifyArrayInitializationMetadata(const analysis::ValueProgram&, const ArrayInitializationPlan&,
    SourceContract, ExpressionConstants, std::span<const std::u16string> names);
// Checks supplied step equations, coverage and use census against the original
// graph, without trusting owner/cursor/private annotations.
[[nodiscard]] std::variant<std::uint64_t, ArrayInitializationError>
VerifyArrayInitializations(const analysis::ValueProgram&, const ArrayInitializationPlan&,
    SourceContract, ExpressionConstants, std::span<const std::u16string> names, const EvaluationPlan* phases = nullptr);
}
#endif

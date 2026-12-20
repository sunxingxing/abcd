// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LITERAL_PLAN_H_
#define ABCD_SOURCE_LITERAL_PLAN_H_

#include "../analysis/value_operation.h"
#include "abcd/source/evaluation_plan_cause.h"
#include "abcd/analysis/value_ir.h"
#include <span>
#include "array_initialization.h"

namespace abcd::source {
inline bool IsComputedDataDefinition(const analysis::ValueOperation& operation) {
  const auto* write = std::get_if<analysis::ValueComputedOwnWrite>(&operation);
  // STOWNBYVALUE and DEFINEFIELDBYVALUE both define enumerable data
  // properties on a fresh ordinary object. Class receivers are separate.
  return write && (write->kind == analysis::OwnWriteKind::kDefineField ||
                   write->kind == analysis::OwnWriteKind::kStore) &&
      write->name_setting == analysis::PropertyNameSetting::kNone;
}
// A computed object-literal member: the name-setting store
// (STOWNBYVALUEWITHNAMESET) or a CreateDataProperty definition
// (DEFINEFIELDBYVALUE or STOWNBYVALUE). Literal planning proves each one's evaluation order.
inline bool IsComputedLiteralDefinition(const analysis::ValueOperation& operation) {
  const auto* own = std::get_if<analysis::ValueComputedOwnWrite>(&operation);
  return own && (own->name_setting == analysis::PropertyNameSetting::kPropertyKey ||
                 IsComputedDataDefinition(operation));
}
inline bool IsLiteralDefinition(const analysis::ValueOperation& operation) {
  return IsComputedLiteralDefinition(operation) ||
      analysis::IsValueOperation<analysis::ValueCopyProperties>(operation) ||
      analysis::IsValueOperation<analysis::ValueOwnWrite>(operation) ||
      analysis::IsValueOperation<analysis::ValueIndexedWrite>(operation);
}
struct EvaluationPlan;
struct CellEvaluation;
// Typed receiver sources in a freshly verified, simplified owner graph. The
// ABI snapshot and frame read retain their own origins; this predicate never
// equates their SSA identities, replays a frame read, or proves a derived/arrow
// receiver initialized. Frame reads need the original Language-domain proof.
inline bool IsReceiverOperand(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand) {
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  if (!value || value->value >= graph.values.size()) return false;
  const auto& definition = graph.values[value->value];
  if (definition.life != analysis::ValueLife::kLive || !definition.domain.IsLanguage()) return false;
  if (const auto* entry = std::get_if<analysis::EntryDefinition>(&definition.origin))
    return std::holds_alternative<analysis::ReceiverEntry>(*entry);
  const auto* origin = std::get_if<analysis::OpResult>(&definition.origin);
  if (!origin || origin->op.value >= graph.ops.size()) return false;
  const auto& producer = graph.ops[origin->op.value];
  return producer.life == analysis::ValueLife::kLive && producer.result == *value &&
      analysis::IsValueOperation<analysis::ValueFrameThis>(producer.operation);
}
// The initialized receiver identity is the same in ordinary and phased IR.
// The surrounding tree still proves evaluation order, exceptional dispatch
// and placement in a class field destination.
inline bool IsReceiverField(const analysis::ValueProgram& graph, const analysis::ValueOp& op,
    std::span<const analysis::ValueId> aliases = {}) {
  const auto* field = std::get_if<analysis::ValueOwnWrite>(&op.operation);
  const auto* private_field = std::get_if<analysis::ValuePrivateField>(&op.operation);
  const auto* computed = std::get_if<analysis::ValueComputedOwnWrite>(&op.operation);
  const bool definition = (computed && computed->kind == analysis::OwnWriteKind::kDefineField &&
      computed->name_setting == analysis::PropertyNameSetting::kNone) ||
      (field && field->kind == analysis::OwnWriteKind::kDefineField) ||
      (private_field && private_field->action == analysis::PrivateFieldAction::kDefine);
  if (!definition || op.use_count != (computed ? 3 : 2) || op.first_use.value >= graph.uses.size()) return false;
  const auto& base = graph.uses[op.first_use.value];
  if (base.role != analysis::OperandRole::kBase) return false;
  const auto* value = std::get_if<analysis::ValueId>(&base.operand);
  return value && IsReceiverOperand(graph, aliases.empty() ? base.operand : analysis::ValueOperand{aliases[value->value]});
}
enum class LiteralForm : std::uint8_t { kExpression, kStatements };
struct ObjectInit {
  analysis::OpId allocation;
  std::uint32_t first;
  std::uint32_t count;
  LiteralForm form = LiteralForm::kExpression;
  // Staged indexed, computed and copied definitions need a native aggregate.
  // VerifyLiterals checks this fact against the original member interval.
  bool requires_native = false;
  // Original indexed own commits, not permission for source indexed Set.
  // A complete native selection/aggregate projection is required to publish.
  std::optional<std::uint32_t> indexed_first;
};
struct LiteralPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::optional<ArrayInitializationPlan> arrays;
  std::vector<ObjectInit> objects;  // Sorted by allocation identity.
  std::vector<analysis::OpId> definitions;
  // Same order as definitions. A later verification must not silently
  // exchange a naming store for an otherwise valid data definition.
  std::vector<bool> names_value;
  std::vector<ArrayInitializationStep> indexed_commits;
  std::vector<std::uint8_t> staged;
  // Buffered array literal constant-prefix lengths (OpId-indexed; empty when
  // none are staged). A staged array's first late definition continues there.
  std::vector<std::optional<std::uint32_t>> buffers;
  // Per nested allocation/value expression, the unique immediate consumer use.
  // Operand trees preserve initialization/operand/property order; module guards are paired. Empty
  // for roots. Normal blocks or unique phase corridors retain unobserved
  // nesting; phased effects also retain dispatch and staged catch values.
  std::vector<std::optional<analysis::UseId>> nested;
  // OpId-indexed. A shared immediate copy expands to the same primitive at
  // every source read. Its original operation remains an elision anchor.
  std::vector<std::uint8_t> repeated_immediates;
  // OpId-indexed, allocated only when reordering a computed property's
  // key conversion would be observable. Verification rederives every entry.
  std::vector<std::uint8_t> late_computed_keys;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
[[nodiscard]] inline bool IsProjectedComputedObjectMethod(const analysis::ValueProgram& graph,
    std::span<const std::optional<analysis::OpId>> owners, std::size_t operation) {
  if (owners.empty() || !owners[operation]) return false;
  const auto* write = std::get_if<analysis::ValueComputedOwnWrite>(&graph.ops[operation].operation);
  return write && write->name_setting == analysis::PropertyNameSetting::kPropertyKey &&
      analysis::IsValueOperation<analysis::ValueObjectAllocation>(graph.ops[owners[operation]->value].operation);
}
[[nodiscard]] std::optional<analysis::ValueOperand> RepeatedLiteralOperand(
    const analysis::ValueProgram&, const LiteralPlan*, const analysis::ValueOperand&);
inline bool IsStagedLiteral(const LiteralPlan* plan, analysis::OpId id) {
  return plan && id.value < plan->staged.size() && plan->staged[id.value];
}
// Keep all already available key and value operands in the native literal's
// schedule. Staged definitions still have their ordinary statement operands.
void PinLiteralFieldOperands(const analysis::ValueProgram&, const EvaluationPlan&,
    std::span<std::uint8_t> pinned);
// The array's exact-use and effect replay can publish a staged object's
// definitions inside the containing array. Staged indexed arrays keep their
// own cursor proof. Staged field discovery itself does not change.
[[nodiscard]] bool ArrayOwnsStagedObject(const LiteralPlan&, const ObjectInit&);
[[nodiscard]] bool ArrayOwnsStagedField(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId);
inline bool HasLateComputedKey(const LiteralPlan* plan, analysis::OpId id) {
  return plan && id.value < plan->late_computed_keys.size() &&
      plan->late_computed_keys[id.value];
}

// Initial domain: fresh ordinary object with named definitions, or fresh array
// with dense indexed definitions 0..N-1, or increasing buffered-array writes,
// with available RHSs across normal CFGs, or late owned trees in a local/phase
// interval. Shared all-path effect identities prove normal available-RHS
// execution count/order; exact copy/phi aliases retain identity. The local late
// interval is an implementation gap, not a language invariant.
// Buffered extent/gaps are checked with constants;
// no observation until initialization completes. RHS snapshots precede allocation;
// owned late reads/calls/constructions/closures preserve operand and property effect order. A member
// call's duplicate receiver wire use is consumed by its exact callee Reference;
// CallPlan and tree operand verification independently check that pairing.
// A closure retains its creation environment and child/capture obligations;
// literal ownership neither executes its body nor proves its cells immutable.
// Named name-setting definitions require a uniquely owned fresh creation after
// allocation; their anonymous runtime name is checked with the real child tree.
// Only those obligations seed class-heritage/prototype composition. An absent
// heritage consumes the closed Hole protocol, never a fabricated JS value.
// Staged buffered objects instead preserve allocation and write sites in a normal
// DAG, or a verified activation-local acyclic unfinished region in a cyclic CFG.
// No escape precedes the final write; tree construction independently proves
// every assigned key already denotes a writable own buffer data property.
// module_guards must be the unchanged IndexModuleEvaluations peer index;
// standalone calls without it cannot fold late guarded module reads.
// Projected member owners come from independently checked class/object
// installation proofs (ProjectClassMembers / ProjectEvaluationMembers). They
// exclude those member events from ordinary data-property literal ownership.
// receiver_guards is the unchanged derived/captured receiver protocol proof.
// Only its initialized checks can lie inside a native initializer interval;
// the caller independently discharges their receiver origins and keeps PC anchors.
// cells carries the common completed-store/owner proof. Both construction and
// verification freshly check it before ignoring initialized checks in use/effect
// censuses. A Language domain or caller placement alone is insufficient.
// Direct receiver fields stay ordered statement roots and are excluded from
// literal ownership. Not AST/publication permission: preserve snapshots and sites.
[[nodiscard]] std::variant<LiteralPlan, LiteralError> BuildLiteralPlan(
    const analysis::ValueProgram& graph,
    std::span<const std::optional<analysis::OpId>> module_guards = {},
    std::span<const std::optional<analysis::OpId>> class_projection = {},
    std::span<const analysis::OpId> receiver_guards = {},
    const CellEvaluation* cells = nullptr, EvaluationInputSite* failure = nullptr,
    SourceContract contract = kSourceContract,
    std::span<const std::optional<std::uint32_t>> buffers = {});
// Checks supplied groups against use chains and fresh flow, without regrouping.
[[nodiscard]] std::variant<std::uint64_t, LiteralError> VerifyLiteralPlan(
    const analysis::ValueProgram& graph, const LiteralPlan& plan,
    std::span<const std::optional<analysis::OpId>> module_guards = {},
    std::span<const std::optional<analysis::OpId>> class_projection = {},
    std::span<const analysis::OpId> receiver_guards = {},
    const CellEvaluation* cells = nullptr, EvaluationInputSite* failure = nullptr,
    SourceContract contract = kSourceContract);
// Same initializer model across unique normal phase corridors. The original
// phase graph stays intact; copy aliases must have their independent proof.
// No observations (including exceptional snapshots) before the last define,
// RHS snapshots precede allocation; checked single-consumer nesting retains
// operand/property order and the outer allocation's catch-copy sources. A
// nonthrowing allocation instead anchors to its first real throwing initializer,
// only without catch staging. TreeFlow separately discharges original lexical
// try/handler ownership using independently observed AST expression scopes.
// Publication additionally requires the versioned resource-exhaustion exclusion.
// module_guards has the same checked-index contract as the normal-flow API;
// evaluation construction and verification each supply their own fresh index.
[[nodiscard]] std::variant<LiteralPlan, LiteralError> BuildPhasedLiteralPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    std::span<const std::optional<analysis::OpId>> module_guards = {},
    std::span<const std::optional<analysis::OpId>> projected = {}, EvaluationInputSite* failure = nullptr,
    std::span<const std::optional<std::uint32_t>> buffers = {});
[[nodiscard]] std::variant<std::uint64_t, LiteralError> VerifyPhasedLiteralPlan(
    const analysis::ValueProgram& graph, const LiteralPlan& plan,
    const EvaluationPlan& evaluation,
    std::span<const std::optional<analysis::OpId>> module_guards = {},
    std::span<const std::optional<analysis::OpId>> projected = {}, EvaluationInputSite* failure = nullptr);
}  // namespace abcd::source
#endif

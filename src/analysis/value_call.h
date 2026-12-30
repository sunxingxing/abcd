// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_CALL_H_
#define ABCD_ANALYSIS_VALUE_CALL_H_

#include "abcd/analysis/operation_effects.h"
#include "abcd/analysis/value_ir.h"
#include "abcd/ir/call_view.h"
#include "invocation_form.h"

#include <array>
#include <span>

namespace abcd::analysis {
// Expected occurrences after lifting. Only the role prefix has static
// storage. Neither a frame argument list nor a spread array is expanded.
struct ValueCallLayout {
  std::span<const OperandRole> prefix;
  std::uint32_t arguments;
  // Forwarding has a single protocol input and no explicit arguments.
  // Other constructor reads have the same role but carry ordinary values.
  ReadPurpose purpose = ReadPurpose::kOperand;

  static constexpr std::array callee{OperandRole::kCallee};
  static constexpr std::array receiver{OperandRole::kCallee, OperandRole::kReceiver};
  static constexpr std::array constructor{OperandRole::kConstructor};
  static constexpr std::array aggregate{OperandRole::kConstructor, OperandRole::kInput};

  static constexpr std::optional<ValueCallLayout> For(const ValueInvoke& op) {
    switch (op.receiver) {
      case InvokeReceiver::kUndefined:
        if (!ValidOrdinaryForm(op.range_semantics, op.form)) return {};
        return ValueCallLayout{callee, op.arguments};
      case InvokeReceiver::kExplicit:
        if (!ValidReceiverForm(op.form, op.arguments, op.range_semantics)) return {};
        return ValueCallLayout{receiver, op.arguments};
    }
    return {};
  }
  static constexpr std::optional<ValueCallLayout> For(const ValueConstruct& op) {
    return ValueCallLayout{constructor, op.arguments};
  }
  static constexpr std::optional<ValueCallLayout> For(const ValueConstructApply&) {
    return ValueCallLayout{aggregate, 0};
  }
  static constexpr std::optional<ValueCallLayout> For(const ValueSuperSpread&) {
    return ValueCallLayout{aggregate, 0};
  }
  static constexpr std::optional<ValueCallLayout> For(const ValueSuperCall& op) {
    if (op.source == SuperArgumentSource::kInvocationFrame) {
      if (op.arguments || op.cache_slot || op.callee != SuperCalleeSource::kInvocationFunction)
        return {};
      return ValueCallLayout{constructor, 0, ReadPurpose::kProtocol};
    }
    if (op.source != SuperArgumentSource::kExplicit) return {};
    switch (op.callee) {
      case SuperCalleeSource::kInvocationFunction: return ValueCallLayout{{}, op.arguments};
      case SuperCalleeSource::kAccumulator: return ValueCallLayout{constructor, op.arguments};
    }
    return {};
  }
  constexpr ir::TargetSource TargetKind() const {
    return prefix.empty() ? ir::TargetSource::kImplicit : ir::TargetSource::kIndirect;
  }
};

inline bool MatchesCallRead(const OperandUse& use, std::size_t site, std::uint32_t ordinal) {
  return use.input && use.input->site.value == site && use.input->ordinal == ordinal;
}

inline std::optional<InputSiteId> ImportedCallSite(const ValueProgram& graph, OpId owner) {
  if (owner.value >= graph.ops.size()) return {};
  const auto origin = graph.ops[owner.value].origin.value;
  if (origin >= graph.origins.size()) return {};
  const auto site = graph.origins[origin].site;
  // Projections can omit the reverse table. If retained it must agree.
  if (!graph.input.sites.empty() &&
      (site.value >= graph.input.sites.size() || graph.input.sites[site.value] != owner)) return {};
  return site;
}

// Borrowed from a single ValueProgram revision. SSA substitution can break
// register ranges, even for two adjacent occurrences of the same value.
struct ValueCallInputs {
  std::span<const OperandUse> uses;
  OpId owner;
  ValueCallLayout layout;
  std::optional<InputSiteId> imported_site;
  std::uint32_t Count() const { return static_cast<std::uint32_t>(uses.size()); }
  static constexpr std::uint32_t UnitStrideSuffix() { return 0; }
  static bool IsTarget(const OperandUse& use) {
    return use.role == OperandRole::kCallee || use.role == OperandRole::kConstructor;
  }
  ir::TargetSource TargetKind() const {
    return !uses.empty() && IsTarget(uses.front()) ?
        ir::TargetSource::kIndirect : ir::TargetSource::kImplicit;
  }
  const OperandUse* At(std::uint32_t index) const {
    if (index >= uses.size()) return {};
    const auto& use = uses[index];
    const auto* op = std::get_if<OpId>(&use.owner);
    if (!op || *op != owner || use.incoming || use.life != ValueLife::kLive) return {};
    const auto expected = index < layout.prefix.size() ? layout.prefix[index] : OperandRole::kArgument;
    if (use.role != expected || use.purpose != layout.purpose ||
        (imported_site && !MatchesCallRead(use, imported_site->value, index))) return {};
    return &use;
  }
};

using ValueCallView = ir::CallView<ValueCallInputs, LanguagePhase>;

// Synthetic calls can have no input table. Once a call carries source
// reads, every occurrence must belong to that same original invocation.
inline bool MatchesCallOccurrence(const ValueProgram& graph, const OperandUse& use,
                                  std::uint32_t ordinal) {
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || owner->value >= graph.ops.size() || use.incoming || use.life != ValueLife::kLive)
    return false;
  const auto& op = graph.ops[owner->value];
  const std::size_t first = op.first_use.value;
  if (ordinal >= op.use_count || first >= graph.uses.size() || ordinal >= graph.uses.size() - first ||
      &graph.uses[first + ordinal] != &use) return false;
  if (op.operand_provenance == OperandProvenance::kImported) {
    const auto site = ImportedCallSite(graph, *owner);
    return site && MatchesCallRead(use, site->value, ordinal);
  }
  if (!graph.uses[first].input) return !use.input;
  return op.origin.value < graph.origins.size() &&
         MatchesCallRead(use, graph.origins[op.origin.value].site.value, ordinal);
}

// A retained call has one input record per original read. Equal SSA
// values do not authorize exchanging occurrences or borrowing a Phi input.
inline bool MatchesRetainedReads(const ValueCallView& view, std::size_t site) {
  const auto imported = view.inputs.imported_site;
  if (imported && imported->value != site) return false;
  return view.MatchReads(view.inputs.Count(), [site, imported](std::uint32_t ordinal, const OperandUse& use) {
    // At already checked each imported occurrence against this site.
    return imported || MatchesCallRead(use, site, ordinal);
  });
}

// Site coordinates are local operation and origin table IDs, never PCs.
template<class Operation>
std::optional<ValueCallView> ProjectValueCall(const ValueProgram& graph, OpId id) {
  if (id.value >= graph.ops.size()) return {};
  const auto& op = graph.ops[id.value];
  const auto* call = std::get_if<Operation>(&op.operation);
  if (!call || op.life != ValueLife::kLive) return {};
  const auto layout = ValueCallLayout::For(*call);
  const auto first = op.first_use.value;
  if (!layout || first > graph.uses.size() || op.use_count > graph.uses.size() - first ||
      layout->prefix.size() + std::uint64_t{layout->arguments} != op.use_count) return {};
  std::optional<InputSiteId> input;
  if (op.operand_provenance == OperandProvenance::kImported) {
    input = ImportedCallSite(graph, id);
    if (!input) return {};
  }
  return ValueCallView{{id.value, op.origin.value}, layout->TargetKind(), ir::CallTransfer::kOrdinary,
                       {std::span(graph.uses).subspan(first, op.use_count), id, *layout, input}, ProjectEffects(op)};
}
}  // namespace abcd::analysis
#endif

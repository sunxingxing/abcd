// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_CALL_H_
#define ABCD_ANALYSIS_VALUE_CALL_H_

#include "abcd/analysis/operation_effects.h"
#include "abcd/analysis/value_ir.h"
#include "abcd/ir/call_view.h"
#include "invocation_form.h"
#include "invocation_effects.h"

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

// A valid synthetic call may have no retained reads. This is distinct
// from failing to resolve the source of a call that claims such reads.
struct CallReadOrigin {
  std::optional<InputSiteId> site;

  bool Matches(const OperandUse& use, std::uint32_t ordinal) const {
    if (!site) return !use.input;
    return use.input && use.input->site == *site && use.input->ordinal == ordinal;
  }
};

// Imported invocations retain their original phase obligations. A rewrite
// must not silently turn a possible user call into an inert operation.
inline bool MatchesImportedInvocation(const ValueOp& op) {
  using Effects = InvocationEffects;
  if (const auto* invoke = std::get_if<ValueInvoke>(&op.operation))
    return Effects::Arguments(invoke->form).MatchesPhases(op);
  if (std::get_if<ValueConstruct>(&op.operation)) return Effects::Plain().MatchesPhases(op);
  if (const auto* super = std::get_if<ValueSuperCall>(&op.operation))
    return (super->source == SuperArgumentSource::kInvocationFrame ?
            Effects::Forwarded() : Effects::Expanded()).MatchesPhases(op);
  return (std::get_if<ValueConstructApply>(&op.operation) || std::get_if<ValueSuperSpread>(&op.operation)) &&
         Effects::Expanded().MatchesPhases(op);
}

inline std::optional<CallReadOrigin> ResolveCallReads(const ValueProgram& graph, OpId owner) {
  if (owner.value >= graph.ops.size()) return {};
  const auto& op = graph.ops[owner.value];
  const auto first = op.first_use.value;
  if (op.life != ValueLife::kLive || first > graph.uses.size() ||
      op.use_count > graph.uses.size() - first) return {};
  const auto* origin = op.origin.value < graph.origins.size() ? &graph.origins[op.origin.value] : nullptr;
  // Check the independent owner before consulting the first occurrence.
  // A rewrite may share a site, but cannot be its imported operation.
  if (origin && !graph.input.sites.empty()) {
    const auto site = origin->site.value;
    const bool owns = site < graph.input.sites.size() && graph.input.sites[site] == owner;
    if (owns != (op.operand_provenance == OperandProvenance::kImported)) return {};
  }
  switch (op.operand_provenance) {
    case OperandProvenance::kSynthetic:
      if (op.use_count ? !graph.uses[first].input : !origin) return CallReadOrigin{};
      break;
    case OperandProvenance::kImported:
      if (!MatchesImportedInvocation(op)) return {};
      break;
    default: return {};
  }
  // Even a zero-argument invocation needs a surviving evaluation point
  // before it can claim retained reads.
  if (!origin || origin->disposition != OriginDisposition::kRetained) return {};
  return CallReadOrigin{origin->site};
}

// Borrowed from a single ValueProgram revision. SSA substitution can break
// register ranges, even for two adjacent occurrences of the same value.
struct ValueCallInputs {
  std::span<const OperandUse> uses;
  OpId owner;
  ValueCallLayout layout;
  CallReadOrigin origin;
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
        !origin.Matches(use, index)) return {};
    return &use;
  }
};

using ValueCallView = ir::CallView<ValueCallInputs, LanguagePhase>;

// Synthetic calls can have no input table. Once a call carries source
// reads, every occurrence must belong to that same original invocation.
inline bool MatchesCallOccurrence(const ValueProgram& graph, const OperandUse& use,
                                  std::uint32_t ordinal) {
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || use.incoming || use.life != ValueLife::kLive) return false;
  const auto origin = ResolveCallReads(graph, *owner);
  if (!origin) return false;
  const auto& op = graph.ops[owner->value];
  const std::size_t first = op.first_use.value;
  return ordinal < op.use_count && &graph.uses[first + ordinal] == &use &&
         origin->Matches(use, ordinal);
}

// A retained call has one input record per original read. Equal SSA
// values do not authorize exchanging occurrences or borrowing a Phi input.
inline bool MatchesRetainedReads(const ValueCallView& view, std::size_t site) {
  const auto retained = view.inputs.origin.site;
  return retained && retained->value == site &&
         view.MatchReads(view.inputs.Count(), [](auto, const OperandUse&) { return true; });
}

// Site coordinates are local operation and origin table IDs, never PCs.
template<class Operation>
std::optional<ValueCallView> ProjectValueCall(const ValueProgram& graph, OpId id) {
  const auto origin = ResolveCallReads(graph, id);
  if (!origin) return {};
  const auto& op = graph.ops[id.value];
  const auto* call = std::get_if<Operation>(&op.operation);
  if (!call) return {};
  const auto layout = ValueCallLayout::For(*call);
  const auto first = op.first_use.value;
  if (!layout || layout->prefix.size() + std::uint64_t{layout->arguments} != op.use_count) return {};
  return ValueCallView{{id.value, op.origin.value}, layout->TargetKind(), ir::CallTransfer::kOrdinary,
                       {std::span(graph.uses).subspan(first, op.use_count), id, *layout, *origin}, ProjectEffects(op)};
}
}  // namespace abcd::analysis
#endif

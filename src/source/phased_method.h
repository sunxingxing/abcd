// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_METHOD_H_
#define ABCD_SOURCE_PHASED_METHOD_H_

#include "phased_body.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/environment_renewal.h"

namespace abcd::source {
struct PrefixCaptureBinding;
struct GuardedFrameStore {
  PhasedCaptureGap gap;
  FrameWriteAssumption write;
};
// Check the same guarded path for both an access beyond the module
// chain and a choice between two real captured cells. A guard proves
// neither the alternate cell's capacity nor its initialized state.
inline std::optional<GuardedFrameStore> CheckGuardedFrameStore(const analysis::ExceptionFlow& flow,
    const analysis::EnvironmentCaptureTransitions& paths, std::size_t index,
    analysis::EntryFrameCount entry, analysis::ExceptionNodeId observed, std::vector<unsigned char>& incoming) {
  using namespace analysis;
  if (!paths.exact || entry.coverage != EntryFrameCoverage::kModuleChain || !index ||
      index >= paths.sites.size()) return {};
  const auto& read = paths.sites[index - 1];
  const auto& write = paths.sites[index];
  if (read.phase != observed || flow.nodes[observed.value].phase != ExceptionPhase::kBefore ||
      flow.nodes[write.phase.value].phase != ExceptionPhase::kBefore) return {};
  const auto& input = flow.instructions[flow.nodes[observed.value].instruction.value];
  const auto* load = std::get_if<LexicalLoad>(&input.operation);
  const auto* store = std::get_if<LexicalStore>(
      &flow.instructions[flow.nodes[write.phase.value].instruction.value].operation);
  if (!load || !store || load->address.depth != store->address.depth ||
      load->address.slot != store->address.slot || !std::holds_alternative<Accumulator>(store->value)) return {};
  const auto matches = [](const auto& lhs, const auto& rhs) {
    return lhs.Fixed() && rhs.Fixed() && lhs.chain.locals == rhs.chain.locals &&
        lhs.chain.outer.value == rhs.chain.outer.value;
  };
  if (!matches(read.before_transition, write.before_transition) ||
      !matches(read.after_transition, write.after_transition)) return {};
  const auto depth = load->address.depth.value;
  const auto ordinary = read.before_transition.chain;
  const auto alternate = read.after_transition.chain;
  if (depth < ordinary.locals || depth < alternate.locals) return {};
  const auto from = std::uint64_t{ordinary.outer.value} + depth - ordinary.locals;
  const auto to = std::uint64_t{alternate.outer.value} + depth - alternate.locals;
  if (from >= to || to > entry.value) return {};

  // Count incoming arcs once per immutable replay. No branch or catch
  // may bypass the guard, even if several assignments need checking.
  if (incoming.empty()) {
    incoming.resize(flow.nodes.size());
    for (const auto& node : flow.nodes) {
      for (unsigned i = 0; i < node.successor_count; ++i) {
        auto& count = incoming[node.successors[i].target.value];
        if (count < 2) ++count;
      }
    }
  }
  bool guarded = false, reloaded = false;
  auto cursor = observed;
  for (std::size_t steps = 0; steps < flow.nodes.size(); ++steps) {
    const auto& node = flow.nodes[cursor.value];
    std::optional<ExceptionNodeId> next;
    for (unsigned i = 0; i < node.successor_count; ++i) {
      const auto& arc = node.successors[i];
      if (arc.kind == ExceptionArcKind::kException) continue;
      if (next || arc.kind == ExceptionArcKind::kTaken) return {};
      next = arc.target;
    }
    if (!next || !next->value || incoming[next->value] != 1) return {};
    cursor = *next;
    if (cursor == write.phase) {
      if (!reloaded) return {};
      const auto& output = flow.instructions[flow.nodes[write.phase.value].instruction.value];
      return GuardedFrameStore{{input.origin.value_or(input.pc), input.pc, load->address,
          PhasedCaptureGapKind::kFrameSelection, {}, true},
          {output.origin.value_or(output.pc), load->address.slot,
           {static_cast<std::uint32_t>(from)}, {static_cast<std::uint32_t>(to)}}};
    }
    const auto& target = flow.nodes[cursor.value];
    if (target.phase == ExceptionPhase::kCommit) continue;
    if (target.phase != ExceptionPhase::kBefore) return {};
    const auto& op = flow.instructions[target.instruction.value].operation;
    if (!guarded && AccumulatorGuard(std::get_if<HoleGuard>(&op))) {
      guarded = true;
      continue;
    }
    const auto* copy = std::get_if<ScalarAssignment>(&op);
    if (AccumulatorCopy(copy)) continue;
    const auto* value = copy ? std::get_if<ScalarValue>(&copy->expression) : nullptr;
    if (!guarded || !value || copy->completion != CompletionEffect::kNormal ||
        !std::holds_alternative<Accumulator>(copy->destination) ||
        !std::holds_alternative<abc::RegisterId>(*value)) return {};
    reloaded = true;
  }
  return {};
}

inline bool MeasuredFrameWrite(const FrameWriteAssumption& write, analysis::EntryFrameCount entry,
    const CapturedRangeLookup& lookup) {
  if (!lookup || entry.coverage != analysis::EntryFrameCoverage::kModuleChain ||
      write.ordinary >= write.alternate || write.alternate.value >= entry.value) return false;
  for (const auto depth : {write.ordinary, write.alternate}) {
    const auto range = lookup(write.pc, {depth, write.slot});
    if (!range || range->pc != write.pc || range->slot != write.slot || write.slot.value >= range->slots)
      return false;
  }
  return true;
}

// A selector for reads cannot redirect a write. For the ordinary-frame
// approximation, publish the entire set only after all affected guarded
// stores are bound to their ordinary cells and both capacities are known.
inline std::optional<PhasedCaptureGap> GuardedModuleStoreGap(const analysis::ExceptionFlow& flow,
    const analysis::EnvironmentCaptureTransitions& paths, std::size_t index,
    analysis::EntryFrameCount entry, analysis::ExceptionNodeId observed,
    std::span<const analysis::EnvironmentFrameObservation> observations = {},
    const analysis::EnvironmentTopologyView* topology = nullptr, const CapturedRangeLookup& lookup = {},
    std::vector<FrameWriteAssumption>* assumed = nullptr) {
  using namespace analysis;
  std::vector<unsigned char> incoming;
  auto checked = CheckGuardedFrameStore(flow, paths, index, entry, observed, incoming);
  if (!checked) return {};
  if (checked->write.alternate.value == entry.value) return checked->gap;
  if (!assumed || !topology || observations.size() != paths.sites.size()) return {};
  const auto first = checked->gap;
  std::vector<FrameWriteAssumption> writes;
  for (auto i = index; i < paths.sites.size(); ++i) {
    const auto& path = paths.sites[i];
    if (!path.after_transition.Witness()) continue;
    const auto* access = std::get_if<EnvironmentFrameCellAccess>(&observations[i].operation);
    if (!access || observations[i].phase != path.phase) return {};  // Includes new closures.
    if (access->kind == EnvironmentFrameAccessKind::kRead) continue;
    if (access->kind != EnvironmentFrameAccessKind::kWrite) return {};
    if (i != index) checked = CheckGuardedFrameStore(flow, paths, i, entry, paths.sites[i - 1].phase, incoming);
    if (!checked || !MeasuredFrameWrite(checked->write, entry, lookup)) return {};
    const auto parent = topology->before[path.phase.value];
    if (!parent) return {};
    const auto resolution = topology->environments->Resolve(*parent, access->address);
    const auto* target = std::get_if<LexicalBinding>(&resolution);
    if (!target || target->environment != EnvironmentRef{checked->write.ordinary} ||
        target->slot != checked->write.slot) return {};
    writes.push_back(checked->write);
  }
  if (writes.empty()) return {};
  *assumed = std::move(writes);
  return first;
}

// The caller has replayed both paths to the first differing read. Ask the
// same creator family that bound the closure about this one shifted slot.
// No creator walk is needed for a store or an unresolved loader boundary.
inline std::optional<PhasedCaptureGap> ShiftedCaptureGap(
    const analysis::SemanticInstruction& instruction, analysis::LexicalAddress address,
    analysis::CapturedDepth ordinary, std::uint64_t shifted, analysis::EntryFrameCount entry,
    const CapturedRangeLookup& lookup) {
  if (!lookup || entry.coverage != analysis::EntryFrameCoverage::kModuleChain ||
      shifted <= ordinary.value || shifted >= entry.value) return {};
  const auto* load = std::get_if<analysis::LexicalLoad>(&instruction.operation);
  if (!load || load->address.depth != address.depth || load->address.slot != address.slot) return {};
  const auto pc = instruction.origin.value_or(instruction.pc);
  const auto range = lookup(pc, {{static_cast<std::uint32_t>(shifted)}, address.slot});
  if (!range || range->pc != pc || range->slot != address.slot || range->slot.value < range->slots)
    return {};
  return PhasedCaptureGap{pc, instruction.pc, address, PhasedCaptureGapKind::kFrameSelection, range, true};
}
[[nodiscard]] bool ReadOnlyCloseContinuation(const analysis::ExceptionFlow&,
    std::span<const FrameCloseArrival>, std::span<const analysis::EnvironmentFrameObservation>);
// A failed close-only projection can admit the ordinary frame for a
// closure only as a measured slot-range approximation. A depth conflict
// alone is insufficient, as is capacity evidence for another invocation.
inline bool MeasuredClosureSlotGap(const PhasedCaptureGap& gap, abc::EntityOffset method,
                                   analysis::EntryFrameCoverage coverage) {
  const auto& evidence = gap.slot_range;
  return coverage == analysis::EntryFrameCoverage::kModuleChain &&
      gap.kind == PhasedCaptureGapKind::kSlotRange && evidence &&
      evidence->creator == method && evidence->pc == gap.pc &&
      evidence->slot.value == gap.address.slot.value && evidence->slot.value >= evidence->slots;
}
// Immutable owner for original phase analyses and their working control/value
// products. Views are assembled on demand: moving this owner never leaves
// references into moved stack objects. Same-file selection/body is a caller
// prerequisite; constants, ABI, captures and publication remain downstream.
class PhasedMethod {
 public:
  PhasedMethod(PhasedMethod&&) noexcept;
  PhasedMethod& operator=(PhasedMethod&&) noexcept;
  ~PhasedMethod();
  [[nodiscard]] static std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> Build(
      const FunctionContext& context, const abc::MethodBody& body, const PhasedModuleBinding* modules = nullptr,
      std::span<const analysis::AwaitSite> awaits = {},
      std::span<const abc::CodeOffset> source_pcs = {},
      std::span<const analysis::YieldSite> yields = {},
      std::optional<abc::CodeOffset> generator_invocation_end = {},
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      std::span<const PrefixCaptureBinding> prefix = {});
  // Missing child ownership still rejects; staged discovery cannot publish.
  [[nodiscard]] static std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> Evaluate(
      PhasedBody body);
  const analysis::ValueProgram& Graph() const;
  const EvaluationPlan& Evaluation() const;
  const ControlPlan& Control() const;
  const ModuleAliases* Modules() const;
  ExceptionTreeInput TreeInput(const abc::MethodBody& body) const;
 private:
  static std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> Evaluate(
      PhasedBody body, IncomingCells incoming);
  struct Storage;
  explicit PhasedMethod(std::unique_ptr<const Storage> storage);
  std::unique_ptr<const Storage> storage_;
};
}  // namespace abcd::source
#endif

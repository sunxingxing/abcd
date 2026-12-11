// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_result_stages.h"

#include "evaluation_aliases.h"
#include "evaluation_plan.h"
#include "flow_definitions.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "flow_definition_index.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using namespace analysis;
void Need(bool ok) { RequireTree(ok, TreeStructureError::kOwnership); }
template<class T> void Reserve(std::vector<T>& rows, std::size_t count, TreeCheckBudget& budget) {
  budget.Admit(count, sizeof(T)); rows.reserve(count);
  budget.Admit(rows.capacity() - count, sizeof(T));
}
bool HasSourceResultCommit(const EvaluationPlan& plan, OpId producer) {
  // Native iteration evaluates the iterable or object, but does not expose
  // the original acquisition result or the private step/close results as
  // expressions. Keep copies from those commits in the before-throw plan.
  return !ForOfOperation(plan, producer) && !ForInOperation(plan, producer);
}
std::optional<ExceptionResultStage> SourceWrite(const ValueProgram& graph,
    const EvaluationPlan& plan, CatchSlotId slot, ValueId value, WorkBlockId entry) {
  Need(value.value < graph.values.size());
  const auto& definition = graph.values[value.value];
  if (const auto* incoming = std::get_if<EntryDefinition>(&definition.origin)) {
    if (std::holds_alternative<ParameterEntry>(*incoming) && definition.domain.IsLanguage())
      return ExceptionResultStage{slot, value, std::nullopt, entry};
    return {};
  }
  const auto* origin = std::get_if<OpResult>(&definition.origin);
  if (!origin || !origin->commit) return {};
  Need(origin->op.value < graph.ops.size() && origin->commit->value < graph.blocks.size());
  Need(graph.ops[origin->op.value].result == value &&
      graph.phases[origin->commit->value].phase == ExceptionPhase::kCommit &&
      graph.phases[origin->commit->value].operation == origin->op);
  if (!HasSourceResultCommit(plan, origin->op)) return {};
  return ExceptionResultStage{slot, value, origin->op, *origin->commit};
}
using SnapshotAliases = std::vector<std::optional<ValueId>>;
ValueOperand StageOperand(const EvaluationPlan& plan, const ValueOperand& operand,
    const SnapshotAliases& aliases) {
  const auto* value = std::get_if<ValueId>(&operand);
  if (value && !aliases.empty() && aliases[value->value])
    return ResolveEvaluationValue(plan, *aliases[value->value]);
  return operand;
}
SnapshotAliases NormalizeResultSnapshots(const ValueProgram& graph, const EvaluationPlan& plan,
    ExceptionSnapshotIndex& snapshots, TreeCheckBudget& budget) {
  for (const auto& module : plan.modules) {
    budget.Step();
    if (!module.pair.guard) continue;
    const auto read = module.pair.read.value, guard = module.pair.guard->value;
    Need(read < snapshots.operations.size() && guard < snapshots.operations.size());
    if (snapshots.operations[read] == snapshots.operations[guard]) continue;
    // A checked module read has one physical throw port. Spill copies at the
    // raw guard may name the same value after that port. Reuse the dominating
    // snapshot proof before assigning normal saves; reaching definitions must
    // still match the exact operand on every original throw path.
    auto checked = BuildCatchSnapshotAliases(graph, plan, budget.Remaining());
    if (const auto* error = std::get_if<EvaluationFailure>(&checked)) {
      if (*error == EvaluationError::kResourceLimit) throw TreeStructureError::kResourceLimit;
      if (*error == EvaluationError::kWorkLimit) throw TreeStructureError::kWorkLimit;
      throw TreeStructureError::kOwnership;
    }
    auto& proof = std::get<CatchSnapshotAliases>(checked);
    budget.Step(proof.work); budget.Admit(proof.checked_bytes, 1);
    budget.Release(proof.checked_bytes - proof.values.capacity() * sizeof(SnapshotAliases::value_type));
    if (!proof.values.empty()) for (auto& cell : snapshots.cells) {
      budget.Step(); cell.source = StageOperand(plan, cell.source, proof.values);
    }
    return std::move(proof.values);
  }
  return {};
}
ExceptionResultStages AnalyzeStages(const ValueProgram& graph,
    const EvaluationPlan& plan, WorkBlockId entry, TreeCheckBudget& budget,
    const ExceptionResultStages* proposal, SnapshotAliases& aliases,
    const ForOfEvaluationInput* iteration = nullptr) {
  ExceptionResultStages result{graph.revision, graph.cfg_revision, entry};
  if (!plan.exceptions) return result;
  Need(graph.phases.size() == graph.blocks.size() && entry.value < graph.blocks.size());
  auto snapshots = BuildExceptionSnapshotIndex(graph, plan, budget);
  aliases = NormalizeResultSnapshots(graph, plan, snapshots, budget);
  budget.Array(result.slots, plan.exceptions->slots.size());
  std::vector<ExceptionResultStage> writes;
  Reserve(writes, proposal ? proposal->writes.size() : snapshots.cells.size(), budget);
  for (const auto& cell : snapshots.cells) {
    budget.Step(); Need(cell.slot.value < result.slots.size());
    auto& status = result.slots[cell.slot.value];
    if (status == ExceptionResultStageStatus::kUnproven) continue;
    if (status == ExceptionResultStageStatus::kNoDemand) {
      if (iteration) {
        const auto& slot = plan.exceptions->slots[cell.slot.value];
        const auto& block = graph.blocks[slot.block.value];
        Need(block.edge_count == 1 && block.first_edge.value < iteration->regions.transfers.size());
        const auto* catch_edge = std::get_if<CatchTransfer>(&iteration->regions.transfers[block.first_edge.value]);
        Need(catch_edge && catch_edge->region.value < iteration->control.region_roles.size());
        // A private close handler has no source catch binding or commit.
        if (iteration->control.region_roles[catch_edge->region.value] != ExceptionRegionRole::kOrdinaryTry) {
          status = ExceptionResultStageStatus::kUnproven;
          continue;
        }
      }
      status = ExceptionResultStageStatus::kProven;
    }
    const auto* value = std::get_if<ValueId>(&cell.source);
    const auto write = value ? SourceWrite(graph, plan, cell.slot, *value, entry) : std::nullopt;
    if (!write) {
      status = ExceptionResultStageStatus::kUnproven;
      continue;
    }
    if (!proposal) writes.push_back(*write);
  }
  if (proposal) for (const auto& write : proposal->writes) {
    budget.Step(); Need(write.slot.value < result.slots.size() && write.value.value < graph.values.size());
    const auto source = SourceWrite(graph, plan, write.slot, write.value, entry);
    Need(source && source->producer == write.producer && source->commit == write.commit &&
        ResolveEvaluationValue(plan, write.value) == write.value);
    writes.push_back(write);
  }
  if (!proposal) {
    std::erase_if(writes, [&](const auto& write) {
      budget.Step(); return result.slots[write.slot.value] == ExceptionResultStageStatus::kUnproven;
    });
  }
  const auto key = [](const ExceptionResultStage& write) { return std::pair{write.producer, write.slot}; };
  std::sort(writes.begin(), writes.end(), [&](const auto& a, const auto& b) { budget.Step(); return key(a) < key(b); });
  const auto last = std::unique(writes.begin(), writes.end(), [&](const auto& a, const auto& b) {
    budget.Step(); if (key(a) != key(b)) return false;
    Need(!proposal && a.value == b.value && a.producer == b.producer); return true;
  });
  writes.erase(last, writes.end());
  if (writes.empty()) {
    for (auto& status : result.slots) {
      budget.Step(); if (status == ExceptionResultStageStatus::kProven) status = ExceptionResultStageStatus::kUnproven;
    }
    return result;
  }

  // One completion-only graph for all private slots, with simultaneous writes
  // at each successful Commit. No synthetic per-slot control chain: queries
  // and CFG edges retain the original phase identities and exception paths.
  RecoveryFlow flow;
  const bool invocation_save = !writes.front().producer;
  // Parameter saves run once on invocation, even if the first original
  // block is also reachable from a backedge or contains a Before query.
  const FlowPoint invocation{static_cast<std::uint32_t>(graph.blocks.size())};
  budget.Array(flow.events, graph.blocks.size() + invocation_save);
  budget.Array(flow.bindings, result.slots.size());
  budget.Array(flow.definitions, writes.size());
  Reserve(flow.edges, graph.edges.size() + invocation_save, budget);
  for (auto& binding : flow.bindings) {
    budget.Step(); binding.kind = BindingKind::kCompilerTemporary;
    binding.exposure = FlowBindingExposure::kPrivate;
  }
  for (std::size_t i = 0; i < writes.size(); ++i) {
    budget.Step(); const auto& write = writes[i];
    const auto point = write.producer ? FlowPoint{write.commit.value} : invocation;
    flow.definitions[i] = {point, SymbolId{write.slot.value}, FlowDefinitionKind::kAssignment};
    flow.definitions[i].effect = FlowWriteEffect::kInert;
  }
  for (const auto& original : graph.edges) {
    budget.Step(); Need(original.source.value < flow.events.size() && original.target.value < flow.events.size());
    const FlowPoint from{original.source.value}, to{original.target.value};
    const auto id = flow.edges.size();
    flow.edges.push_back({from, to,
        original.kind == FlowEdgeKind::kException ? FlowCompletion::kThrow : FlowCompletion::kNormal,
        flow.events[to.value].incoming, flow.events[from.value].outgoing});
    flow.events[to.value].incoming = id; flow.events[from.value].outgoing = id;
  }
  flow.entry = FlowPoint{entry.value};
  if (invocation_save) {
    const auto id = flow.edges.size();
    flow.edges.push_back({invocation, flow.entry, FlowCompletion::kNormal,
                         flow.events[entry.value].incoming, {}});
    flow.events[entry.value].incoming = id;
    flow.events[invocation.value].outgoing = id;
    flow.entry = invocation;
  }
  const FlowDefinitionIndex batches(flow, budget);
  struct Query { LiveBinding site; ValueId expected; };
  std::size_t count = 0;
  for (const auto snapshot : snapshots.operations) {
    budget.Step(); if (snapshot) count += snapshots.snapshots[snapshot->value].count;
  }
  std::vector<Query> expected;
  std::vector<LiveBinding> queries;
  Reserve(expected, count, budget); Reserve(queries, count, budget);
  for (std::size_t i = 0; i < snapshots.operations.size(); ++i) {
    budget.Step(); const auto id = snapshots.operations[i]; if (!id) continue;
    Need(graph.ops[i].block.value < flow.events.size());
    const auto& phase = graph.phases[graph.ops[i].block.value];
    Need(phase.phase == ExceptionPhase::kBefore && phase.operation == OpId{static_cast<std::uint32_t>(i)});
    const auto range = snapshots.snapshots[id->value];
    for (std::uint32_t j = 0; j < range.count; ++j) {
      budget.Step(); const auto& cell = snapshots.cells[range.first + j];
      if (result.slots[cell.slot.value] == ExceptionResultStageStatus::kUnproven) continue;
      const auto* value = std::get_if<ValueId>(&cell.source);
      if (!value) continue; // Its slot was explicitly marked unproven above.
      const LiveBinding site{FlowPoint{graph.ops[i].block.value}, SymbolId{cell.slot.value}};
      expected.push_back({site, *value}); queries.push_back(site);
    }
  }
  const auto live_built = AnalyzeFlowLiveness(flow, batches, budget.Remaining(), queries);
  if (const auto* error = std::get_if<TreeStructureError>(&live_built)) throw *error;
  const auto& live = std::get<FlowLiveness>(live_built);
  budget.Admit(live.allocated_bytes, 1); budget.Step(live.work);
  budget.Release(live.allocated_bytes - live.RetainedBytes());
  for (const auto fact : live.live_in) {
    budget.Step(); if (fact.point == flow.entry)
      result.slots[fact.binding.value] = ExceptionResultStageStatus::kUnproven;
  }
  for (const auto fact : live.unavailable) {
    budget.Step(); result.slots[fact.binding.value] = ExceptionResultStageStatus::kUnproven;
  }
  const auto built = AnalyzeFlowDefinitions(flow, live, batches, budget.Remaining(), queries);
  if (const auto* error = std::get_if<TreeStructureError>(&built)) throw *error;
  const auto& reaching = std::get<FlowDefinitions>(built);
  budget.Admit(reaching.allocated_bytes, 1); budget.Step(reaching.work);
  const auto less = [&](const Query& a, const Query& b) { budget.Step(); return a.site < b.site; };
  std::sort(expected.begin(), expected.end(), less);
  std::vector<std::uint8_t> observed;
  budget.Array(observed, expected.size());
  for (const auto fact : reaching.reads) {
    budget.Step(); const auto& write = writes[fact.definition.value];
    const Query query{{fact.point, SymbolId{write.slot.value}}, write.value};
    const auto at = std::lower_bound(expected.begin(), expected.end(), query, less);
    Need(at != expected.end() && at->site == query.site);
    observed[static_cast<std::size_t>(at - expected.begin())] = 1;
    if (at->expected != write.value)
      result.slots[write.slot.value] = ExceptionResultStageStatus::kUnproven;
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    budget.Step(); if (!observed[i]) result.slots[expected[i].site.binding.value] = ExceptionResultStageStatus::kUnproven;
  }
  Reserve(result.writes, writes.size(), budget);
  for (const auto& write : writes) {
    budget.Step(); if (result.slots[write.slot.value] == ExceptionResultStageStatus::kProven) result.writes.push_back(write);
  }
  return result;
}
void VerifyResultStages(const ValueProgram& graph, const EvaluationPlan& plan,
    WorkBlockId entry, const ExceptionResultStages& proposal, TreeCheckBudget& budget,
    SnapshotAliases& aliases) {
  Need(proposal.revision == graph.revision && proposal.cfg_revision == graph.cfg_revision && proposal.entry == entry);
  Need(proposal.slots.size() == (plan.exceptions ? plan.exceptions->slots.size() : 0));
  for (const auto& write : proposal.writes) {
    budget.Step(); Need(write.slot.value < proposal.slots.size() &&
        proposal.slots[write.slot.value] == ExceptionResultStageStatus::kProven);
  }
  const auto proof = AnalyzeStages(graph, plan, entry, budget, &proposal, aliases);
  for (std::size_t i = 0; i < proposal.slots.size(); ++i) {
    budget.Step();
    switch (proposal.slots[i]) {
      case ExceptionResultStageStatus::kNoDemand:
        Need(proof.slots[i] == ExceptionResultStageStatus::kNoDemand); break;
      case ExceptionResultStageStatus::kUnproven: break;
      case ExceptionResultStageStatus::kProven:
        Need(proof.slots[i] == ExceptionResultStageStatus::kProven); break;
      default: throw TreeStructureError::kOwnership;
    }
  }
}
}  // namespace
ExceptionResultStages BuildExceptionResultStages(const ValueProgram& graph,
    const EvaluationPlan& plan, WorkBlockId entry, TreeCheckBudget& budget,
    const ForOfEvaluationInput* iteration) {
  SnapshotAliases aliases;
  auto result = AnalyzeStages(graph, plan, entry, budget, nullptr, aliases, iteration);
  budget.Release(aliases.capacity() * sizeof(SnapshotAliases::value_type));
  return result;
}
void VerifyExceptionResultStages(const ValueProgram& graph, const EvaluationPlan& plan,
    WorkBlockId entry, const ExceptionResultStages& proposal, TreeCheckBudget& budget) {
  SnapshotAliases aliases;
  VerifyResultStages(graph, plan, entry, proposal, budget, aliases);
  budget.Release(aliases.capacity() * sizeof(SnapshotAliases::value_type));
}
static ExceptionResultStageIndex IndexResultStages(const ValueProgram& graph,
    const EvaluationPlan& plan, WorkBlockId entry, const ExceptionResultStages& proposal,
    TreeCheckBudget& budget) {
  SnapshotAliases aliases;
  VerifyResultStages(graph, plan, entry, proposal, budget, aliases);
  ExceptionResultStageIndex result;
  budget.Array(result.saved_slots, proposal.slots.size());
  budget.Array(result.producers, graph.ops.size());
  budget.Array(result.writes, proposal.writes.size());
  for (std::size_t i = 0; i < proposal.writes.size(); ++i) {
    budget.Step(); result.writes[i] = proposal.writes[i];
    result.saved_slots[proposal.writes[i].slot.value] = 1;
  }
  const auto key = [](const auto& write) { return std::pair{write.producer, write.slot}; };
  std::sort(result.writes.begin(), result.writes.end(), [&](const auto& a, const auto& b) {
    budget.Step(); return key(a) < key(b);
  });
  for (std::size_t i = 0; i < result.writes.size(); ++i) {
    budget.Step(); const auto& write = result.writes[i];
    Need(!i || key(result.writes[i - 1]) != key(write));
    auto& range = write.producer ? result.producers[write.producer->value] : result.invocation;
    if (!range.count) range.first = i;
    ++range.count;
  }
  if (!plan.phis) { Need(result.writes.empty()); return result; }
  budget.Array(result.copies, plan.phis->copies.size());
  if (!plan.exceptions) return result;
  Need(plan.exceptions->staging.size() == result.copies.size());
  for (std::size_t i = 0; i < result.copies.size(); ++i) {
    budget.Step(); const auto slot = plan.exceptions->staging[i];
    if (!slot) continue;
    Need(slot->value < proposal.slots.size());
    if (!ProvenResultStageSlot(proposal, *slot)) continue;
    const auto operand = StageOperand(plan, ResolveEvaluationOperand(plan, plan.phis->copies[i].source), aliases);
    const auto* value = std::get_if<ValueId>(&operand);
    Need(value && value->value < graph.values.size());
    const auto write = SourceWrite(graph, plan, *slot, *value, entry);
    Need(write.has_value());
    const auto wanted = key(*write);
    const auto at = std::lower_bound(result.writes.begin(), result.writes.end(), wanted,
        [&](const auto& write, const auto& target) { budget.Step(); return key(write) < target; });
    Need(at != result.writes.end() && key(*at) == wanted && at->value == *value && at->commit == write->commit);
    result.copies[i] = ExceptionResultWriteId{static_cast<std::size_t>(at - result.writes.begin())};
  }
  budget.Release(aliases.capacity() * sizeof(SnapshotAliases::value_type));
  return result;
}
ExceptionResultStageIndex IndexExceptionResultStages(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::WorkBlockId entry, const ExceptionResultStages& stages,
    TreeCheckBudget& budget) {
  auto index = IndexResultStages(graph, plan, entry, stages, budget);
  // WithResultStages borrows the evaluation plan's own immutable proposal.
  // Verify that proposal once. A separately supplied schedule still needs an
  // independent proof and comparison against the plan.
  if (plan.result_saved && &stages != &plan.result_saved->stages) {
    const auto& expected = plan.result_saved->stages;
    Need(entry == expected.entry);
    const auto scheduled = IndexResultStages(graph, plan, expected.entry, expected, budget);
    Need(index.saved_slots.size() == scheduled.saved_slots.size() && index.writes.size() == scheduled.writes.size());
    for (std::size_t i = 0; i < index.saved_slots.size(); ++i) {
      budget.Step(); Need(index.saved_slots[i] == scheduled.saved_slots[i]);
    }
    for (std::size_t i = 0; i < index.writes.size(); ++i) {
      budget.Step(); const auto& a = index.writes[i]; const auto& b = scheduled.writes[i];
      Need(a.slot == b.slot && a.value == b.value && a.producer == b.producer && a.commit == b.commit);
    }
  }
  return index;
}
}  // namespace abcd::source

#include "exception_result_stages.h"

#include "evaluation_plan.h"
#include "flow_definitions.h"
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
}  // namespace
ExceptionResultStages BuildExceptionResultStages(const ValueProgram& graph,
    const EvaluationPlan& plan, WorkBlockId entry, TreeCheckBudget& budget) {
  ExceptionResultStages result;
  if (!plan.exceptions) return result;
  Need(graph.phases.size() == graph.blocks.size() && entry.value < graph.blocks.size());
  const auto snapshots = BuildExceptionSnapshotIndex(graph, plan, budget);
  budget.Array(result.slots, plan.exceptions->slots.size());
  std::vector<ExceptionResultStage> writes;
  Reserve(writes, snapshots.cells.size(), budget);
  for (const auto& cell : snapshots.cells) {
    budget.Step(); Need(cell.slot.value < result.slots.size());
    auto& status = result.slots[cell.slot.value];
    if (status == ExceptionResultStageStatus::kNoDemand) status = ExceptionResultStageStatus::kProven;
    const auto* value = std::get_if<ValueId>(&cell.source);
    if (value) Need(value->value < graph.values.size());
    const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!origin || !origin->commit) {
      status = ExceptionResultStageStatus::kUnproven;
      continue;
    }
    Need(origin->op.value < graph.ops.size() && origin->commit->value < graph.blocks.size());
    Need(graph.ops[origin->op.value].result == *value &&
        graph.phases[origin->commit->value].phase == ExceptionPhase::kCommit &&
        graph.phases[origin->commit->value].operation == origin->op);
    writes.push_back({cell.slot, *value, origin->op, *origin->commit});
  }
  const auto key = [](const ExceptionResultStage& write) { return std::pair{write.commit, write.slot}; };
  std::sort(writes.begin(), writes.end(), [&](const auto& a, const auto& b) { budget.Step(); return key(a) < key(b); });
  const auto last = std::unique(writes.begin(), writes.end(), [&](const auto& a, const auto& b) {
    budget.Step(); if (key(a) != key(b)) return false;
    Need(a.value == b.value && a.producer == b.producer); return true;
  });
  writes.erase(last, writes.end());
  if (writes.empty()) return result;

  // One completion-only graph for all private slots, with simultaneous writes
  // at each successful Commit. No synthetic per-slot control chain: queries
  // and CFG edges retain the original phase identities and exception paths.
  RecoveryFlow flow;
  budget.Array(flow.events, graph.blocks.size());
  budget.Array(flow.bindings, result.slots.size());
  budget.Array(flow.definitions, writes.size());
  Reserve(flow.edges, graph.edges.size(), budget);
  for (auto& binding : flow.bindings) {
    budget.Step(); binding.kind = BindingKind::kCompilerTemporary;
    binding.exposure = FlowBindingExposure::kPrivate;
  }
  for (std::size_t i = 0; i < writes.size(); ++i) {
    budget.Step(); const auto& write = writes[i];
    flow.definitions[i] = {FlowPoint{write.commit.value}, SymbolId{write.slot.value}, FlowDefinitionKind::kAssignment};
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
}  // namespace abcd::source

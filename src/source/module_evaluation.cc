// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_evaluation.h"
#include "module_guards.h"
#include "assignment_values.h"
#include "phase_evaluation.h"
#include "evaluation_aliases.h"
#include "for_of_evaluation.h"
#include "literal_plan.h"
#include "object_rest_plan.h"
#include "tree_checks.h"
#include "../analysis/value_use_topology.h"
#include <bit>

#include <new>
#include <stdexcept>

namespace abcd::source {
std::optional<TemporaryReason> RootTemporaryReason(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId producer, EvaluationUses uses) {
  if (!uses.first) {
    // Object destructuring has a destination for every Get and rest copy,
    // including operations whose result the bytecode never reads again.
    if (IsObjectRestTarget(plan, producer))
      return TemporaryReason::kEffectSnapshot;
    return {};
  }
  if (uses.multiple) return TemporaryReason::kMultipleUses;
  const auto& use = graph.uses[uses.first->value];
  const auto* owner = std::get_if<analysis::OpId>(&use.owner);
  if (!owner || graph.ops[owner->value].block != graph.ops[producer.value].block)
    return TemporaryReason::kCrossRegionValue;
  return PredicateSnapshot(graph, graph.ops[owner->value], use.operand)
      ? TemporaryReason::kPredicateSnapshot : TemporaryReason::kEffectSnapshot;
}

std::vector<EvaluationUses> IndexEvaluationUses(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const ModuleEvaluationIndex& modules,
    std::span<const std::uint8_t> literal_allocations,
    std::span<const std::optional<analysis::OpId>> class_projection,
    const CellEvaluation* initialized_cells, std::span<const analysis::OpId> receiver_guards,
    TreeCheckBudget& budget) {
  using namespace analysis;
  std::vector<EvaluationUses> result; budget.Array(result,graph.ops.size());
  for (std::size_t i=0;i<graph.uses.size();++i) {
    budget.Step(); const auto& use = graph.uses[i];
    const auto use_id = UseId{static_cast<std::uint32_t>(i)};
    if (TemplateHidden(plan, use_id) || MemberUpdateWire(plan, use_id)) continue;
    if ((plan.concurrent && plan.concurrent->uses[i]) || use.life != ValueLife::kLive ||
        IsIdentityPhiInput(plan, use) || (plan.for_in && plan.for_in->uses[i]) ||
        IsForOfProjectedUse(graph, plan, use_id)) continue;
    const auto producer = EvaluationProducer(graph, plan, use_id);
    if (!producer) continue;
    const auto id = *producer;
    // The conversion's native `x++` performs the absorbed load itself.
    if (plan.operations[id.value].kind == EvaluationKind::kCellUpdate) continue;
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      if (IsArrayInitialization(plan, *owner) && use.role != OperandRole::kSource && use.role != OperandRole::kStoredValue) continue;
      if (plan.operations[owner->value].kind == EvaluationKind::kAlias ||
          plan.operations[owner->value].kind == EvaluationKind::kElidedPure ||
          (plan.operations[owner->value].kind == EvaluationKind::kPostfixUpdate || plan.operations[owner->value].kind == EvaluationKind::kCellUpdate)) continue;
      if (IsPairedModuleGuard(graph, modules.peers, id, *owner)) continue;
      if (!class_projection.empty() && class_projection[owner->value] &&
          !(use.role == OperandRole::kKey && IsProjectedComputedObjectMethod(graph, class_projection, owner->value))) continue;
      if (initialized_cells && IsInitializedCellGuard(graph,*initialized_cells,*owner)) continue;
      if (!receiver_guards.empty()) {
        budget.Step(std::bit_width(receiver_guards.size()));
        if (std::binary_search(receiver_guards.begin(),receiver_guards.end(),*owner)) continue;
      }
      // The verified native literal owns its definition base. A staged write
      // or a key/RHS that reads the same value is an actual observation.
      if (literal_allocations[id.value] && use.role == OperandRole::kBase &&
          IsLiteralDefinition(graph.ops[owner->value].operation) &&
          !IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, *owner)) continue;
    }
    if (IsMemberReceiver(graph,plan,use)) continue;
    auto& occurrence = result[id.value];
    if (occurrence.first) occurrence.multiple = true;
    else occurrence.first = use_id;
  }
  if(plan.for_of)for(const auto& output:plan.for_of->outputs) {
    budget.Step();const auto operand=ResolveEvaluationOperand(plan,ValueOperand{output.value});
    const auto* value=std::get_if<ValueId>(&operand);const auto* root=value?std::get_if<OpResult>(&graph.values[value->value].origin):nullptr;
    if(!root)continue;
    // A native completion observes its certified payload even when the VM's
    // only physical readers are private restore/return copies. The occurrence
    // is real and independently rebound by the port owner, never fabricated.
    auto& use=result[root->op.value];
    if(!use.first)use.first=output.occurrence;
    else if(use.first!=output.occurrence)use.multiple=true;
  }
  return result;
}
std::variant<ModuleEvaluationIndex, EvaluationFailure> IndexModuleEvaluations(
    const analysis::ValueProgram& graph, std::span<const ModuleEvaluation> modules,
    analysis::SemanticBudget budget) {
  using Error = EvaluationError;
  try {
    if (modules.empty()) {
      const auto* topology = analysis::ScopedValueUseTopology::Checked(graph);
      if (topology && !topology->has_module_reads) {
        if (graph.ops.size() > budget.work) return Error::kWorkLimit;
        ModuleEvaluationIndex result;
        result.work = graph.ops.size();
        return result;
      }
    }
    const auto require = [](bool condition, Error error) { if (!condition) throw error; };
    auto work = budget.work;
    const auto step = [&] { require(work != 0, Error::kWorkLimit); --work; };
    ModuleEvaluationIndex result;
    // Avoid an I-sized empty table for the overwhelmingly common no-module case.
    if (!modules.empty()) {
      require(graph.ops.size() <= budget.bytes / sizeof(result.peers[0]), Error::kResourceLimit);
      require(graph.ops.size() <= work, Error::kWorkLimit);
      work -= graph.ops.size();
      result.peers.resize(graph.ops.size());
      require(result.peers.capacity() <= budget.bytes / sizeof(result.peers[0]), Error::kResourceLimit);
      result.allocated_bytes = result.peers.capacity() * sizeof(result.peers[0]);
    }
    std::size_t next = 0;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      step();
      const auto& op = graph.ops[i];
      const auto* read = std::get_if<analysis::ValueModuleRead>(&op.operation);
      if (op.life != analysis::ValueLife::kLive || !read) continue;
      require(next < modules.size(), Error::kUnsupportedOperation);
      const auto& entry = modules[next++];
      require(entry.pair.read.value == i && entry.read == *read &&
          op.use_count == 0 && op.result && op.result->value < graph.values.size(), Error::kOwnership);
      if (!entry.pair.guard) {
        const auto* definition = std::get_if<analysis::OpResult>(&graph.values[op.result->value].origin);
        const bool normal = graph.phases.empty() && definition && !definition->commit;
        const bool phased = !graph.phases.empty() && definition && definition->commit &&
            definition->commit->value < graph.phases.size() &&
            graph.phases[definition->commit->value].phase == analysis::ExceptionPhase::kCommit &&
            graph.phases[definition->commit->value].operation == entry.pair.read;
        // An approximate import models JS GetValue at the same source
        // operation. Keep its effect, exception edge and publication marker.
        const bool supported = entry.pair.approximate ? analysis::IsEagerExternalValue(*read)
            : read->space == analysis::ModuleSpace::kLocal || read->request_namespace;
        require((normal || phased) && supported &&
            definition && definition->op == entry.pair.read &&
            graph.values[op.result->value].life == analysis::ValueLife::kLive &&
            graph.values[op.result->value].domain.IsLanguage() &&
            op.normal == analysis::ModuleReadEffects(read->loading) && op.before_throw == op.normal &&
            op.exceptional == analysis::ExceptionalCompletion::kMayThrow, Error::kOwnership);
        continue;
      }
      require(!entry.pair.approximate && entry.pair.guard->value > i &&
          entry.pair.guard->value < graph.ops.size(), Error::kOwnership);
      require(entry.pair.guard->value - i <= work, Error::kWorkLimit);
      work -= entry.pair.guard->value - i;
      // Only pure register copies may separate the read and its guard. Phased
      // owners check their block chain in VerifyModulePhaseOrder.
      require(graph.phases.empty() ? CopyOnlyModuleGuardInterval(graph, entry.pair.read, *entry.pair.guard)
                                   : PureCopies(graph, entry.pair.read, *entry.pair.guard), Error::kOwnership);
      const auto& guard = graph.ops[entry.pair.guard->value];
      const auto* check = std::get_if<analysis::ValueGuard>(&guard.operation);
      require(guard.life == analysis::ValueLife::kLive && check && check->name && !guard.result &&
          guard.use_count == 1 && guard.first_use.value < graph.uses.size() &&
          op.use_count == 0 && op.result && op.result->value < graph.values.size(), Error::kInvalidGraph);
      const auto* definition = std::get_if<analysis::OpResult>(&graph.values[op.result->value].origin);
      require(definition && definition->op == entry.pair.read &&
          graph.values[op.result->value].life == analysis::ValueLife::kLive, Error::kInvalidGraph);
      const auto& use = graph.uses[guard.first_use.value];
      require(std::get_if<analysis::OpId>(&use.owner) && std::get<analysis::OpId>(use.owner) == entry.pair.guard &&
          use.role == analysis::OperandRole::kGuardValue && use.purpose == analysis::ReadPurpose::kOperand &&
          std::get_if<analysis::ValueId>(&use.operand) && std::get<analysis::ValueId>(use.operand) == *op.result,
          Error::kOwnership);
      if (graph.phases.empty())
        require(CopyOnlyModuleGuardInterval(graph, entry.pair.read, *entry.pair.guard), Error::kOrder);
      // Exact imported effects. Original input correspondence is a separate
      // prerequisite; malformed effect tables cannot erase the second event.
      require(op.normal == analysis::ModuleReadEffects(read->loading) && op.before_throw == op.normal &&
          guard.normal == analysis::LanguageEffect::kGuard && guard.before_throw == guard.normal &&
          op.exceptional == analysis::ExceptionalCompletion::kMayThrow &&
          guard.exceptional == analysis::ExceptionalCompletion::kMayThrow, Error::kOrder);
      result.peers[i] = entry.pair.guard;
      result.peers[entry.pair.guard->value] = entry.pair.read;
    }
    require(next == modules.size(), Error::kOwnership);
    if (!graph.phases.empty() && !modules.empty()) {
      const auto checked = VerifyModulePhaseOrder(graph, modules,
          {budget.bytes - result.allocated_bytes, work});
      if (const auto* failure = std::get_if<EvaluationFailure>(&checked)) return *failure;
      work -= std::get<std::uint64_t>(checked);
    }
    result.work = budget.work - work;
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

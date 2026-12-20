// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_evaluation.h"

#include "../phase_arena.h"
#include <memory_resource>
#include <new>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>
#include "../analysis/value_edits.h"
#include "../analysis/value_phi.h"
#include "evaluation_flow.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = EvaluationError;
void Require(bool value, Error error) { if (!value) throw error; }
EdgeId NormalEdge(const ValueProgram& graph, WorkBlockId id) {
  const auto& block = graph.blocks[id.value];
  std::optional<EdgeId> found;
  for (std::uint32_t e = 0; e < block.edge_count; ++e) {
    const EdgeId edge{block.first_edge.value + e};
    if (graph.edges[edge.value].kind == FlowEdgeKind::kException) continue;
    Require(!found && graph.edges[edge.value].kind == FlowEdgeKind::kFallthrough, Error::kOrder);
    found = edge;
  }
  Require(found.has_value(), Error::kOrder);
  return *found;
}
// The normal edges from a guarded read's Before block to its guard's Before
// block: read Commit, then for each intervening pure register copy its
// single-op Before block and empty Commit. Every block on the chain has one
// edge, and each successor has exactly one incoming edge.
void VerifyGuardChain(const ValueProgram& graph, std::span<const std::uint32_t> incoming,
                      OpId read, OpId guard, std::span<const std::uint8_t> normal_copies = {}) {
  auto block = graph.ops[read.value].block;
  for (auto op = read;;) {
    Require(graph.phases[block.value].phase == ExceptionPhase::kBefore &&
        graph.phases[block.value].operation == op, Error::kOrder);
    const auto edge = NormalEdge(graph, block);
    const auto commit = graph.edges[edge.value].target;
    Require(graph.phases[commit.value].phase == ExceptionPhase::kCommit &&
        graph.phases[commit.value].operation == op && graph.blocks[commit.value].op_count == 0 &&
        graph.blocks[commit.value].edge_count == 1 && incoming[commit.value] == 1, Error::kOrder);
    const auto next = NormalEdge(graph, commit);
    // Catch staging forbids copies on either half of the step. Both
    // edges are already in hand, and no caller retains the path.
    if (!normal_copies.empty())
      Require(!normal_copies[edge.value] && !normal_copies[next.value], Error::kOrder);
    block = graph.edges[next.value].target;
    op = OpId{op.value + 1};
    Require(op.value <= guard.value && incoming[block.value] == 1 && graph.ops[op.value].block == block, Error::kOrder);
    if (op == guard) return;
    Require(std::holds_alternative<ValueCopy>(graph.ops[op.value].operation) &&
        graph.blocks[block.value].op_count == 1 && graph.blocks[block.value].edge_count == 1, Error::kOrder);
  }
}
bool SameOperand(const ValueOperand& a, const ValueOperand& b) {
  if (a.index() != b.index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    if constexpr (std::is_same_v<T, SpecialValue>) return value == std::get<T>(b);
    else return value.value == std::get<T>(b).value;
  }, a);
}
// Spills between a read and its guard copy a register again; both copies
// transport the same value.
ValueOperand SpillRoot(const ValueProgram& graph, const EvaluationPlan& plan,
                       const ValueOperand& operand) {
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value) return operand;
  const auto root = CopyRoot(graph, *value);
  // Catch staging emits the verified evaluation alias of each spill.
  // Two ports can spell the same value through a phi and a direct input.
  return ResolveEvaluationOperand(plan, root);
}
}  // namespace
std::variant<std::uint64_t, EvaluationFailure> VerifyModulePhaseOrder(
    const ValueProgram& graph, std::span<const ModuleEvaluation> modules) {
  try {
    const auto flow = CheckEvaluationFlow(graph, EvaluationFlow::kPhased);
    if (const auto* error = std::get_if<EvaluationFailure>(&flow)) return *error;
    PhaseArena scratch;
    std::pmr::vector<std::uint32_t> incoming(graph.blocks.size(), &scratch);
    std::pmr::vector<std::optional<std::size_t>> exits(graph.ops.size(), &scratch);
    for (const auto& edge : graph.edges) { ++incoming[edge.target.value]; }
    for (std::size_t i = 0; i < graph.exceptional_exits.size(); ++i) {
      const auto op = graph.exceptional_exits[i].op;
      Require(op.value < exits.size() && !exits[op.value], Error::kInvalidGraph);
      exits[op.value] = i;
    }
    for (const auto& module : modules) {
      if (!module.pair.guard) {
        const auto read = module.pair.read;
        Require(read.value < graph.ops.size() && graph.ops[read.value].result, Error::kInvalidGraph);
        const auto before = graph.ops[read.value].block;
        const auto commit = graph.edges[NormalEdge(graph, before).value].target;
        const auto* origin = std::get_if<OpResult>(&graph.values[graph.ops[read.value].result->value].origin);
        Require(graph.phases[before.value].phase == ExceptionPhase::kBefore &&
            graph.phases[before.value].operation == read && graph.phases[commit.value].phase == ExceptionPhase::kCommit &&
            graph.phases[commit.value].operation == read && origin && origin->op == read && origin->commit == commit,
            Error::kOrder);
        continue;
      }
      const auto read = module.pair.read, guard = *module.pair.guard;
      Require(read.value < guard.value && guard.value < graph.ops.size(), Error::kInvalidGraph);
      const auto after = graph.ops[guard.value].block;
      VerifyGuardChain(graph, incoming, read, guard);
      Require(graph.phases[after.value].operation == guard &&
          graph.phases[after.value].phase == ExceptionPhase::kBefore, Error::kOrder);
      Require(exits[read.value] && exits[guard.value] &&
          graph.exceptional_exits[*exits[read.value]].handler ==
          graph.exceptional_exits[*exits[guard.value]].handler, Error::kOrder);
    }
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, EvaluationFailure> VerifyModuleCatchCopies(
    const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const ValueId> identities) {
  try {
    if (plan.modules.empty() || plan.flow != EvaluationFlow::kPhased || !plan.phis) return std::uint64_t{0};
    Require(plan.exceptions.has_value(), Error::kLivePhi);
    Require(identities.size() == graph.values.size(), Error::kOwnership);
    // Called after independent phi/staging verification. Index once, then compare
    // equal slot sources; do not assume bundle copy order or scan per load.
    PhaseArena scratch;
    std::pmr::vector<std::uint32_t> incoming(graph.blocks.size(), &scratch);
    for (const auto& edge : graph.edges) { ++incoming[edge.target.value]; }
    std::pmr::vector<std::uint8_t> normal(graph.edges.size(), &scratch);
    std::pmr::vector<std::optional<std::size_t>> throws(graph.ops.size(), &scratch);
    std::pmr::vector<std::optional<std::size_t>> staged(plan.exceptions->slots.size(), &scratch);
    for (std::size_t b = 0; b < plan.phis->bundles.size(); ++b) {
      const auto& placement = plan.exceptions->placements[b];
      if (const auto* edge = std::get_if<NormalCopies>(&placement)) normal[edge->edge.value] = 1;
      if (const auto* raised = std::get_if<ThrowCopies>(&placement)) throws[raised->operation.value] = b;
    }
    const auto count = [&](std::optional<std::size_t> bundle) {
      return bundle ? plan.phis->bundles[*bundle].count : 0U;
    };
    const auto identity_error = [](ValueSimplifyError error) {
      return error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit :
          error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    };
    std::optional<ValueIdentities> refined;
    bool compared_parallel_phis = false;
    for (const auto& module : plan.modules) {
      if (!module.pair.guard) continue;
      const auto read = module.pair.read, guard = *module.pair.guard;
      VerifyGuardChain(graph, incoming, read, guard, normal);
      const auto load_bundle = throws[read.value], guard_bundle = throws[guard.value];
      Require(count(load_bundle) == count(guard_bundle), Error::kOrder);
      if (count(load_bundle) == 0) continue;
      const auto& load = plan.phis->bundles[*load_bundle];
      const auto& check = plan.phis->bundles[*guard_bundle];
      for (std::size_t i = load.first; i < std::size_t(load.first) + load.count; ++i) {
        if(ProtocolConsumedCopy(*plan.exceptions,*plan.phis,i))continue;
        staged[plan.exceptions->staging[i]->value] = i;
      }
      for (std::size_t i = check.first; i < std::size_t(check.first) + check.count; ++i) {
        if(ProtocolConsumedCopy(*plan.exceptions,*plan.phis,i))continue;
        const auto prior = staged[plan.exceptions->staging[i]->value];
        Require(prior && *prior >= load.first && *prior < std::size_t(load.first) + load.count, Error::kOrder);
        const auto& load_source = plan.phis->copies[*prior].source;
        const auto& guard_source = plan.phis->copies[i].source;
        const auto* load_value = std::get_if<ValueId>(&load_source);
        const auto* guard_value = std::get_if<ValueId>(&guard_source);
        // GuardChain excludes a second activation between the ports. Even
        // when source storage needs distinct names, the raw SSA equations
        // can prove both spills carry the same value of a mutable phi.
        if (load_value && guard_value && identities[load_value->value] == identities[guard_value->value]) continue;
        if (SameOperand(SpillRoot(graph, plan, load_source), SpillRoot(graph, plan, guard_source))) continue;
        Require(load_value && guard_value, Error::kOrder);
        // A unanimous copy or phi can retain the current loop value even
        // when its component has several independent inputs. Refine the
        // checked component map once for the method, without changing storage.
        if (!refined) {
          auto checked = RefineValueIdentities(graph, identities);
          if (const auto* error = std::get_if<ValueSimplifyError>(&checked))
            return identity_error(*error);
          refined.emplace(std::get<ValueIdentities>(std::move(checked)));
        }
        if (refined->canonical[load_value->value] != refined->canonical[guard_value->value] &&
            !compared_parallel_phis) {
          // Different live phis can carry the same value on every incoming
          // edge. Reuse the edge-aligned proof without merging source slots.
          std::pmr::vector<std::uint8_t> joined(refined->canonical.size(), &scratch);
          auto checked = CoalesceValuePhis(graph, refined->canonical, joined);
          if (const auto* error = std::get_if<ValueSimplifyError>(&checked)) return identity_error(*error);
          compared_parallel_phis = true;
        }
        Require(refined->canonical[load_value->value] == refined->canonical[guard_value->value], Error::kOrder);
      }
    }
    // Guard staging may still execute on normal flow, but a TDZ throw at the
    // fused read sees exactly the load's already staged values in every slot.
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

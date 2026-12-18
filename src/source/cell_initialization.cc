// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cell_initialization.h"
#include "../analysis/method_analysis_context.h"
#include "environment_renewal_binding.h"

#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/analysis/dominators.h"

namespace abcd::source {
namespace {
using Error = CellInitializationError;
enum class InitializationMode { kNormal, kPhased };
void Require(bool condition, Error error) { if (!condition) throw error; }
bool Language(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand) {
  if (const auto* value = std::get_if<analysis::ValueId>(&operand)) return graph.values[value->value].domain.IsLanguage();
  if (const auto* special = std::get_if<analysis::SpecialValue>(&operand)) {
    switch (*special) {
      case analysis::SpecialValue::kUndefined: case analysis::SpecialValue::kNull:
      case analysis::SpecialValue::kTrue: case analysis::SpecialValue::kFalse:
      case analysis::SpecialValue::kNaN: case analysis::SpecialValue::kInfinity: return true;
    }
    return false;
  }
  return std::holds_alternative<analysis::IntegerLiteral>(operand) ||
      std::holds_alternative<analysis::Float64Bits>(operand);
}
bool SnapshotDomain(analysis::ValueKinds domain) {
  return domain == analysis::ValueKinds::Hole() || (domain.Contains(analysis::VmValueKind::kHole) &&
      domain.WithoutHole().IsLanguage());
}
bool CarriedSnapshot(const analysis::ValueProgram& graph, analysis::OpId id) {
  const auto& op = graph.ops[id.value];
  return op.result && SnapshotDomain(graph.values[op.result->value].domain) &&
      CarriedTransferRole(graph, id) == analysis::EnvironmentRenewalRole::kTransferRead;
}
bool CarriedRestore(const analysis::ValueProgram& graph, analysis::OpId id) {
  const auto& use = graph.uses[graph.ops[id.value].first_use.value];
  const auto* value = std::get_if<analysis::ValueId>(&use.operand);
  return value && SnapshotDomain(graph.values[value->value].domain) &&
      IsCarriedRestoreOperand(graph, id, use);
}
struct InitializationFlow {
  analysis::DominatorTree owned;
  std::shared_ptr<const analysis::DominatorTree> shared;
  std::span<const std::optional<analysis::WorkBlockId>> commits;
  const analysis::DominatorTree& Dominance() const { return shared ? *shared : owned; }
};
InitializationFlow Prepare(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments, const CellPlan& cells,
    analysis::ClosureWrites writes, InitializationMode mode) {
  const auto checked = mode == InitializationMode::kPhased
      ? VerifyPhasedCellPlan(graph, environments, cells)
      : VerifyCellPlan(graph, environments, cells);
  if (const auto* error = std::get_if<CellError>(&checked)) {
    if (*error == CellError::kResourceLimit) throw Error::kResourceLimit;
    if (*error == CellError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kCells;
  }
  Require(writes == analysis::ClosureWrites::kUnknown || writes == analysis::ClosureWrites::kLanguage, Error::kClosure);
  for (const auto& op : graph.ops) {
    if (op.life != analysis::ValueLife::kLive) continue;
    const analysis::OpId id{static_cast<std::uint32_t>(&op - graph.ops.data())};
    // Pinned RuntimeCreateObjectHavingMethod may clone methods capturing the
    // current environment. An unresolved buffer is not a pure-data literal.
    const auto* object = std::get_if<analysis::ValueObjectAllocation>(&op.operation);
    if (std::holds_alternative<analysis::ValueClassCreation>(op.operation) ||
        std::holds_alternative<analysis::ValueFunctionCreation>(op.operation) ||
        (object && object->literal))
      Require(writes == analysis::ClosureWrites::kLanguage, Error::kClosure);
    if (std::holds_alternative<analysis::ValueLexicalStore>(op.operation))
      Require(Language(graph, graph.uses[op.first_use.value].operand) || CarriedRestore(graph, id), Error::kDomain);
    if (std::holds_alternative<analysis::ValueLexicalLoad>(op.operation))
      Require(graph.values[op.result->value].domain.IsLanguage() || CarriedSnapshot(graph, id), Error::kDomain);
  }
  InitializationFlow result;
  if (mode == InitializationMode::kPhased) {
    const auto* commits = analysis::MethodAnalysisContext::Commits(graph);
    Require(commits != nullptr, Error::kCells);
    result.commits = *commits;
    result.shared = analysis::PhasedAvailabilityScope::ShareDominators(graph);
  } else {
    result.shared = analysis::MethodAnalysisContext::ShareNormalDominators(graph);
  }
  if (result.shared) return result;
  auto built = analysis::BuildValueDominators(graph, {});
  if (const auto* error = std::get_if<analysis::DominatorError>(&built)) {
    if (*error == analysis::DominatorError::kResourceLimit) throw Error::kResourceLimit;
    if (*error == analysis::DominatorError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kCells;
  }
  result.owned = std::get<analysis::DominatorTree>(std::move(built));
  return result;
}
bool Before(const analysis::ValueProgram& graph, const InitializationFlow& flow,
    analysis::OpId a, analysis::OpId b) {
  const auto& first = graph.ops[a.value]; const auto& second = graph.ops[b.value];
  if (!flow.commits.empty()) {
    const auto commit = flow.commits[a.value];
    return commit && flow.Dominance().Dominates({commit->value}, {second.block.value});
  }
  return first.block == second.block ? first.order < second.order :
      flow.Dominance().Dominates({first.block.value}, {second.block.value});
}
struct Undo { CellId cell; std::optional<analysis::OpId> previous; };
struct Frame { std::uint32_t end; std::size_t undo; };
std::variant<std::uint64_t, CellInitializationError> VerifyInitializations(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, analysis::ClosureWrites writes, const CellInitializations& plan, InitializationMode mode) {
  try {
    const analysis::EnsureMethodAnalysis method_analysis(graph);
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    Require(plan.closure_writes == writes && plan.reads.size() == graph.ops.size(), Error::kWitness);
    const auto dom = Prepare(graph, environments, cells, writes, mode);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != analysis::ValueLife::kLive || !std::holds_alternative<analysis::ValueLexicalLoad>(op.operation)) {
        Require(std::holds_alternative<NotCellRead>(plan.reads[i]), Error::kWitness); continue;
      }
      if (CarriedSnapshot(graph, {static_cast<std::uint32_t>(i)})) {
        Require(std::holds_alternative<CarriedSnapshotRead>(plan.reads[i]), Error::kWitness); continue;
      }
      const auto cell = *cells.operations[i]; const auto& storage = cells.cells[cell.value].storage;
      if (std::holds_alternative<IncomingCell>(storage)) {
        Require(std::holds_alternative<IncomingInitialization>(plan.reads[i]), Error::kWitness); continue;
      }
      const auto* witness = std::get_if<StoredInitialization>(&plan.reads[i]);
      Require(witness && witness->store.value < graph.ops.size() && cells.operations[witness->store.value] == cell &&
          graph.ops[witness->store.value].life == analysis::ValueLife::kLive &&
          std::holds_alternative<analysis::ValueLexicalStore>(graph.ops[witness->store.value].operation) &&
          Language(graph, graph.uses[graph.ops[witness->store.value].first_use.value].operand), Error::kWitness);
      const auto allocation = std::get<AllocatedCell>(storage).allocation;
      Require(Before(graph, dom, allocation, witness->store) &&
          Before(graph, dom, witness->store, {static_cast<std::uint32_t>(i)}), Error::kUninitialized);
    }
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<CellInitializations, CellInitializationError> BuildInitializations(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, analysis::ClosureWrites writes,
    InitializationMode mode) {
  try {
    const analysis::EnsureMethodAnalysis method_analysis(graph);
    const auto dom = Prepare(graph, environments, cells, writes, mode);
    CellInitializations plan{graph.revision, graph.cfg_revision, writes}; plan.reads.resize(graph.ops.size());
    std::vector<std::optional<analysis::OpId>> state; state.resize(cells.cells.size());
    std::vector<std::optional<CellId>> heads, next;
    heads.resize(graph.ops.size()); next.resize(cells.cells.size());
    for (std::size_t c = 0; c < cells.cells.size(); ++c) {
      if (const auto* allocation = std::get_if<AllocatedCell>(&cells.cells[c].storage)) {
        next[c] = heads[allocation->allocation.value]; heads[allocation->allocation.value] = CellId{static_cast<std::uint32_t>(c)};
      }
    }
    std::vector<analysis::WorkBlockId> order; order.resize(graph.blocks.size());
    std::size_t reachable = 0;
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      const auto begin = dom.Dominance().nodes[b].begin;
      // Fresh phased flow admits only explicit throw's provenance-only dead
      // Commit. It neither executes stores nor introduces a source binding.
      if (begin == 0 && mode == InitializationMode::kPhased) continue;
      Require(begin != 0 && begin <= order.size(), Error::kCells);
      order[begin - 1] = {static_cast<std::uint32_t>(b)}; ++reachable;
    }
    order.resize(reachable);
    Require(cells.cells.size() <= std::numeric_limits<std::size_t>::max() - graph.ops.size(), Error::kResourceLimit);
    std::vector<Undo> undo; undo.reserve(graph.ops.size() + cells.cells.size());
    std::vector<Frame> stack; stack.reserve(graph.blocks.size());
    const auto set = [&](CellId cell, std::optional<analysis::OpId> value) {
      Require(undo.size() < undo.capacity(), Error::kResourceLimit);
      undo.push_back({cell, state[cell.value]}); state[cell.value] = value;
    };
    const auto apply = [&](analysis::OpId id) {
      for (auto cell = heads[id.value]; cell; cell = next[cell->value]) set(*cell, {});
      if (!cells.operations[id.value]) return;
      const auto cell = *cells.operations[id.value]; const auto& op = graph.ops[id.value];
      if (std::holds_alternative<analysis::ValueLexicalStore>(op.operation))
        set(cell, Language(graph, graph.uses[op.first_use.value].operand) ? std::optional{id} : std::nullopt);
      else if (CarriedSnapshot(graph, id)) plan.reads[id.value] = CarriedSnapshotRead{};
      else if (std::holds_alternative<IncomingCell>(cells.cells[cell.value].storage)) plan.reads[id.value] = IncomingInitialization{};
      else { Require(state[cell.value].has_value(), Error::kUninitialized); plan.reads[id.value] = StoredInitialization{*state[cell.value]}; }
    };
    for (const auto block : order) {
      const auto interval = dom.Dominance().nodes[block.value];
      while (!stack.empty() && stack.back().end <= interval.begin) {
        const auto marker = stack.back().undo; stack.pop_back();
        while (undo.size() > marker) { const auto old = undo.back(); undo.pop_back(); state[old.cell.value] = old.previous; }
      }
      stack.push_back({interval.end, undo.size()});
      if (mode == InitializationMode::kPhased) {
        const auto& phase = graph.phases[block.value];
        if (!phase.operation) continue;
        const auto& operation = graph.ops[phase.operation->value].operation;
        if ((phase.phase == analysis::ExceptionPhase::kBefore &&
                std::holds_alternative<analysis::ValueLexicalLoad>(operation)) ||
            (phase.phase == analysis::ExceptionPhase::kCommit &&
                (std::holds_alternative<analysis::ValueEnvironmentPush>(operation) ||
                 std::holds_alternative<analysis::ValueLexicalStore>(operation))))
          apply(*phase.operation);
        continue;
      }
      const auto& range = graph.blocks[block.value];
      for (std::uint32_t j = 0; j < range.op_count; ++j) {
        apply({range.first_op.value + j});
      }
    }
    const auto checked = VerifyInitializations(graph, environments, cells, writes, plan, mode);
    if (const auto* error = std::get_if<Error>(&checked)) return *error;
    return plan;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<CellInitializations, CellInitializationError> BuildCellInitializations(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, analysis::ClosureWrites writes) {
  return BuildInitializations(graph, environments, cells, writes, InitializationMode::kNormal);
}
std::variant<std::uint64_t, CellInitializationError> VerifyCellInitializations(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, analysis::ClosureWrites writes, const CellInitializations& plan) {
  return VerifyInitializations(graph, environments, cells, writes, plan, InitializationMode::kNormal);
}
std::variant<CellInitializations, CellInitializationError> BuildPhasedCellInitializations(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, analysis::ClosureWrites writes) {
  return BuildInitializations(graph, environments, cells, writes, InitializationMode::kPhased);
}
std::variant<std::uint64_t, CellInitializationError> VerifyPhasedCellInitializations(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, analysis::ClosureWrites writes, const CellInitializations& plan) {
  return VerifyInitializations(graph, environments, cells, writes, plan, InitializationMode::kPhased);
}
}  // namespace abcd::source

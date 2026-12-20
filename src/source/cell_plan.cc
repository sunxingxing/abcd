// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cell_plan.h"
#include "../phase_arena.h"
#include <memory_resource>
#include "../analysis/method_analysis_context.h"
#include "abcd/analysis/environment_renewal.h"
#include "function_object.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <tuple>

namespace abcd::source {
namespace {
using Error = CellError;
enum class CellFlow { kNormal, kPhased };
void Require(bool condition, Error error) { if (!condition) throw error; }
auto Key(const CellStorage& storage) {
  // The variant discriminator keeps local allocation sites disjoint from
  // numerically equal incoming depths. Slot spelling is never consulted.
  if (const auto* local = std::get_if<AllocatedCell>(&storage))
    return std::tuple(storage.index(), local->allocation.value, local->slot.value);
  const auto& incoming = std::get<IncomingCell>(storage);
  return std::tuple(storage.index(), incoming.depth.value, incoming.slot.value);
}
// One immutable input pair per build or standalone verification. Never
// carry this proof into a later call, even with the same revision numbers.
struct CheckedEnvironment {
  const analysis::ValueProgram& graph;
  const analysis::ValueEnvironments& environments;
  const CellFlow flow;

  CheckedEnvironment(const analysis::ValueProgram& program, const analysis::ValueEnvironments& values,
                     CellFlow kind) : graph(program), environments(values), flow(kind) {
    const auto checked = flow == CellFlow::kPhased
        ? analysis::VerifyPhasedValueEnvironments(graph, environments)
        : analysis::VerifyValueEnvironments(graph, environments);
    if (const auto* error = std::get_if<analysis::ValueEnvironmentError>(&checked)) {
      if (*error == analysis::ValueEnvironmentError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == analysis::ValueEnvironmentError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kEnvironment;
    }
  }
};
std::vector<analysis::OpId> Allocations(const analysis::ValueEnvironments& environments) {
  std::vector<analysis::OpId> result;
  result.resize(environments.flow.environments.Size());
  for (const auto& item : environments.flow.allocations) {
    result[item.environment.value] = {item.instruction};
  }
  return result;
}
CellStorage Storage(const analysis::LexicalBinding& binding, std::span<const analysis::OpId> allocations) {
  if (const auto* local = std::get_if<analysis::EnvironmentId>(&binding.environment)) {
    Require(local->value < allocations.size(), Error::kStorage);
    return AllocatedCell{allocations[local->value], binding.slot};
  }
  return IncomingCell{std::get<analysis::CapturedDepth>(binding.environment), binding.slot};
}
void BindingStorage(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments, const CellStorage& storage) {
  if(const auto* local=std::get_if<AllocatedCell>(&storage)) {
    Require(local->allocation.value<graph.ops.size()&&local->allocation.value<environments.flow.before.size()&&
        environments.flow.before[local->allocation.value],Error::kStorage);
    const auto& op=graph.ops[local->allocation.value];const auto* push=std::get_if<analysis::ValueEnvironmentPush>(&op.operation);
    Require(op.life==analysis::ValueLife::kLive&&push&&local->slot.value<push->slots,Error::kStorage);
  }
}
CellAccessKind Kind(const analysis::ValueOp& op) {
  Require(op.life == analysis::ValueLife::kLive, Error::kAccess);
  if (std::holds_alternative<analysis::ValueLexicalLoad>(op.operation)) {
    Require(op.result.has_value() && op.use_count == 0, Error::kAccess);
    return CellAccessKind::kLoad;
  }
  Require(std::holds_alternative<analysis::ValueLexicalStore>(op.operation) &&
      !op.result && op.use_count == 1, Error::kAccess);
  return CellAccessKind::kStore;
}
struct Candidate { CellStorage storage; std::optional<CellAccess> access; };
CellStorage DemandStorage(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments, std::span<const analysis::OpId> allocations,
    const CellDemand& demand) {
  Require(demand.creation.value < graph.ops.size(), Error::kAccess);
  const auto& op = graph.ops[demand.creation.value];
  Require(op.life == analysis::ValueLife::kLive && CapturesEnvironment(op.operation) &&
      demand.creation.value < environments.flow.before.size() &&
      environments.flow.before[demand.creation.value], Error::kAccess);
  const auto resolved = environments.flow.environments.ResolveCapture(
      *environments.flow.before[demand.creation.value], demand.captured.depth, demand.captured.slot);
  const auto* binding = std::get_if<analysis::LexicalBinding>(&resolved);
  Require(binding != nullptr, Error::kStorage);
  return Storage(*binding, allocations);
}
}  // namespace

std::optional<CellId> FindCell(const CellPlan& plan, const CellStorage& storage) {
  const auto found = std::lower_bound(plan.cells.begin(), plan.cells.end(), storage,
      [](const Cell& cell, const CellStorage& key) { return Key(cell.storage) < Key(key); });
  if (found == plan.cells.end() || Key(found->storage) != Key(storage)) return {};
  return CellId{static_cast<std::uint32_t>(found - plan.cells.begin())};
}
const RenewedCellBinding* FindRenewedCell(const CellPlan& plan, CellId cell) {
  const auto it = std::lower_bound(plan.renewals.begin(), plan.renewals.end(), cell,
      [](const RenewedCellBinding& row, CellId key) { return row.cell < key; });
  return it != plan.renewals.end() && it->cell == cell ? &*it : nullptr;
}
std::optional<CellId> FindDemandCell(const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments, const CellPlan& plan, const CellDemand& demand) {
  if (demand.creation.value >= graph.ops.size() || demand.creation.value >= environments.flow.before.size() ||
      !environments.flow.before[demand.creation.value]) return {};
  const auto& op = graph.ops[demand.creation.value];
  if (op.life != analysis::ValueLife::kLive || !CapturesEnvironment(op.operation))
    return {};
  const auto resolved = environments.flow.environments.ResolveCapture(
      *environments.flow.before[demand.creation.value], demand.captured.depth, demand.captured.slot);
  const auto* binding = std::get_if<analysis::LexicalBinding>(&resolved);
  if (!binding) return {};
  if (const auto* local = std::get_if<analysis::EnvironmentId>(&binding->environment)) {
    if (local->value >= plan.allocations.size()) return {};
    return FindCell(plan, AllocatedCell{plan.allocations[local->value], binding->slot});
  }
  return FindCell(plan, IncomingCell{std::get<analysis::CapturedDepth>(binding->environment), binding->slot});
}

namespace {
template <class Visit>
void RenewalBindings(const analysis::ValueProgram& graph, const CellPlan& plan, Visit visit) {
  if (!graph.environment_renewal) return;
  const auto& owner = *graph.environment_renewal;
  const auto& proof = owner.proof;
  const auto op_at = [&](analysis::ExceptionNodeId phase) {
    Require(owner.flow && phase.value < owner.flow->nodes.size(), Error::kEnvironment);
    const auto instruction = owner.flow->nodes[phase.value].instruction;
    Require(instruction.value < graph.input.sites.size(), Error::kEnvironment);
    const auto op = graph.input.sites[instruction.value];
    Require(op && op->value < graph.ops.size(), Error::kEnvironment);
    const auto& operation = graph.ops[op->value];
    Require(operation.life == analysis::ValueLife::kLive &&
                operation.origin.value < graph.origins.size() &&
                graph.origins[operation.origin.value].site.value == instruction.value,
            Error::kEnvironment);
    return *op;
  };
  const auto cell_at = [&](analysis::EnvironmentId family, analysis::LexicalSlot slot) {
    Require(family.value < proof.allocations.size() && family.value < plan.allocations.size(), Error::kStorage);
    const auto& physical = proof.allocations[family.value];
    const auto allocation = op_at({physical.instruction});
    Require(physical.environment == family && plan.allocations[family.value] == allocation, Error::kStorage);
    const auto cell = FindCell(plan, AllocatedCell{allocation, slot});
    Require(cell.has_value(), Error::kStorage);
    return *cell;
  };
  for (const auto& reset : proof.resets) {
    const auto cell = cell_at(reset.family, {reset.slot});
    const auto initializer = op_at(reset.initializer);
    Require(plan.operations[initializer.value] == cell, Error::kAccess);
    Require(Kind(graph.ops[initializer.value]) == CellAccessKind::kStore, Error::kAccess);
    visit(RenewedCellBinding{cell, reset.family, {reset.slot}, ResetCellBinding{initializer}});
  }
  for (const auto& carry : proof.carries) {
    const auto cell = cell_at(carry.family, {carry.slot});
    visit(RenewedCellBinding{cell, carry.family, {carry.slot}, CarriedCellBinding{carry.reset_witness}});
  }
}

std::size_t RenewalBindingCount(const analysis::ValueProgram& graph) {
  if (!graph.environment_renewal) return 0;
  const auto& proof = graph.environment_renewal->proof;
  return proof.resets.size() + proof.carries.size();
}

void CheckPlan(const CheckedEnvironment& input, const CellPlan& plan) {
  const auto& [graph, environments, flow] = input;
  Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
  Require(plan.operations.size() == graph.ops.size() && plan.accesses.size() == environments.flow.bindings.size(),
          Error::kCoverage);
  // Environment verification proves a bijection of allocation IDs. Verify
  // the plan's inverse directly against each original allocation site.
  const auto& allocations = plan.allocations;
  Require(allocations.size() == environments.flow.allocations.size(), Error::kStorage);
  for (const auto& site : environments.flow.allocations)
    Require(site.environment.value < allocations.size() &&
            allocations[site.environment.value].value == site.instruction, Error::kStorage);
  PhaseArena scratch;
  std::pmr::vector<std::uint8_t> seen{&scratch}, demanded{&scratch};
  if (!plan.accesses.empty()) seen.resize(graph.ops.size());
  if (!plan.demands.empty() || !plan.entry_demands.empty() || !plan.binding_demands.empty())
    demanded.resize(plan.cells.size());
  // Validate sort order before binary searching caller-supplied cells.
  for (std::size_t c = 1; c < plan.cells.size(); ++c) {
    Require(Key(plan.cells[c - 1].storage) < Key(plan.cells[c].storage), Error::kStorage);
  }
  for (const auto& demand : plan.demands) {
    const auto storage = DemandStorage(graph, environments, allocations, demand);
    const auto cell = FindCell(plan, storage);
    Require(cell.has_value(), Error::kStorage);
    demanded[cell->value] = 1;
  }
  for (const auto& demand : plan.entry_demands) {
    const auto cell = FindCell(plan, demand);
    Require(cell.has_value(), Error::kStorage);
    demanded[cell->value] = 1;
  }
  Require(flow==CellFlow::kNormal||plan.binding_demands.empty(),Error::kAccess);
  for(const auto& demand:plan.binding_demands) {
    BindingStorage(graph,environments,demand);
    const auto cell=FindCell(plan,demand);Require(cell.has_value(),Error::kStorage);demanded[cell->value]=1;
  }
  std::size_t next = 0;
  for (std::size_t c = 0; c < plan.cells.size(); ++c) {
    const auto& cell = plan.cells[c];
    const bool required = !demanded.empty() && demanded[c];
    Require(c <= std::numeric_limits<std::uint32_t>::max() && cell.first == next && (cell.count != 0 || required) &&
        cell.count <= plan.accesses.size() - next, Error::kCoverage);
    std::optional<analysis::OpId> previous;
    bool observed = required;
    for (std::uint32_t i = 0; i < cell.count; ++i) {
      const auto& access = plan.accesses[next++];
      Require(access.operation.value < graph.ops.size() && !seen[access.operation.value] &&
          (!previous || *previous < access.operation), Error::kAccess);
      const auto& op = graph.ops[access.operation.value];
      Require(access.kind == Kind(op) && plan.operations[access.operation.value] == CellId{static_cast<std::uint32_t>(c)}, Error::kAccess);
      if (access.kind == CellAccessKind::kStore) {
        const auto& use = graph.uses[op.first_use.value];
        Require(use.role == analysis::OperandRole::kStoredValue && use.purpose == analysis::ReadPurpose::kOperand, Error::kAccess);
      }
      observed |= access.kind == CellAccessKind::kLoad;
      seen[access.operation.value] = 1; previous = access.operation;
    }
    Require(cell.observed == observed, Error::kCoverage);
  }
  Require(next == plan.accesses.size(), Error::kCoverage);
  for (const auto& binding : environments.flow.bindings) {
    const auto cell = plan.operations[binding.instruction];
    Require(cell && cell->value < plan.cells.size() && !seen.empty() && seen[binding.instruction] &&
        Key(plan.cells[cell->value].storage) == Key(Storage(binding.binding, allocations)), Error::kStorage);
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    Require(plan.operations[i].has_value() == (!seen.empty() && seen[i] != 0), Error::kCoverage);
  }
  Require(plan.renewals.size() == RenewalBindingCount(graph), Error::kCoverage);
  for (std::size_t i = 1; i < plan.renewals.size(); ++i) {
    Require(plan.renewals[i - 1].cell < plan.renewals[i].cell, Error::kStorage);
  }
  RenewalBindings(graph, plan, [&](const RenewedCellBinding& expected) {
    const auto* actual = FindRenewedCell(plan, expected.cell);
    Require(actual && *actual == expected, Error::kStorage);
  });
}

std::variant<std::uint64_t, CellError> VerifyPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& plan, CellFlow flow) {
  try {
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    CheckPlan(CheckedEnvironment(graph, environments, flow), plan);
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<CellPlan, CellError> BuildPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments, CellFlow flow, std::span<const CellDemand> demands = {},
    std::span<const IncomingCell> entry_demands = {}, std::span<const CellStorage> binding_demands = {}) {
  try {
    const analysis::EnsureMethodAnalysis method_analysis(graph);
    const CheckedEnvironment input(graph, environments, flow);
    Require(environments.flow.bindings.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    auto allocations = Allocations(environments);
    PhaseArena scratch;
    std::pmr::vector<Candidate> candidates{&scratch};
    Require(demands.size() <= std::numeric_limits<std::uint32_t>::max() - environments.flow.bindings.size(), Error::kResourceLimit);
    const auto body_count = environments.flow.bindings.size() + demands.size();
    Require(entry_demands.size() <= std::numeric_limits<std::uint32_t>::max() - body_count, Error::kResourceLimit);
    const auto entry_count=body_count+entry_demands.size();
    Require(binding_demands.size()<=std::numeric_limits<std::uint32_t>::max()-entry_count,Error::kResourceLimit);
    Require(flow==CellFlow::kNormal||binding_demands.empty(),Error::kAccess);
    candidates.reserve(entry_count + binding_demands.size());
    for (std::size_t i = 0; i < environments.flow.bindings.size(); ++i) {
      const auto& binding = environments.flow.bindings[i];
      candidates.push_back({Storage(binding.binding, allocations),
                            CellAccess{{binding.instruction}, Kind(graph.ops[binding.instruction])}});
    }
    for (const auto& demand : demands)
      candidates.push_back({DemandStorage(graph, environments, allocations, demand), {}});
    for (const auto& entry : entry_demands) candidates.push_back({entry, {}});
    for (const auto& binding : binding_demands) {
      BindingStorage(graph, environments, binding);
      candidates.push_back({binding, {}});
    }
    std::sort(candidates.begin(), candidates.end(), [&](const auto& a, const auto& b) {
      return std::tuple(Key(a.storage), a.access ? std::optional{a.access->operation} : std::nullopt) <
          std::tuple(Key(b.storage), b.access ? std::optional{b.access->operation} : std::nullopt);
    });
    std::size_t count = 0;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      count += i == 0 || Key(candidates[i - 1].storage) != Key(candidates[i].storage);
    }
    CellPlan plan{graph.revision, graph.cfg_revision};
    plan.cells.resize(count); plan.accesses.resize(environments.flow.bindings.size()); plan.operations.resize(graph.ops.size());
    plan.demands.resize(demands.size());
    std::copy(demands.begin(), demands.end(), plan.demands.begin());
    plan.entry_demands.resize(entry_demands.size());
    std::copy(entry_demands.begin(), entry_demands.end(), plan.entry_demands.begin());
    plan.binding_demands.resize(binding_demands.size());
    std::copy(binding_demands.begin(),binding_demands.end(),plan.binding_demands.begin());
    count = 0;
    std::size_t access = 0;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      const auto& candidate = candidates[i];
      if (i == 0 || Key(candidates[i - 1].storage) != Key(candidate.storage))
        plan.cells[count++] = {candidate.storage, static_cast<std::uint32_t>(access), 0};
      auto& cell = plan.cells[count - 1];
      cell.observed |= !candidate.access || candidate.access->kind == CellAccessKind::kLoad;
      if (!candidate.access) continue;
      ++cell.count; plan.accesses[access++] = *candidate.access;
      plan.operations[candidate.access->operation.value] = CellId{static_cast<std::uint32_t>(count - 1)};
    }
    plan.allocations = std::move(allocations);
    plan.renewals.resize(RenewalBindingCount(graph));
    std::size_t renewal = 0;
    RenewalBindings(graph, plan, [&](RenewedCellBinding binding) {
      plan.renewals[renewal++] = std::move(binding);
    });
    std::sort(plan.renewals.begin(), plan.renewals.end(), [&](const auto& a, const auto& b) {
      return a.cell < b.cell;
    });
    CheckPlan(input, plan);
    return plan;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<CellPlan, CellError> BuildCellPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments) {
  return BuildPlan(graph, environments, CellFlow::kNormal);
}
std::variant<std::uint64_t, CellError> VerifyCellPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& plan) {
  return VerifyPlan(graph, environments, plan, CellFlow::kNormal);
}
std::variant<CellPlan, CellError> BuildDemandedCellPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    std::span<const CellDemand> demands,
    std::span<const IncomingCell> entry_demands, std::span<const CellStorage> binding_demands) {
  return BuildPlan(graph, environments, CellFlow::kNormal, demands, entry_demands, binding_demands);
}
std::variant<CellPlan, CellError> BuildPhasedCellPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments) {
  return BuildPlan(graph, environments, CellFlow::kPhased);
}
std::variant<std::uint64_t, CellError> VerifyPhasedCellPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& plan) {
  return VerifyPlan(graph, environments, plan, CellFlow::kPhased);
}
std::variant<CellPlan, CellError> BuildDemandedPhasedCellPlan(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    std::span<const CellDemand> demands,
    std::span<const IncomingCell> entry_demands) {
  return BuildPlan(graph, environments, CellFlow::kPhased, demands, entry_demands);
}
}  // namespace abcd::source

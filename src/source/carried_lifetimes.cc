// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "carried_lifetimes.h"

#include <algorithm>
#include <bit>

#include "exception_tree.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = CarryPlacementError;

void Need(bool condition, Error error,
          std::optional<ExceptionNodeId> phase = {}) {
  if (!condition) throw CarryPlacementFailure{error, phase};
}

template <class T>
void Retain(TreeCheckBudget& budget, const std::vector<T>& rows) {
  budget.Admit(rows.capacity(), sizeof(T));
}

struct Bounds {
  std::uint32_t first = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t last = 0;
  void Include(std::uint32_t point) {
    first = std::min(first, point);
    last = std::max(last, point);
  }
};

// Lexical, not CFG, ancestry: handlers and arms participate in exactly the
// scopes emitted by checked control. Bounds of observations are reduced once
// per family, then lifted through the loop forest in logarithmic time.
class ScopeIndex {
 public:
  ScopeIndex(const CellLifetimes& scopes, const ControlPlan& control,
             TreeCheckBudget& budget) {
    Need(!scopes.scopes.empty(), Error::kOwner);
    const auto count = scopes.scopes.size();
    budget.Array(order_, count);
    budget.Array(end_, count);
    budget.Array(owner_, count);
    budget.Array(at_, count);
    budget.Array(loop_scopes_, control.loops.size());
    std::vector<std::optional<CellScopeId>> child, sibling;
    std::vector<CellScopeId> path;
    budget.Array(child, count);
    budget.Array(sibling, count);
    budget.Array(path, count);
    Need(!scopes.scopes.front().parent, Error::kOwner);
    for (std::uint32_t i = 1; i < count; ++i) {
      budget.Step();
      const auto& scope = scopes.scopes[i];
      Need(scope.parent && scope.parent->value < i, Error::kOwner);
      const auto p = scope.parent->value;
      sibling[i] = child[p];
      child[p] = CellScopeId{i};
      owner_[i] = owner_[p];
      if (const auto* loop = std::get_if<CellLoopScope>(&scope.origin)) {
        Need(loop->loop.value < loop_scopes_.size() && !loop_scopes_[loop->loop.value],
             Error::kOwner);
        loop_scopes_[loop->loop.value] = CellScopeId{i};
        owner_[i] = loop->loop;
      }
    }
    std::uint32_t clock = 0;
    std::size_t depth = 0;
    auto next = std::optional<CellScopeId>{CellScopeId{0}};
    while (next || depth) {
      budget.Step();
      if (next) {
        const auto scope = *next;
        path[depth++] = scope;
        order_[scope.value] = clock;
        at_[clock++] = scope;
        next = child[scope.value];
      } else {
        const auto scope = path[--depth];
        end_[scope.value] = clock;
        next = sibling[scope.value];
      }
    }
    Need(clock == count, Error::kOwner);
    const auto loops = control.loops.size();
    levels_ = std::bit_width(loops);
    Need(!levels_ || loops <= std::numeric_limits<std::size_t>::max() / levels_,
         Error::kResourceLimit);
    budget.Array(ancestors_, loops * levels_);
    for (std::uint32_t i = 0; i < loops; ++i) {
      budget.Step();
      if (!loop_scopes_[i]) continue;
      const auto scope = *loop_scopes_[i];
      const auto p = scopes.scopes[scope.value].parent;
      if (p) ancestors_[i] = owner_[p->value];
    }
    for (std::size_t level = 1; level < levels_; ++level) {
      for (std::size_t i = 0; i < loops; ++i) {
        budget.Step();
        const auto middle = ancestors_[(level - 1) * loops + i];
        if (middle) ancestors_[level * loops + i] =
            ancestors_[(level - 1) * loops + middle->value];
      }
    }
  }

  std::uint32_t Order(CellScopeId scope) const {
    Need(scope.value < order_.size(), Error::kOwner);
    return order_[scope.value];
  }
  CellScopeId Scope(LoopId loop) const { return *loop_scopes_[loop.value]; }
  bool Encloses(CellScopeId owner, std::uint32_t point) const {
    return Order(owner) <= point && point < end_[owner.value];
  }
  std::optional<LoopId> EnclosingLoop(Bounds bounds, TreeCheckBudget& budget) const {
    if (bounds.first >= at_.size()) return {};
    const auto inner = owner_[at_[bounds.first].value];
    if (!inner || Encloses(Scope(*inner), bounds.last)) return inner;
    auto low = *inner;
    for (std::size_t level = levels_; level-- > 0;) {
      budget.Step();
      const auto parent = ancestors_[level * loop_scopes_.size() + low.value];
      if (parent && !Encloses(Scope(*parent), bounds.last)) low = *parent;
    }
    return ancestors_[low.value];
  }

 private:
  std::vector<std::uint32_t> order_, end_;
  std::vector<CellScopeId> at_;
  std::vector<std::optional<CellScopeId>> loop_scopes_;
  std::vector<std::optional<LoopId>> owner_, ancestors_;
  std::size_t levels_ = 0;
};

struct Slot {
  EnvironmentId family;
  std::uint16_t slot;
  CellId cell;
  ExceptionNodeId observation;
};
struct FamilyInput {
  EnvironmentId family;
  std::span<const Slot> slots;
  Bounds activations;
};

class LifetimeBuilder {
 public:
  LifetimeBuilder(const ValueProgram& graph, const ValueEnvironments& environments,
                  const CellPlan& cells, const CellLifetimes& scopes,
                  const ExceptionTreeInput& exceptions, SemanticBudget limits)
      : graph_(graph), environments_(environments), cells_(cells), scopes_(scopes),
        exceptions_(exceptions), control_(exceptions.control.skeleton), budget_(limits) {}

  CarriedLifetimes Run(std::span<const ValueId> canonical) {
    result_.revision = graph_.revision;
    result_.cfg_revision = graph_.cfg_revision;
    if (!graph_.environment_renewal || graph_.environment_renewal->proof.carries.empty()) {
      for (const auto& binding : cells_.renewals) {
        budget_.Step();
        Need(!std::holds_alternative<CarriedCellBinding>(binding.binding), Error::kInput);
      }
      return std::move(result_);
    }
    Need(graph_.environment_renewal->flow && graph_.environment_renewal->ssa &&
         environments_.flow.renewal == graph_.environment_renewal &&
         environments_.revision == graph_.revision && environments_.cfg_revision == graph_.cfg_revision &&
         cells_.revision == graph_.revision && cells_.cfg_revision == graph_.cfg_revision &&
         scopes_.revision == graph_.revision && scopes_.cfg_revision == graph_.cfg_revision &&
         control_.revision == graph_.revision && control_.cfg_revision == graph_.cfg_revision &&
         cells_.operations.size() == graph_.ops.size() &&
         scopes_.blocks.size() == graph_.blocks.size() && graph_.phases.size() == graph_.blocks.size() &&
         (canonical.empty() || canonical.size() == graph_.values.size()), Error::kInput);
    budget_.Array(result_.cells, cells_.cells.size());
    budget_.Array(result_.operations, graph_.ops.size());
    const auto& raw = *graph_.environment_renewal;
    Slots(raw.proof);
    const auto before = budget_.ActiveBytes();
    std::size_t index_bytes;
    {
      const ScopeIndex index(scopes_, control_, budget_);
      index_bytes = budget_.ActiveBytes() - before;
      Observations(raw.proof, index, canonical);
      budget_.Array(result_.families, families_.size());
      for (std::size_t i = 0; i < families_.size(); ++i)
        Family(i, raw, index);
    }
    budget_.Release(index_bytes);
    Ranges();
    result_.allocated_bytes = budget_.ActiveBytes() - Scratch();
    result_.work = budget_.Work();
    return std::move(result_);
  }

 private:
  std::size_t Scratch() const {
    return slots_.capacity() * sizeof(Slot) + families_.capacity() * sizeof(FamilyInput) +
           raw_families_.capacity() * sizeof(decltype(raw_families_)::value_type);
  }

  CellScopeId OperationScope(OpId op) const {
    Need(op.value < graph_.ops.size(), Error::kOwner);
    const auto block = graph_.ops[op.value].block;
    Need(block.value < scopes_.blocks.size() && scopes_.blocks[block.value], Error::kOwner);
    return *scopes_.blocks[block.value];
  }

  void Slots(const EnvironmentRenewal& proof) {
    budget_.Array(slots_, proof.carries.size());
    std::size_t count = 0;
    for (const auto& binding : cells_.renewals) {
      budget_.Step();
      const auto* carry = std::get_if<CarriedCellBinding>(&binding.binding);
      if (!carry) continue;
      Need(count < slots_.size() && binding.cell.value < cells_.cells.size(),
           Error::kInput, carry->observation);
      const auto& cell = cells_.cells[binding.cell.value];
      const auto* allocation = std::get_if<AllocatedCell>(&cell.storage);
      Need(allocation && allocation->slot.value == binding.slot.value &&
           binding.family.value < proof.allocations.size(), Error::kInput, carry->observation);
      const auto representative = CarriedWorkingOperation(
          graph_, {proof.allocations[binding.family.value].instruction});
      Need(representative && allocation->allocation == representative->first,
           Error::kInput, carry->observation);
      slots_[count++] = {binding.family, binding.slot.value, binding.cell, carry->observation};
    }
    Need(count == slots_.size(), Error::kInput);
    std::sort(slots_.begin(), slots_.end(), [&](const auto& a, const auto& b) {
      budget_.Step();
      return std::pair{a.family, a.slot} < std::pair{b.family, b.slot};
    });
    std::size_t family_count = 0;
    for (std::size_t i = 0; i < count; ++i) {
      budget_.Step();
      const auto& slot = slots_[i];
      const auto& raw = proof.carries[i];
      Need(slot.family == raw.family && slot.slot == raw.slot &&
           slot.observation == raw.reset_witness, Error::kInput, raw.reset_witness);
      if (!i || slot.family != slots_[i - 1].family) ++family_count;
    }
    budget_.Array(families_, family_count);
    budget_.Array(raw_families_, proof.families.size());
    std::size_t first = 0;
    for (std::uint32_t f = 0; f < family_count; ++f) {
      const auto family = slots_[first].family;
      Need(family.value < raw_families_.size(), Error::kInput);
      raw_families_[family.value] = f;
      std::size_t last = first;
      while (last < count && slots_[last].family == family) {
        budget_.Step();
        const auto cell = slots_[last++].cell;
        Need(!result_.cells[cell.value], Error::kInput);
        result_.cells[cell.value] = CarriedSlotLifetime{cell, f, {}};
      }
      families_[f] = {family, std::span(slots_).subspan(first, last - first), {}};
      first = last;
    }
  }

  void ObserveActivation(std::uint32_t family, OpId op, const ScopeIndex& index) {
    families_[family].activations.Include(index.Order(OperationScope(op)));
  }

  void Observations(const EnvironmentRenewal& proof, const ScopeIndex& index,
                    std::span<const ValueId> canonical) {
    for (const auto& slot : slots_) {
      const auto id = slot.cell;
      const auto& cell = cells_.cells[id.value];
      Need(cell.first <= cells_.accesses.size() && cell.count <= cells_.accesses.size() - cell.first,
           Error::kInput);
      for (const auto& access : std::span(cells_.accesses).subspan(cell.first, cell.count)) {
        budget_.Step();
        const auto op = access.operation;
        Need(op.value < result_.operations.size() && !result_.operations[op.value] &&
             cells_.operations[op.value] == id, Error::kInput);
        const auto kind = access.kind == CellAccessKind::kLoad ?
            CarriedAccessKind::kLoad : CarriedAccessKind::kStore;
        result_.operations[op.value] = CarriedAccess{id, kind, {}, {}};
      }
    }
    for (const auto& demand : cells_.demands) {
      budget_.Step(1 + std::bit_width(cells_.cells.size()) + 2 * std::numeric_limits<std::uint32_t>::digits);
      const auto cell = FindDemandCell(graph_, environments_, cells_, demand);
      Need(cell && cell->value < result_.cells.size(), Error::kInput);
      if (const auto& binding = result_.cells[cell->value])
        ObserveActivation(binding->family, demand.creation, index);
    }
    for (const auto& event : proof.events) {
      budget_.Step();
      Need(event.old_environment.value < proof.families.size(), Error::kInput, event.allocation);
      const auto family = proof.families[event.old_environment.value];
      Need(family.value < raw_families_.size(), Error::kInput, event.allocation);
      const auto f = raw_families_[family.value];
      if (!f) continue;
      const auto replaced = CarriedWorkingOperation(graph_, event.allocation);
      Need(replaced && std::holds_alternative<ValueEnvironmentPush>(graph_.ops[replaced->first.value].operation),
           Error::kTransport, event.allocation);
      ObserveActivation(*f, replaced->first, index);
    }
    if (canonical.empty()) return;
    for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
      budget_.Step();
      const auto& op = graph_.ops[i];
      if (op.life != ValueLife::kLive || !std::holds_alternative<ValueGuard>(op.operation)) continue;
      Need(op.first_use.value <= graph_.uses.size() &&
           op.use_count <= graph_.uses.size() - op.first_use.value, Error::kInput);
      for (const auto& use : std::span(graph_.uses).subspan(op.first_use.value, op.use_count)) {
        budget_.Step();
        if (use.role != OperandRole::kGuardValue) continue;
        const auto* value = std::get_if<ValueId>(&use.operand);
        if (!value) continue;
        Need(value->value < canonical.size() && canonical[value->value].value < graph_.values.size(),
             Error::kInput);
        const auto& root = graph_.values[canonical[value->value].value];
        const auto* result = std::get_if<OpResult>(&root.origin);
        if (!result || result->op.value >= result_.operations.size()) continue;
        const auto& load = result_.operations[result->op.value];
        if (!load || load->kind != CarriedAccessKind::kLoad) continue;
        Need(!result_.operations[i], Error::kInput);
        result_.operations[i] = CarriedAccess{load->cell, CarriedAccessKind::kGuard, {}, result->op};
      }
    }
  }

  void Family(std::size_t i, const EnvironmentRenewalEvidence& raw, const ScopeIndex& index) {
    const auto& input = families_[i];
    // Captures and replacement allocations fix the lexical owner. Ordinary
    // accesses restrict it only after the raw paths establish their generation.
    const auto loop = index.EnclosingLoop(input.activations, budget_);
    Need(loop.has_value(), Error::kOwner);
    const auto& control = control_.loops[loop->value];
    Need(control.wrapper.value < control_.nodes.size() && control.body.value < control_.nodes.size(),
         Error::kOwner);
    const auto* wrapper = std::get_if<LoopControl>(&control_.nodes[control.wrapper.value].synthetic);
    Need(wrapper && wrapper->loop == *loop, Error::kOwner);
    const auto scope = index.Scope(*loop);
    const auto work = ExceptionNodeBlock(exceptions_, {control.header.value});
    Need(work && work->value < graph_.phases.size() && scopes_.blocks[work->value] &&
         index.Encloses(scope, index.Order(*scopes_.blocks[work->value])), Error::kOwner);
    const auto& phase = graph_.phases[work->value];
    Need(phase.input.value < raw.flow->nodes.size() &&
         phase.reachability == PhaseReachability::kReachable, Error::kOwner, phase.input);
    const auto& header = raw.flow->nodes[phase.input.value];
    Need(phase.phase == header.phase && phase.instruction.value == header.instruction.value,
         Error::kOwner, phase.input);
    auto verified = ProveCarryLoopPlacement(raw, input.family, phase.input, budget_.Remaining());
    if (const auto* failure = std::get_if<CarryPlacementFailure>(&verified)) throw *failure;
    auto placement = std::get<CarryLoopPlacement>(std::move(verified));
    budget_.Step(placement.work);
    Retain(budget_, placement.first_allocations);
    Retain(budget_, placement.restores);
    Retain(budget_, placement.entries);
    Retain(budget_, placement.pending_accesses);
    Retain(budget_, placement.transfers);
    auto& out = result_.families[i];
    out.loop = *loop;
    out.body = control.body;
    out.scope = scope;
    budget_.Array(out.seeds, placement.first_allocations.size());
    for (std::size_t s = 0; s < out.seeds.size(); ++s) {
      budget_.Step();
      const auto seed = placement.first_allocations[s];
      const auto mapped = CarriedWorkingOperation(graph_, seed);
      Need(mapped && std::holds_alternative<ValueEnvironmentPush>(graph_.ops[mapped->first.value].operation),
           Error::kTransport, seed);
      const auto site = OperationScope(mapped->first);
      // A seed is emitted at its successful original allocation. Branch-specific
      // seeds can share a private pending during convergence. A seed in the
      // same repeating body would change the current activation mid-iteration.
      Need(!index.Encloses(scope, index.Order(site)), Error::kOwner, seed);
      out.seeds[s] = mapped->first;
    }
    auto bound = BindCarryWorkingTransport(graph_, placement, budget_.Remaining());
    if (const auto* failure = std::get_if<CarryPlacementFailure>(&bound)) throw *failure;
    auto transport = std::get<CarryWorkingTransport>(std::move(bound));
    budget_.Step(transport.work);
    Retain(budget_, transport.transfers);
    for (std::uint32_t t = 0; t < transport.transfers.size(); ++t) {
      budget_.Step(1 + std::bit_width(input.slots.size()));
      const auto& transfer = transport.transfers[t];
      const auto found = std::lower_bound(input.slots.begin(), input.slots.end(), transfer.slot,
          [](const auto& slot, auto key) { return slot.slot < key; });
      const auto& origin = placement.transfers[t];
      auto& snapshot = result_.operations[transfer.snapshot_op.value];
      auto& restore = result_.operations[transfer.restore_op.value];
      Need(found != input.slots.end() && found->slot == transfer.slot &&
           snapshot && restore && snapshot->cell == found->cell && restore->cell == found->cell &&
           snapshot->kind == CarriedAccessKind::kLoad && restore->kind == CarriedAccessKind::kStore,
           Error::kTransport, origin.restore_before);
      snapshot->kind = CarriedAccessKind::kSnapshot;
      snapshot->transfer = t;
      restore->kind = CarriedAccessKind::kRestore;
      restore->transfer = t;
    }
    for (const auto& access : placement.pending_accesses) {
      budget_.Step();
      const auto site = raw.flow->nodes[access.before.value].instruction;
      Need(site.value < graph_.input.sites.size(), Error::kInput, access.before);
      const auto op = graph_.input.sites[site.value];
      Need(op && op->value < result_.operations.size(), Error::kInput, access.before);
      auto& bound_access = result_.operations[op->value];
      const auto& working = graph_.ops[op->value];
      Need(bound_access && !bound_access->pending &&
               result_.cells[bound_access->cell.value]->family == i &&
               std::get<AllocatedCell>(cells_.cells[bound_access->cell.value].storage).slot.value == access.slot &&
               graph_.phases[working.block.value].input == access.before &&
               (bound_access->kind == CarriedAccessKind::kLoad || bound_access->kind == CarriedAccessKind::kStore),
           Error::kTransport, access.before);
      bound_access->pending = true;
    }
    for (const auto& slot : input.slots) {
      budget_.Step();
      result_.cells[slot.cell.value]->loop = *loop;
      const auto& cell = cells_.cells[slot.cell.value];
      for (const auto& access : std::span(cells_.accesses).subspan(cell.first, cell.count)) {
        budget_.Step();
        const auto& placed = *result_.operations[access.operation.value];
        Need(placed.pending || index.Encloses(scope, index.Order(OperationScope(access.operation))),
             Error::kOwner, graph_.phases[graph_.ops[access.operation.value].block.value].input);
      }
    }
    out.placement = std::move(placement);
    out.transfers = std::move(transport.transfers);
  }

  void RangeStorage(std::vector<CarriedCellRange>& ranges, std::vector<CellId>& storage) {
    std::uint32_t first = 0;
    for (auto& range : ranges) {
      budget_.Step();
      Need(range.count <= std::numeric_limits<std::uint32_t>::max() - first,
           Error::kResourceLimit);
      range.first = first;
      first += range.count;
      range.count = 0;
    }
    budget_.Array(storage, first);
  }

  void Ranges() {
    budget_.Array(result_.seeds, graph_.ops.size());
    budget_.Array(result_.loops, control_.loops.size());
    for (std::size_t i = 0; i < families_.size(); ++i) {
      budget_.Step();
      const auto& family = result_.families[i];
      const auto slots = families_[i].slots.size();
      const auto add = [&](auto& range) {
        Need(slots <= std::numeric_limits<std::uint32_t>::max() - range.count,
             Error::kResourceLimit);
        range.count += static_cast<std::uint32_t>(slots);
      };
      add(result_.loops[family.loop.value]);
      for (const auto seed : family.seeds) {
        budget_.Step();
        add(result_.seeds[seed.value]);
      }
    }
    RangeStorage(result_.seeds, result_.seed_cells);
    RangeStorage(result_.loops, result_.loop_cells);
    for (const auto& cell : result_.cells) {
      budget_.Step();
      if (!cell) continue;
      const auto& family = result_.families[cell->family];
      auto& loop = result_.loops[cell->loop.value];
      result_.loop_cells[loop.first + loop.count++] = cell->cell;
      for (const auto seed : family.seeds) {
        budget_.Step();
        auto& range = result_.seeds[seed.value];
        result_.seed_cells[range.first + range.count++] = cell->cell;
      }
    }
  }

  const ValueProgram& graph_;
  const ValueEnvironments& environments_;
  const CellPlan& cells_;
  const CellLifetimes& scopes_;
  const ExceptionTreeInput& exceptions_;
  const ControlPlan& control_;
  TreeCheckBudget budget_;
  CarriedLifetimes result_;
  std::vector<Slot> slots_;
  std::vector<FamilyInput> families_;
  std::vector<std::optional<std::uint32_t>> raw_families_;
};

std::span<const CellId> CellsAt(std::span<const CarriedCellRange> ranges,
                              std::span<const CellId> storage, std::uint32_t key) {
  if (key >= ranges.size()) return {};
  const auto range = ranges[key];
  return storage.subspan(range.first, range.count);
}
}  // namespace

std::span<const CellId> CarriedLifetimes::SeedCells(OpId seed) const {
  return CellsAt(seeds, seed_cells, seed.value);
}
std::span<const CellId> CarriedLifetimes::LoopCells(LoopId loop) const {
  return CellsAt(loops, loop_cells, loop.value);
}

std::variant<CarriedLifetimes, CarryPlacementFailure> BuildCarriedLifetimes(
    const ValueProgram& graph, const ValueEnvironments& environments,
    const CellPlan& cells, const CellLifetimes& scopes, const ExceptionTreeInput& exceptions,
    SemanticBudget limits, std::span<const ValueId> canonical_values) {
  try {
    return LifetimeBuilder(graph, environments, cells, scopes, exceptions, limits).Run(canonical_values);
  } catch (const CarryPlacementFailure& failure) {
    return failure;
  } catch (TreeStructureError error) {
    return CarryPlacementFailure{error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
                                 error == TreeStructureError::kWorkLimit ? Error::kWorkLimit :
                                                                         Error::kOwner, {}};
  } catch (const std::bad_alloc&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return CarryPlacementFailure{Error::kResourceLimit, {}};
  }
}

}  // namespace abcd::source

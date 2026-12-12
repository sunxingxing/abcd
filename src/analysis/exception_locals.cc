// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/exception_locals.h"
#include "capture_writes.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <tuple>

#include "abcd/analysis/environment_renewal.h"

namespace abcd::analysis {
namespace {
bool Captures(const SemanticOperation& operation) {
  return std::holds_alternative<FunctionCreation>(operation) ||
         std::holds_alternative<ClassCreation>(operation) ||
         std::holds_alternative<BufferedObjectCreation>(operation) ||
         std::holds_alternative<BufferedArrayCreation>(operation);
}
}
std::variant<ExceptionLocals, ExceptionLocalFailure> ProveExceptionLocals(
    const ExceptionFlow& flow, const EnvironmentFlow& environments, SemanticBudget budget,
    std::span<const CapturePreservation> preserved, ClosureWrites writes, SendableStoreScopes sendable) {
  using Error = ExceptionLocalError;
  const auto fail = [](Error kind, abc::CodeOffset pc = {}) { return ExceptionLocalFailure{kind, pc}; };
  if (flow.nodes.empty() || flow.nodes.size() > UINT32_MAX ||
      flow.nodes.size() != environments.before.size()) return fail(Error::kInvalidEnvironment);
  if (writes != ClosureWrites::kUnknown && writes != ClosureWrites::kLanguage)
    return fail(Error::kInvalidEnvironment);
  try {
    if (environments.renewal) {
      const auto& e = *environments.renewal;
      if (e.flow.get() != &flow) return fail(Error::kInvalidEnvironment);
      const auto verified =
          VerifyRenewedEnvironmentFlow(e, environments, budget);
      if (!std::holds_alternative<std::uint64_t>(verified))
        return fail(Error::kInvalidEnvironment);
      const auto work = std::get<std::uint64_t>(verified);
      if (work > budget.work) return fail(Error::kInvalidEnvironment);
      budget.work -= work;
    }
    ExceptionLocals result;
    result.writes = writes;
    auto& plan = result.plan;
    const auto charge = [&](std::uint64_t units = 1) {
      if (units > budget.work - plan.work_units) throw fail(Error::kResourceLimit);
      plan.work_units += units;
    };
    std::size_t spent = 0;
    const auto reserve = [&]<class T>(std::vector<T>& storage, std::size_t count) {
      if (count > (budget.bytes - spent) / sizeof(T)) throw fail(Error::kResourceLimit);
      storage.reserve(count);
      if (storage.capacity() > (budget.bytes - spent) / sizeof(T)) throw fail(Error::kResourceLimit);
      spent += storage.capacity() * sizeof(T);
    };
    // Validate complete same-flow PC coverage before accepting any exemption.
    // Index effect summaries once for Before/Commit/Catch node queries.
    std::vector<const CapturePreservation*> effects;
    if (!preserved.empty()) {
      reserve(effects, flow.instructions.size());
      effects.resize(flow.instructions.size());
      for (std::size_t p = 1; p < preserved.size(); ++p) {
        charge();
        if (preserved[p - 1].pc >= preserved[p].pc)
          return fail(Error::kInvalidEnvironment, preserved[p].pc);
      }
      std::size_t p = 0;
      for (std::size_t i = 0; i < flow.instructions.size(); ++i) {
        charge();
        const auto& instruction = flow.instructions[i];
        if (p == preserved.size() || preserved[p].pc > instruction.pc) continue;
        if (preserved[p].pc != instruction.pc || !Captures(instruction.operation))
          return fail(Error::kInvalidEnvironment, preserved[p].pc);
        effects[i] = &preserved[p];
        ++p;
      }
      if (p != preserved.size()) return fail(Error::kInvalidEnvironment, preserved[p].pc);
    }
    reserve(plan.cells, environments.bindings.size());
    for (const auto& binding : environments.bindings) {
      charge();
      if (const auto* owner = std::get_if<EnvironmentId>(&binding.binding.environment))
        plan.cells.push_back({*owner, binding.binding.slot});
    }
    std::sort(plan.cells.begin(), plan.cells.end(), [&](auto a, auto b) { charge(); return LocalCellKey(a) < LocalCellKey(b); });
    plan.cells.erase(std::unique(plan.cells.begin(), plan.cells.end(),
        [&](auto a, auto b) { charge(); return LocalCellKey(a) == LocalCellKey(b); }), plan.cells.end());
    if (plan.cells.empty() && sendable == SendableStoreScopes::kOmit) return result;
    const auto allocation_count = environments.environments.Size();
    std::vector<std::optional<ExceptionNodeId>> allocations, commits;
    std::vector<std::uint8_t> captured;
    std::vector<std::uint8_t> capture_writes;
    std::vector<ExceptionCaptureScope> stores;
    reserve(allocations, allocation_count);
    reserve(commits, flow.instructions.size());
    reserve(captured, allocation_count);
    reserve(stores, environments.bindings.size());
    reserve(plan.allocations, allocation_count);
    reserve(plan.accesses, environments.bindings.size());
    reserve(plan.stores, environments.bindings.size());
    reserve(result.loads, environments.bindings.size());
    allocations.resize(allocation_count);
    commits.resize(flow.instructions.size());
    captured.resize(allocation_count);
    plan.allocations.resize(allocation_count);
    for (const auto& allocation : environments.allocations) {
      charge();
      if (allocation.environment.value >= allocations.size() ||
          allocation.instruction >= flow.nodes.size()) return fail(Error::kInvalidEnvironment);
      const auto& node = flow.nodes[allocation.instruction];
      if (node.phase != ExceptionPhase::kCommit || allocations[allocation.environment.value])
        return fail(Error::kInvalidEnvironment);
      allocations[allocation.environment.value] = ExceptionNodeId{allocation.instruction};
      plan.allocations[allocation.environment.value] = node.instruction;
    }
    for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
      charge();
      const auto& node = flow.nodes[i];
      if (node.instruction.value >= commits.size() || node.successor_count > node.successors.size())
        return fail(Error::kInvalidEnvironment);
      const auto& instruction = flow.instructions[node.instruction.value];
      if (node.phase == ExceptionPhase::kCommit) {
        if (commits[node.instruction.value]) return fail(Error::kInvalidEnvironment, instruction.pc);
        commits[node.instruction.value] = ExceptionNodeId{static_cast<std::uint32_t>(i)};
      }
      // v7 RuntimeCreateObjectHavingMethod clones literal methods with the
      // current environment. Without a pure-data literal proof, treat the
      // buffered-object/array operations as capture-capable too.
      if (node.phase == ExceptionPhase::kBefore && environments.before[i] &&
          Captures(instruction.operation)) {
        const auto* effect = effects.empty() ? nullptr : effects[node.instruction.value];
        if (effect && !effect->writes.empty()) {
          if (capture_writes.empty()) {
            reserve(capture_writes, plan.cells.size());
            capture_writes.resize(plan.cells.size());
          }
          if (!MarkCaptureWrites(environments.environments, *environments.before[i],
                                 effect->writes, plan.cells, capture_writes, charge))
            return fail(Error::kInvalidEnvironment, instruction.pc);
        } else if (!effect) {
          if (const auto* local = std::get_if<EnvironmentId>(&*environments.before[i])) {
            if (local->value >= captured.size()) return fail(Error::kInvalidEnvironment, instruction.pc);
            captured[local->value] = 1;
          }
        }
      }
      for (std::size_t e = 0; e < node.successor_count; ++e) {
        charge();
        if (node.successors[e].target.value >= flow.nodes.size())
          return fail(Error::kInvalidEnvironment, instruction.pc);
      }
    }
    // Environment IDs are parent-before-child. One reverse pass propagates
    // possible capture; never walk every ancestor for every creation or cell.
    for (std::size_t i = captured.size(); i > 0; --i) {
      charge();
      const auto* definition = environments.environments.Find(EnvironmentId{static_cast<std::uint32_t>(i - 1)});
      if (!definition || !allocations[i - 1]) return fail(Error::kInvalidEnvironment);
      if (const auto* parent = std::get_if<EnvironmentId>(&definition->parent)) {
        if (parent->value >= i - 1) return fail(Error::kInvalidEnvironment);
        captured[parent->value] |= captured[i - 1];
      }
    }
    const auto may_write = [&](LocalCellId cell) {
      return captured[plan.cells[cell.value].environment.value] ||
          (!capture_writes.empty() && capture_writes[cell.value]);
    };
    const auto built = BuildExceptionDominators(flow, {}, {budget.bytes - spent});
    const auto* dominance = std::get_if<DominatorTree>(&built);
    if (!dominance) return fail(std::get<DominatorError>(built) == DominatorError::kResourceLimit
        ? Error::kResourceLimit : Error::kInvalidEnvironment);
    charge(dominance->work.edge_visits);
    charge(dominance->work.eval_steps);
    // The tree remains live through deferred/capture-index construction.
    // Admit it before allocating either output; a later failure is too late.
    if (dominance->work.allocated_bytes > budget.bytes - spent)
      return fail(Error::kResourceLimit);
    spent += dominance->work.allocated_bytes;
    const auto cell_id = [&](const BoundLexicalSite& binding) {
      const auto owner = std::get<EnvironmentId>(binding.binding.environment);
      const LocalCell key{owner, binding.binding.slot};
      const auto found = std::lower_bound(plan.cells.begin(), plan.cells.end(), key,
          [&](auto a, auto b) { charge(); return LocalCellKey(a) < LocalCellKey(b); });
      if (found == plan.cells.end() || LocalCellKey(*found) != LocalCellKey(key)) throw fail(Error::kInvalidEnvironment);
      return LocalCellId{static_cast<std::uint32_t>(found - plan.cells.begin())};
    };
    const auto role = [&](InstructionId site) {
      return environments.renewal ? environments.renewal->proof.coverage[site.value] :
          EnvironmentRenewalRole::kOrdinary;
    };
    const auto restores = [&](InstructionId site) {
      const auto access = role(site);
      return access == EnvironmentRenewalRole::kResetRestore || access == EnvironmentRenewalRole::kTransferStore;
    };
    for (const auto& binding : environments.bindings) {
      charge();
      if (!std::holds_alternative<EnvironmentId>(binding.binding.environment)) continue;
      if (binding.instruction >= flow.nodes.size()) return fail(Error::kInvalidEnvironment);
      const auto& node = flow.nodes[binding.instruction];
      const auto& instruction = flow.instructions[node.instruction.value];
      if (node.phase != ExceptionPhase::kBefore || !commits[node.instruction.value])
        return fail(Error::kInvalidEnvironment, instruction.pc);
      const auto cell = cell_id(binding);
      const auto owner = plan.cells[cell.value].environment.value;
      if (owner >= allocations.size()) return fail(Error::kInvalidEnvironment, instruction.pc);
      const bool store = std::holds_alternative<LexicalStore>(instruction.operation);
      if (!store && !std::holds_alternative<LexicalLoad>(instruction.operation))
        return fail(Error::kInvalidEnvironment, instruction.pc);
      plan.accesses.push_back({node.instruction, cell, store ? LocalAccessKind::kStore : LocalAccessKind::kLoad});
      if (!store) continue;
      plan.stores.push_back({cell, node.instruction});
      // A frame restore copies the previous slot's payload, possibly Hole.
      // Only an ordinary store can establish a new initialization here.
      if (restores(node.instruction)) continue;
      const auto commit = commits[node.instruction.value]->value;
      if (dominance->Dominates(BlockId{allocations[owner]->value}, BlockId{commit})) {
        const auto& scope = dominance->nodes[commit];
        if (scope.begin) stores.push_back({cell, scope.begin, scope.end});
      }
    }
    std::sort(stores.begin(), stores.end(), [&](auto a, auto b) {
      charge();
      return std::tie(a.cell.value, a.begin) < std::tie(b.cell.value, b.begin);
    });
    // Per-cell dominance subtrees are nested/disjoint. Keep their union so
    // each load needs one binary search, not a scan of all preceding stores.
    std::size_t retained = 0;
    for (const auto scope : stores) {
      charge();
      if (retained && stores[retained - 1].cell.value == scope.cell.value &&
          scope.begin <= stores[retained - 1].end)
        stores[retained - 1].end = std::max(stores[retained - 1].end, scope.end);
      else stores[retained++] = scope;
    }
    stores.resize(retained);
    for (const auto& binding : environments.bindings) {
      charge();
      if (!std::holds_alternative<EnvironmentId>(binding.binding.environment)) continue;
      const auto& node = flow.nodes[binding.instruction];
      const auto& instruction = flow.instructions[node.instruction.value];
      if (!std::holds_alternative<LexicalLoad>(instruction.operation)) continue;
      const auto cell = cell_id(binding);
      if (writes == ClosureWrites::kUnknown && may_write(cell))
        return fail(Error::kCapturedEnvironment, instruction.pc);
      const auto point = dominance->nodes[binding.instruction].begin;
      const auto key = std::tuple(cell.value, point);
      const auto found = std::upper_bound(stores.begin(), stores.end(), key,
          [&](auto a, const auto& b) { charge(); return a < std::tuple(b.cell.value, b.begin); });
      const bool initialized = point && found != stores.begin() && (found - 1)->cell.value == cell.value &&
          point < (found - 1)->end;
      auto proof = ExceptionLoadProof::kLanguage;
      if (!initialized) {
        const auto renewal = role(node.instruction);
        if (renewal == EnvironmentRenewalRole::kResetSnapshot)
          proof = ExceptionLoadProof::kLexicalResetSnapshot;
        else if (renewal == EnvironmentRenewalRole::kTransferRead)
          proof = ExceptionLoadProof::kLexicalCarriedSnapshot;
        else return fail(Error::kUninitialized, instruction.pc);
      }
      result.loads.push_back({*commits[node.instruction.value], proof});
    }
    std::sort(plan.stores.begin(), plan.stores.end(), [&](auto a, auto b) {
      charge();
      return std::tie(a.cell.value, a.instruction.value) < std::tie(b.cell.value, b.instruction.value);
    });
    // A deferred capture does not read the cell at creation. Keep the
    // initializing store only when it belongs to the same allocated activation
    // on every original exceptional path. With several direct stores, the
    // initializing one must dominate all the others (they are assignments);
    // Language writes exclude a later reset to Hole. The source owner must
    // separately prove its lexical declaration scope and TDZ lifetime; no
    // initialized load is added.
    reserve(result.deferred_initializations, plan.cells.size());
    const auto retain_guarded = [&](ExceptionCaptureActivation activation) {
      auto& activations = result.guarded_activations;
      if (activations.size() == activations.capacity()) {
        const auto old = activations.capacity();
        if (old > (budget.bytes - spent) / sizeof(activation) / 2)
          throw fail(Error::kResourceLimit);
        reserve(activations, old ? 2 * old : 1);
        spent -= old * sizeof(activation);
      }
      activations.push_back(activation);
    };
    for (std::size_t i = 0; i < plan.stores.size();) {
      charge(); const auto first = i++;
      while (i < plan.stores.size() && plan.stores[i].cell.value == plan.stores[first].cell.value) { charge(); ++i; }
      if (writes != ClosureWrites::kLanguage) continue;
      std::optional<std::size_t> chosen;
      bool committed = true;
      for (std::size_t k = first; k < i; ++k) {
        charge();
        const auto site = plan.stores[k].instruction;
        if (restores(site)) continue;
        if (!commits[site.value]) { committed = false; break; }
        if (!chosen || dominance->nodes[commits[site.value]->value].begin <
            dominance->nodes[commits[plan.stores[*chosen].instruction.value]->value].begin) chosen = k;
      }
      if (!committed || !chosen) continue;
      bool dominates_all = true;
      for (std::size_t k = first; k < i && dominates_all; ++k) {
        charge();
        const auto site = plan.stores[k].instruction;
        if (k != *chosen && !restores(site) &&
            !dominance->Dominates({commits[plan.stores[*chosen].instruction.value]->value},
                                  {commits[site.value]->value}))
          dominates_all = false;
      }
      const auto& store = plan.stores[*chosen];
      const auto owner = plan.cells[store.cell.value].environment.value;
      if (!allocations[owner] || !commits[store.instruction.value]) continue;
      const auto a = allocations[owner]->value, c = commits[store.instruction.value]->value;
      if (!dominance->Dominates({a}, {c})) continue;
      const auto& scope = dominance->nodes[a];
      if (!scope.begin) continue;
      if (dominates_all) {
        result.deferred_initializations.push_back({store.cell, store.instruction, scope.begin, scope.end});
      } else {
        // A restored slot has a different lifetime protocol, including
        // opaque copies of Hole. Ordinary wrapped stores require the original
        // allocation to own every Commit and must not absorb restores.
        bool owns_stores = true;
        for (std::size_t k = first; k < i && owns_stores; ++k) {
          charge();
          const auto site = plan.stores[k].instruction;
          owns_stores = !restores(site) &&
              dominance->Dominates({a}, {commits[site.value]->value});
        }
        if (owns_stores) retain_guarded({store.cell, scope.begin, scope.end});
      }
    }
    {
      // Dominance is valid on cyclic phase graphs too: allocation dominates
      // the completed store, which dominates creation. Re-entering allocation
      // cannot bypass that store before creation. These facts establish only
      // initialization; per-iteration binding identity remains the shared
      // cell-lifetime/AST scope consumer's responsibility, never a hoist permit.
      // The tree is still live: include its result in admission for the
      // retained phase-entry index. Move scopes rather than copy their buffer.
      reserve(result.capture_entries, flow.nodes.size());
      for (const auto& node : dominance->nodes) {
        charge();
        result.capture_entries.push_back(node.begin);
      }
      if (sendable == SendableStoreScopes::kRetain) {
        std::size_t count = 0;
        for (const auto& instruction : flow.instructions) {
          charge();
          count += std::holds_alternative<SendableStore>(instruction.operation);
        }
        reserve(result.sendable_stores, count);
        for (std::size_t i = 0; i < commits.size(); ++i) {
          charge();
          if (!commits[i] || !std::holds_alternative<SendableStore>(flow.instructions[i].operation))
            continue;
          const auto& scope = dominance->nodes[commits[i]->value];
          if (scope.begin)
            result.sendable_stores.push_back({InstructionId{static_cast<std::uint32_t>(i)}, scope.begin, scope.end});
        }
      }
      std::size_t scopes = 0;
      for (const auto scope : stores) {
        charge();
        if (writes == ClosureWrites::kLanguage || !may_write(scope.cell))
          stores[scopes++] = scope;
      }
      stores.resize(scopes);
      result.capture_scopes = std::move(stores);
    }
    return result;
  } catch (const ExceptionLocalFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return fail(Error::kResourceLimit);
  } catch (const std::length_error&) { return fail(Error::kResourceLimit); }
}
std::variant<std::uint64_t, ExceptionLocalFailure> VerifyExceptionDeferredInitializations(
    const ExceptionFlow& flow, const EnvironmentFlow& environments,
    const ExceptionLocals& locals, SemanticBudget budget,
    std::span<const CapturePreservation> preserved, ClosureWrites writes, SendableStoreScopes sendable) {
  auto rebuilt = ProveExceptionLocals(flow, environments, budget, preserved, writes, sendable);
  if (const auto* failure = std::get_if<ExceptionLocalFailure>(&rebuilt)) return *failure;
  const auto& expected = std::get<ExceptionLocals>(rebuilt);
  const auto invalid = ExceptionLocalFailure{ExceptionLocalError::kInvalidEnvironment, {}};
  if (locals.writes != writes || locals.plan.cells.size() != expected.plan.cells.size() ||
      locals.deferred_initializations.size() != expected.deferred_initializations.size() ||
      locals.guarded_activations.size() != expected.guarded_activations.size() ||
      locals.plan.allocations.size() != expected.plan.allocations.size() ||
      locals.capture_entries.size() != expected.capture_entries.size() ||
      locals.sendable_stores.size() != expected.sendable_stores.size()) return invalid;
  auto work = expected.plan.work_units;
  const auto comparisons = locals.plan.cells.size() + locals.deferred_initializations.size() +
      locals.plan.allocations.size() + locals.capture_entries.size() + locals.sendable_stores.size() +
      locals.guarded_activations.size();
  if (comparisons > budget.work - work) return ExceptionLocalFailure{ExceptionLocalError::kResourceLimit, {}};
  if (locals.plan.allocations != expected.plan.allocations ||
      locals.capture_entries != expected.capture_entries || locals.sendable_stores != expected.sendable_stores ||
      locals.guarded_activations != expected.guarded_activations) return invalid;
  for (std::size_t i = 0; i < locals.plan.cells.size(); ++i) {
    const auto a = locals.plan.cells[i], b = expected.plan.cells[i];
    if (LocalCellKey(a) != LocalCellKey(b)) return invalid;
  }
  for (std::size_t i = 0; i < locals.deferred_initializations.size(); ++i) {
    const auto& a = locals.deferred_initializations[i];
    const auto& b = expected.deferred_initializations[i];
    if (std::tie(a.cell.value, a.store.value, a.begin, a.end) !=
        std::tie(b.cell.value, b.store.value, b.begin, b.end)) return invalid;
  }
  return work + comparisons;
}
}  // namespace abcd::analysis

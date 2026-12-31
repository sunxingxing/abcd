// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cell_lifetime.h"

#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "exception_tree.h"
#include "for_of_emission.h"
#include "forward_control.h"
#include "switch_region.h"

namespace abcd::source {
namespace {
using Error = CellLifetimeError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct Task { ControlId control; CellScopeId scope; std::optional<ControlId> stop; };
struct Interval { std::uint32_t begin; std::uint32_t end; };
struct Visit { CellScopeId scope; bool exit; };
class Planner {
 public:
  Planner(const analysis::ValueProgram& graph, const CellPlan& cells, const ControlPlan& control, const ExceptionTreeInput* exceptions = nullptr,
      const ForOfEvaluationPlan* iteration = nullptr, const ForOfEmissionView* view = nullptr)
      : graph_(graph), cells_(cells), control_(control),
        exceptions_(exceptions), iteration_(iteration), view_(view) {}
  template <class T> void Reserve(std::vector<T>& items, std::size_t n) {
    items.reserve(n);
  }
  template <class T> void Size(std::vector<T>& items, std::size_t n) { Reserve(items, n); items.resize(n); }
  CellLifetimes Build(const analysis::ValueEnvironments& environments,
      std::span<const std::optional<analysis::OpId>> deferred = {},
      std::optional<CellScopeEscape>* escape = nullptr) {
    Require(deferred.empty() || deferred.size() == cells_.cells.size(), Error::kCells);
    const auto verify_cells = exceptions_ ? VerifyPhasedCellPlan : VerifyCellPlan;
    const auto checked_cells = verify_cells(graph_, environments, cells_);
    if (const auto* error = std::get_if<CellError>(&checked_cells)) {
      if (*error == CellError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == CellError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kCells;
    }
    if (exceptions_) {
      const auto checked = VerifyExceptionControl(exceptions_->body, graph_, exceptions_->input,
          exceptions_->regions, exceptions_->control,
          exceptions_->for_of ? &exceptions_->for_of->ownership : nullptr);
      if (const auto* error = std::get_if<ExceptionControlError>(&checked)) {
        if (*error == ExceptionControlError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ExceptionControlError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kControl;
      }
    } else {
      const auto checked_control = VerifyControlPlan(graph_, control_);
      if (const auto* error = std::get_if<ControlError>(&checked_control)) {
        if (*error == ControlError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ControlError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kControl;
      }
    }
    std::vector<std::optional<IteratorProtocolId>> decisions;
    if (exceptions_ && exceptions_->for_of) {
      Require(iteration_ && view_, Error::kControl);
      // Recompute identity, ownership, ports and the emission projection from
      // immutable original inputs. The builder's consumed flags are no proof.
      const auto checked = VerifyForOfEmissionView(graph_, *exceptions_->for_of,
          *iteration_, *view_);
      if (const auto* error = std::get_if<ForOfIterationFailure>(&checked)) {
        if (error->kind == ForOfIterationError::kResourceLimit) throw Error::kResourceLimit;
        if (error->kind == ForOfIterationError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kControl;
      }
      Size(decisions, control_.nodes.size());
      for (std::uint32_t i = 0; i < view_->loops.size(); ++i) {
        const auto at = view_->loops[i].decision.value;
        Require(at < decisions.size() && !decisions[at], Error::kControl);
        decisions[at] = view_->loops[i].protocol;
      }
    } else Require(!iteration_ && !view_, Error::kControl);
    constexpr std::size_t kArms = 2;
    Require(control_.nodes.size() <= (std::numeric_limits<std::uint32_t>::max() - 1) / kArms, Error::kResourceLimit);
    const auto capacity = control_.nodes.size() * kArms + 1;
    CellLifetimes result{graph_.revision, graph_.cfg_revision};
    Reserve(result.scopes, capacity); Size(result.blocks, graph_.blocks.size());
    Size(result.cells, cells_.cells.size());
    std::vector<Task> tasks; Reserve(tasks, capacity);
    // A single forward-layout retry can place several sibling declarations.
    // Index their source order while walking control. Capture enumeration and
    // operation IDs need not follow that order.
    std::vector<std::uint32_t> ranks;
    if (escape && !deferred.empty() && cells_.demands.size() > 1) Size(ranks, graph_.blocks.size());
    std::uint32_t rank = 0;
    const auto place = [&](analysis::WorkBlockId block, CellScopeId scope) {
      result.blocks[block.value] = scope;
      if (!ranks.empty()) ranks[block.value] = ++rank;
    };
    std::vector<std::uint8_t> seen; Size(seen, control_.nodes.size());
    if (exceptions_) for (const auto inactive : exceptions_->control.inactive_controls) {
      Require(inactive.value < seen.size() && !seen[inactive.value], Error::kControl);
      seen[inactive.value] = 1;
    }
    std::vector<std::optional<std::uint32_t>> switch_entries,switch_tests;
    if(control_.switches) {
      Size(switch_entries,graph_.blocks.size());Size(switch_tests,graph_.blocks.size());
      for(std::uint32_t r=0;r<control_.switches->regions.size();++r){switch_entries[control_.switches->regions[r].entry.value]=r;}
      for(std::uint32_t c=0;c<control_.switches->clauses.size();++c)if(const auto& t=control_.switches->clauses[c].test){switch_tests[t->block.value]=c;}
      for(std::uint32_t p=0;p<control_.switches->ports.size();++p){const auto kind=control_.switches->ports[p].kind;
        if(kind==SwitchPortKind::kMatch||kind==SwitchPortKind::kMiss)seen[graph_.blocks.size()+p]=1;}
    }
    result.scopes.push_back({{}, CellBodyScope{}});
    tasks.push_back({control_.entry, {0}});
    const auto add_scope = [&](CellScopeId parent, auto origin) {
      Require(result.scopes.size() < result.scopes.capacity(), Error::kResourceLimit);
      const CellScopeId id{static_cast<std::uint32_t>(result.scopes.size())};
      result.scopes.push_back({parent, origin});
      return id;
    };
    const auto child = [&](CellScopeId parent, auto origin, ControlId control) {
      Require(tasks.size() < tasks.capacity(), Error::kResourceLimit);
      tasks.push_back({control, add_scope(parent, origin)});
    };
    while (!tasks.empty()) {
      const auto task = tasks.back(); tasks.pop_back();
      if (task.stop == task.control) continue;
      Require(task.control.value < seen.size() && !seen[task.control.value], Error::kControl);
      seen[task.control.value] = 1;
      const auto& node = control_.nodes[task.control.value];
      if(control_.switches && task.control.value<switch_entries.size() && switch_entries[task.control.value]) {
        const auto& proof=*control_.switches;const auto r=*switch_entries[task.control.value];const auto& region=proof.regions[r];
        auto enclosing = task.scope;
        for (auto i = region.tails.size(); i-- > 0;) {
          enclosing = add_scope(enclosing,CellSwitchTailScope{region.tails[i]});
          Require(tasks.size() < tasks.capacity(),Error::kResourceLimit);
          tasks.push_back({SwitchBodyEntry(control_,region.tails[i]),enclosing});
        }
        const auto scope = add_scope(enclosing,CellSwitchScope{region.entry});
        if (region.miss_break) {
          const auto port = region.miss_break->port;
          child(scope,CellSwitchCaseScope{region.entry,region.first_clause+region.clause_count},
                ControlId{static_cast<std::uint32_t>(graph_.blocks.size()+port)});
        }
        if (const auto follow = SwitchContinuation(control_, region)) {
          Require(tasks.size() < tasks.capacity(), Error::kResourceLimit);
          tasks.push_back({*follow, task.scope, task.stop});
        }
        auto at=region.entry;
        while(true){if(at!=region.entry){Require(!seen[at.value],Error::kControl);seen[at.value]=1;}
          place(at, at == region.entry ? task.scope : scope);
          const auto t=switch_tests[at.value];const auto edge=t?proof.clauses[*t].test->miss:graph_.blocks[at.value].first_edge;
          const auto next=graph_.edges[edge.value].target;
          if(!proof.blocks[next.value]||proof.blocks[next.value]->region!=r||!proof.blocks[next.value]->Dispatch())break;at=next;
        }
        for(std::uint32_t c=region.first_clause;c<region.first_clause+region.clause_count;++c){
          if (const auto entry = SwitchClauseEntry(control_, proof.clauses[c], graph_.blocks.size()))
            child(scope,CellSwitchCaseScope{region.entry,c},*entry);
        }
        continue;
      }
      if(std::holds_alternative<SwitchPort>(node.synthetic))continue;
      if (node.next) {
        Require(tasks.size() < tasks.capacity(), Error::kResourceLimit);
        tasks.push_back({*node.next, task.scope, task.stop});
      }
      if(const auto* scope=std::get_if<IteratorScopeControl>(&node.synthetic)) {
        Require(view_ && view_->single_pass && scope->protocol.value<view_->loops.size(),Error::kControl);
        child(task.scope,CellIteratorScope{scope->protocol},view_->loops[scope->protocol.value].header);
      } else if (const auto* loop = std::get_if<LoopControl>(&node.synthetic)) {
        child(task.scope, CellLoopScope{loop->loop}, control_.loops[loop->loop.value].body);
      } else if (const auto* forward = std::get_if<RegionControl>(&node.synthetic)) {
        child(task.scope, CellForwardScope{forward->scope}, control_.forward_regions->regions[forward->scope.value].body);
      } else if (std::holds_alternative<std::monostate>(node.synthetic)) {
        if (exceptions_) {
          // Skeleton block IDs name projected units, never original work blocks.
          const auto& unit = exceptions_->control.units[node.block.value];
          if (const auto* region = std::get_if<TryControlUnit>(&unit)) {
            const auto& roots = *exceptions_->control.regions[region->region.value];
            child(task.scope, CellTryScope{region->region, CellTryPart::kBody}, roots.body);
            child(task.scope, CellTryScope{region->region, CellTryPart::kHandler}, roots.handler);
            continue;
          }
          if (std::holds_alternative<TryExitUnit>(unit)) continue;
          if (const auto* close = std::get_if<ProtocolCloseUnit>(&unit)) {
            CloseUnit({node.block.value}, *close);
            continue;
          }
          place(std::get<PhaseControlUnit>(unit).block, task.scope);
        } else {
          place(node.block, task.scope);
        }
        // A declaration on the miss path gives the whole predicate chain a
        // statement scope. Its private fallback can see that binding; the
        // shared arm can also be reached without entering the declaration.
        auto evaluation_scope = task.scope;
        const bool deferred_declaration = node.decision && !node.decision->declaration &&
            exceptions_ && DecisionDeclaresCell(node, deferred);
        if (deferred_declaration) {
          if (result.decision_declarations.empty())
            Size(result.decision_declarations, exceptions_->control.units.size());
          result.decision_declarations[node.block.value] = 1;
        }
        if (node.decision && (node.decision->declaration || deferred_declaration)) {
          const auto miss = node.decision->evaluate_on_taken ? analysis::FlowEdgeKind::kTaken :
              analysis::FlowEdgeKind::kFallthrough;
          evaluation_scope = add_scope(task.scope, CellArmScope{task.control, miss});
        }
        auto decision = node.decision;
        ControlId predicate = task.control;
        bool selected_taken = node.arms && node.arms->taken.has_value();
        while (decision) {
          auto at = decision->evaluate;
          const auto last = decision->predicate.value_or(at);
          if (decision->prefix == DecisionPrefix::kRegion) {
            Require(at != last && tasks.size() < tasks.capacity(), Error::kControl);
            tasks.push_back({at, evaluation_scope, last}); at = last;
          }
          while (true) {
            Require(at.value < seen.size() && !seen[at.value], Error::kControl);
            seen[at.value] = 1;
            const auto& condition = control_.nodes[at.value];
            Require(std::holds_alternative<std::monostate>(condition.synthetic), Error::kControl);
            auto block = condition.block;
            if (exceptions_) {
              Require(at.value < exceptions_->control.units.size(), Error::kControl);
              const auto* phase = std::get_if<PhaseControlUnit>(&exceptions_->control.units[at.value]);
              Require(phase, Error::kControl); block = phase->block;
            }
            place(block, evaluation_scope);
            if (at == last) break;
            Require(condition.next && !condition.arms && !condition.decision, Error::kControl);
            at = *condition.next;
          }
          predicate = last; selected_taken = decision->shared_on_taken;
          decision = control_.nodes[last.value].decision;
        }
        if (node.decision) {
          const auto& last = control_.nodes[predicate.value];
          const auto fallback = selected_taken ? last.arms->fallthrough : last.arms->taken;
          if (fallback) child(evaluation_scope, CellArmScope{predicate, selected_taken ?
              analysis::FlowEdgeKind::kFallthrough : analysis::FlowEdgeKind::kTaken}, *fallback);
        }
        if (!decisions.empty() && decisions[task.control.value]) {
          Require(node.arms && !node.decision, Error::kControl);
          // The not-done edge initializes the native binding inside the same
          // original LoopId scope. Exhaustion adds no lexical arm container.
          // Walk both proven edges (including their transfers), never remap
          // unseen blocks to the function scope or erase body control identity.
          for (const auto arm : {node.arms->taken, node.arms->fallthrough}) if (arm) {
            Require(tasks.size() < tasks.capacity(), Error::kResourceLimit);
            tasks.push_back({*arm, task.scope, task.stop});
          }
          continue;
        }
        if (node.arms) {
          if (node.arms->taken) child(task.scope, CellArmScope{task.control, analysis::FlowEdgeKind::kTaken}, *node.arms->taken);
          if (node.arms->fallthrough) child(task.scope, CellArmScope{task.control, analysis::FlowEdgeKind::kFallthrough}, *node.arms->fallthrough);
        }
      }
    }
    std::vector<std::uint8_t> inactive;
    if (exceptions_) {
      Size(inactive, graph_.blocks.size());
      // Fresh control verification certifies disconnected provenance-only
      // phases. No reachable declaration/access is skipped.
      for (const auto block : exceptions_->control.inactive_phases) {
        inactive[block.value] = 1;
      }
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
      if (seen[i]) continue;
      Require(exceptions_ && std::holds_alternative<std::monostate>(control_.nodes[i].synthetic), Error::kControl);
      const auto at = control_.nodes[i].block.value;
      const auto& unit = exceptions_->control.units[at];
      if (const auto* close = std::get_if<ProtocolCloseUnit>(&unit)) {
        // Exception-only close entries are verified native completion ports,
        // not source declarations or lexical containers. Leave them unmapped.
        CloseUnit({at}, *close); continue;
      }
      const auto* phase = std::get_if<PhaseControlUnit>(&unit);
      Require(phase && inactive[phase->block.value], Error::kControl);
    }
    // Euler intervals permit one constant-time enclosure check per access.
    // Never walk all parents separately for every cell or lexical load.
    std::vector<std::optional<CellScopeId>> heads, siblings;
    std::vector<Interval> intervals;
    std::vector<Visit> pending;
    Size(heads, result.scopes.size()); Size(siblings, result.scopes.size());
    Size(intervals, result.scopes.size()); Reserve(pending, result.scopes.size() * kArms);
    for (std::size_t i = 1; i < result.scopes.size(); ++i) {
      const auto parent = *result.scopes[i].parent;
      siblings[i] = heads[parent.value]; heads[parent.value] = CellScopeId{static_cast<std::uint32_t>(i)};
    }
    pending.push_back({{0}, false}); std::uint32_t clock = 0;
    while (!pending.empty()) {
      const auto visit = pending.back(); pending.pop_back();
      if (visit.exit) { intervals[visit.scope.value].end = clock; continue; }
      intervals[visit.scope.value].begin = clock++;
      pending.push_back({visit.scope, true});
      for (auto child = heads[visit.scope.value]; child; child = siblings[child->value]) {
        pending.push_back({*child, false});
      }
    }
    for (const auto& access : cells_.accesses) {
      Require(result.blocks[graph_.ops[access.operation.value].block.value].has_value(),
                      Error::kScopeEscape);
    }
    std::vector<std::uint32_t> loop_depth;
    if (!deferred.empty()) {
      Size(loop_depth, result.scopes.size());
      for (std::size_t i = 0; i < result.scopes.size(); ++i) {
        const auto& scope = result.scopes[i];
        loop_depth[i] = (scope.parent ? loop_depth[scope.parent->value] : 0) +
            (std::holds_alternative<CellLoopScope>(scope.origin) || std::holds_alternative<CellIteratorScope>(scope.origin));
      }
    }
    for (std::size_t c = 0; c < cells_.cells.size(); ++c) {
      const auto& cell = cells_.cells[c];
      const auto* allocation = std::get_if<AllocatedCell>(&cell.storage);
      if (!allocation) { result.cells[c] = IncomingLifetime{}; continue; }
      const auto allocation_scope = result.blocks[graph_.ops[allocation->allocation.value].block.value];
      Require(allocation_scope.has_value(), Error::kScopeEscape);
      auto declared = *allocation_scope;
      if (!deferred.empty()) {
        if (const auto store = deferred[c]) {
          Require(store->value < graph_.ops.size() && cells_.operations[store->value] == CellId{static_cast<std::uint32_t>(c)}, Error::kCells);
          const auto at = result.blocks[graph_.ops[store->value].block.value];
          Require(at.has_value(), Error::kScopeEscape);
          const auto interval = intervals[at->value];
          const auto scope = intervals[allocation_scope->value];
          if (interval.begin < scope.begin || scope.end < interval.end) {
            // A loop exit may have absorbed the allocation of a cell used
            // by the following loop. Request a new layout, never a hoist.
            // The rebuilt plan must still prove containment and activation.
            if (escape && exceptions_) {
              const auto* loop = std::get_if<CellLoopScope>(&result.scopes[allocation_scope->value].origin);
              if (loop) {
                const auto header = control_.loops[loop->loop.value].header;
                *escape = LoopCellScopeEscape{allocation->allocation, *store, {header.value}, true};
              }
            }
            throw Error::kScopeEscape;
          }
          // A smaller source scope may start later only once per original
          // environment activation. Crossing a loop would create fresh cells
          // for an old allocation and is never admitted by containment alone.
          if (loop_depth[at->value] != loop_depth[allocation_scope->value]) {
            const auto* binding = FindRenewedCell(cells_, {static_cast<std::uint32_t>(c)});
            const auto* reset = binding ? std::get_if<ResetCellBinding>(&binding->binding) : nullptr;
            Require(reset && reset->initializer == *store, Error::kScopeEscape);
          }
          declared = *at;
        }
      }
      result.cells[c] = declared; const auto owner = intervals[declared.value];
      for (std::uint32_t i = 0; i < cell.count; ++i) {
        const auto op = cells_.accesses[cell.first + i].operation;
        const auto scope = result.blocks[graph_.ops[op.value].block.value];
        Require(scope.has_value(), Error::kScopeEscape);
        const auto use = intervals[scope->value].begin;
        if (owner.begin <= use && use < owner.end) continue;
        // An allocation whose iteration does not enclose this access cannot
        // be hoisted. Record the layout requirement for one checked retry.
        // The declaration may be a verified per-iteration reset inside
        // the loop even when the environment was allocated outside it.
        // Retry the layout only. The next pass must prove containment
        // and the reset binding again for the new loop body.
        if (escape) {
          for (auto at = std::optional{declared}; at; at = result.scopes[at->value].parent) {
            const auto* loop = std::get_if<CellLoopScope>(&result.scopes[at->value].origin);
            if (!loop) continue;
            const auto interval = intervals[at->value];
            if (interval.begin <= use && use < interval.end) break;
            const auto header = control_.loops[loop->loop.value].header;
            *escape = LoopCellScopeEscape{allocation->allocation, op, {header.value}};
            break;
          }
          // A deferred first store may land inside a forward label while a
          // later read is outside. Try draining the independent landing(s)
          // before the declaration. Never hoist the store or move the read:
          // the forward scheduler rejects a landing dependent on the store,
          // and the rebuilt tree must prove every access and capture again.
          if (!*escape && exceptions_ && control_.forward_regions && !deferred.empty() && deferred[c]) {
            ForwardAccessScopeEscape retry{*deferred[c], op, {}};
            const auto& units = exceptions_->control.units;
            for (auto at = std::optional{declared}; at; at = result.scopes[at->value].parent) {
              const auto interval = intervals[at->value];
              if (interval.begin <= use && use < interval.end) break;
              const auto* forward = std::get_if<CellForwardScope>(&result.scopes[at->value].origin);
              if (!forward) break;
              const auto target = control_.forward_regions->regions[forward->scope.value].target;
              if (!target || target->value >= units.size()) break;
              const auto* phase = std::get_if<PhaseControlUnit>(&units[target->value]);
              if (!phase || phase->block == graph_.ops[retry.declaration.value].block) break;
              retry.landings.push_back(phase->block);
            }
            if (!retry.landings.empty()) *escape = std::move(retry);
          }
        }
        throw Error::kScopeEscape;
      }
    }
    std::optional<DeferredCaptureScopeEscape> capture_escape;
    if (!deferred.empty()) for (const auto& demand : cells_.demands) {
      const auto cell = FindDemandCell(graph_, environments, cells_, demand);
      Require(cell.has_value(), Error::kCells);
      if (!deferred[cell->value]) continue;
      const auto& declared = std::get<CellScopeId>(result.cells[cell->value]);
      const auto at = result.blocks[graph_.ops[demand.creation.value].block.value];
      Require(at.has_value(), Error::kScopeEscape);
      const auto owner = intervals[declared.value], use = intervals[at->value];
      if (owner.begin <= use.begin && use.end <= owner.end) continue;
      if (!escape) throw Error::kScopeEscape;
      const auto declaration = *deferred[cell->value];
      // A label ending at a later declaration can strand an earlier store
      // inside that label. Start with the first escaping store in the same
      // scope. The rebuilt layout must still prove every access and capture.
      if (capture_escape && capture_escape->declaration != declaration) {
        const auto previous = graph_.ops[capture_escape->declaration.value].block;
        const auto current = graph_.ops[declaration.value].block;
        if (result.blocks[previous.value] != declared || ranks.empty() ||
            ranks[previous.value] <= ranks[current.value]) continue;
        capture_escape.reset();
      }
      if (!capture_escape) capture_escape.emplace(declaration, demand.creation);
      // The retry must cover the whole demand for this declaration. Capture
      // enumeration follows the family, not the eventual source scope order.
      auto& captures = capture_escape->captures;
      if (captures.size() == captures.capacity()) {
        const auto previous = captures.capacity();
        Reserve(captures, previous + std::min(previous + 1, cells_.demands.size() - previous));
      }
      captures.push_back(graph_.ops[demand.creation.value].block);
    }
    if (capture_escape) {
      auto& captures = capture_escape->captures;
      std::ranges::sort(captures, [&](auto a, auto b) { return a < b; });
      const auto repeated = std::ranges::unique(captures);
      captures.erase(repeated.begin(), repeated.end());
      *escape = std::move(*capture_escape);
      throw Error::kScopeEscape;
    }
    return result;
  }
 private:
  void CloseUnit(ControlNodeId unit, const ProtocolCloseUnit& close) {
    Require(view_ && unit.value < view_->closes.size() &&
        view_->closes[unit.value], Error::kControl);
    const auto& entry = *view_->closes[unit.value];
    Require(entry.protocol == close.protocol && entry.entry == close.entry &&
        entry.pending == close.pending && entry.port_count != 0 &&
        entry.first_port <= view_->ports.size() &&
        entry.port_count <= view_->ports.size() - entry.first_port, Error::kControl);
    // The independently verified ports preserve all outcomes and payloads.
    // Only the ordinary continuation has a source scope; never assign one to
    // the implicit close subgraph or turn it into a transparent rethrow.
    for (std::uint32_t p = 0; p < entry.port_count; ++p) {
      Require(view_->ports[entry.first_port + p].unit == unit, Error::kControl);
    }
  }
  bool DecisionDeclaresCell(const ControlNode& root, std::span<const std::optional<analysis::OpId>> deferred) {
    if (deferred.empty()) return false;
    const auto declares = [&](const ControlNode& node) {
      if (!std::holds_alternative<std::monostate>(node.synthetic)) return false;
      const auto* unit = std::get_if<PhaseControlUnit>(&exceptions_->control.units[node.block.value]);
      if (!unit) return false;
      const auto operation = graph_.phases[unit->block.value].operation;
      if (!operation || graph_.ops[operation->value].block != unit->block) return false;
      const auto cell = cells_.operations[operation->value];
      return cell && deferred[cell->value] == operation;
    };
    // Inspect the owned prefix before each predicate. Conditional arms with
    // their own block retain their scope. A linear prefix shares the gate
    // block with later predicates and the conditional fallback.
    for (auto decision = root.decision; decision;) {
      auto at = decision->evaluate;
      const auto predicate = decision->predicate.value_or(at);
      while (at != predicate) {
        const auto& node = control_.nodes[at.value];
        if (declares(node)) return true;
        if (!node.next) break;
        at = *node.next;
      }
      decision = control_.nodes[predicate.value].decision;
    }
    return false;
  }

  const analysis::ValueProgram& graph_;
  const CellPlan& cells_;
  const ControlPlan& control_;

  const ExceptionTreeInput* exceptions_;
  const ForOfEvaluationPlan* iteration_;
  const ForOfEmissionView* view_;
};
}  // namespace
std::variant<CellLifetimes, CellLifetimeError> BuildCellLifetimes(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, const ControlPlan& control,
    std::span<const std::optional<analysis::OpId>> deferred) {
  try { return Planner(graph, cells, control).Build(environments, deferred);
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<CellLifetimes, CellLifetimeError> BuildPhasedCellLifetimes(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, const ExceptionTreeInput& exceptions,
    const ForOfEvaluationPlan* iteration, const ForOfEmissionView* view,
    std::span<const std::optional<analysis::OpId>> deferred,
    std::optional<CellScopeEscape>* escape) {
  if (escape) escape->reset();
  try { return Planner(graph, cells, exceptions.control.skeleton, &exceptions,
                       iteration, view).Build(environments, deferred, escape);
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

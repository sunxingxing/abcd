// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_topology.h"
#include "abcd/analysis/environment_renewal.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <tuple>

namespace abcd::source {
namespace {
using namespace analysis;
using Error = ExceptionControlError;
void Require(bool valid, Error error) { if (!valid) throw error; }
struct ControlScope {
  TryId region;
  CatchPart part;
  auto operator<=>(const ControlScope&) const = default;
};
using Scope = std::optional<ControlScope>;
struct RegionEntry { Scope parent; WorkBlockId block; TryId region; };
struct RegionInterval { std::uint32_t begin = 0; std::uint32_t end = 0; };
struct RegionVisit { TryId region; bool leave; };
Scope ScopeOf(const std::optional<CatchScope>& scope) {
  if (!scope) return {};
  return ControlScope{scope->region, scope->part};
}
class Projection {
 public:
  Projection(const ValueProgram& graph, const ExceptionPlan& regions, std::span<const std::uint8_t> retained = {})
      : graph_(graph), regions_(regions), retained_(retained) {}
  std::vector<std::optional<CatchScope>> Scopes() {
    owners_.resize(graph_.blocks.size());
    result_.mapping.inactive_phases.resize(graph_.blocks.size());
    std::size_t count=0;
    for(const auto r:regions_.layout.source_order){count+=Active(r.value);}
    entries_.resize(count);
    Index(); Forwarders();
    std::vector<std::optional<CatchScope>> result;result.resize(owners_.size());
    for(std::size_t b=0;b<owners_.size();++b){if(owners_[b])result[b]=CatchScope{owners_[b]->region,owners_[b]->part};}
    return result;
  }
  ExceptionTopology Build(TryExitMode mode, std::optional<ControlLoopScopeDemand> loop_scope) {
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    const auto blocks = graph_.blocks.size(), regions = regions_.regions.size();
    Require(blocks != 0 && blocks < kMaxId && regions < kMaxId - blocks, Error::kResourceLimit);
    result_.mapping.regions.resize(regions);
    result_.mapping.inactive_phases.resize(blocks);
    owners_.resize(blocks);
    exits_.resize(regions);
    result_.ports.resize(regions);
    entries_.resize(regions_.layout.source_order.size());
    wrappers_.resize(regions);
    unit_count_ = static_cast<std::uint32_t>(blocks);
    for (std::uint32_t r = 0; r < regions; ++r) {
      if (regions_.layout.regions[r].inactive) continue;
      wrappers_[r] = ControlId{unit_count_++};
    }
    wrapper_end_ = unit_count_;
    PreservingCompletions(); Index(); Forwarders();
    const auto edge_counts = Exits();
    result_.entries.resize(1 + 2 * (wrapper_end_ - blocks) + result_.mapping.inactive_phases.size());
    std::size_t capacity = wrapper_end_;
    const auto add = [&](std::size_t count) {
      Require(count <= kMaxId - capacity, Error::kResourceLimit); capacity += count;
    };
    // Original edges can create exit units only when they leave their owner.
    // A source region's summary can create at most one unit per listed exit.
    add(edge_counts.exit_edges);
    for (const auto& exits : exits_) { add(exits.size()); }
    result_.blocks.resize(capacity); result_.mapping.units.resize(capacity);
    result_.owners.resize(capacity);
    result_.edges.resize(edge_counts.projected);
    result_.mapping.arcs.resize(edge_counts.projected);
    std::size_t root_count = 0;
    result_.entries[root_count++] = Target({0}, {});
    for (std::uint32_t b = 0; b < blocks; ++b) {
      result_.mapping.units[b] = PhaseControlUnit{{b}};
      if (owners_[b]) result_.owners[b] = owners_[b]->region;
      auto& projected = result_.blocks[b];
      projected.first_arc = {edge_count_};
      const auto& original = graph_.blocks[b];
      // A normal try-exit port is not a source return. Preserve terminal kind
      // across projection so early-exit structuring cannot skip wrapper.next.
      projected.termination = BlockTermination(graph_, original);
      ProjectPhasePrefix(graph_, {b}, projected);
      const auto operation = graph_.phases[b].operation;
      if (operation && !return_tests_.empty() && original.edge_count == 2)
        projected.yield_return_test = std::ranges::binary_search(return_tests_, *operation);
      // Return/throw may already be emitted in Before; its empty Commit is
      // still the end of that abrupt corridor, unlike an ordinary exit port.
      if (operation && (std::holds_alternative<ValueReturn>(graph_.ops[operation->value].operation) ||
                        std::holds_alternative<ValueThrow>(graph_.ops[operation->value].operation)))
        projected.termination = ControlTermination::kAbrupt;
      if (operation && !preserving_.empty() &&
          std::holds_alternative<ValueReturn>(graph_.ops[operation->value].operation)) {
        const auto at = std::ranges::lower_bound(preserving_, *operation, {}, &PreservingReturn::operation);
        if (at != preserving_.end() && at->operation == *operation) {
          projected.completion = ControlCompletion::kPreserving;
          if (at->suspension) result_.loops.yield_exits.push_back({{b}, {at->suspension->value}});
        }
      }
      for (std::uint8_t e = 0; e < original.edge_count; ++e) {
        const EdgeId id{original.first_edge.value + e};
        if (std::holds_alternative<RaiseTransfer>(regions_.transfers[id.value])) continue;
        const auto& edge = graph_.edges[id.value];
        const auto target = Target(edge.target, owners_[b], id);
        Arc({b}, target, edge.kind, id);
      }
    }
    for (std::uint32_t r = 0; r < regions; ++r) {
      if (regions_.layout.regions[r].inactive) continue;
      const TryId region{r}; const auto wrapper = Wrapper(region);
      const auto& original = regions_.regions[r];
      Require(original.binding.has_value(), Error::kRegion);
      result_.mapping.units[wrapper.value] = TryControlUnit{region};
      if (const auto parent = regions_.layout.regions[r].parent) result_.owners[wrapper.value] = parent->region;
      auto& planned = result_.mapping.regions[r].emplace();
      planned = {wrapper, Target(original.body, ControlScope{region, CatchPart::kProtected}),
          {original.binding->block.value}, original.body, {}};
      result_.blocks[wrapper.value].first_arc = {edge_count_};
      // No exit port: every path through body and handler returns, throws or
      // diverges, so the wrapper never falls through to an enclosing arm's
      // continuation. Layout keeps treating it as ordinary (kExitless).
      if (exits_[r].empty()) result_.blocks[wrapper.value].termination = ControlTermination::kExitless;
      result_.ports[r].resize(exits_[r].size());
      for (std::size_t e = 0; e < exits_[r].size(); ++e) {
        const auto exit = exits_[r][e];
        const auto target = Target(exit, ScopeOf(regions_.layout.regions[r].parent), region);
        result_.ports[r][e] = {exit, {target.value}};
      }
      result_.entries[root_count++] = planned.body;
      result_.entries[root_count++] = planned.handler;
    }
    for (std::size_t u = wrapper_end_; u < unit_count_; ++u) {
      result_.blocks[u].first_arc = {edge_count_};
    }
    for (const auto block : result_.mapping.inactive_phases) {
      result_.entries[root_count++] = {block.value};
    }
    result_.blocks.resize(unit_count_); result_.mapping.units.resize(unit_count_);
    result_.owners.resize(unit_count_);
    result_.edges.resize(edge_count_); result_.mapping.arcs.resize(edge_count_);
    result_.entries.resize(root_count);
    result_.mapping.loop_scope = loop_scope;
    ComposeExceptionLoops(result_, {regions_.layout.source_order, regions_.layout.regions, nullptr, nullptr,
                                    regions_.layout.scopes}, graph_, mode);
    return std::move(result_);
  }
 private:
  std::vector<OpId> return_tests_;
  void PreservingCompletions() {
    // OH7 FunctionBuilder::HandleCompletion fixes the caller payload's RETURN
    // after ControlFlowChangeReturn. Its normalized owner identifies that exact
    // terminal; loop shape cannot distinguish it from a cleanup override.
    // Preserve both Before/Commit phases, the Return and every original edge.
    // O(O log(Y+1)+Y log(Y+1)); no per-loop or per-suspension graph walks.
    std::size_t count = 0;
    for (const auto& op : graph_.ops) {
      const auto* yield = std::get_if<ValueYield>(&op.operation);
      if (yield && yield->origin.Get().return_route && yield->origin.Get().return_route->completion) ++count;
    }
    if (!count) return;
    struct Completion { abc::CodeOffset pc; WorkBlockId suspension; bool matched = false; };
    std::vector<Completion> completions;
    std::vector<abc::CodeOffset> return_tests;
    return_tests.reserve(count);
    completions.resize(count); count = 0;
    for (const auto& op : graph_.ops) {
      const auto* yield = std::get_if<ValueYield>(&op.operation);
      if (yield && yield->origin.Get().return_route && yield->origin.Get().return_route->completion) {
        completions[count++] = {*yield->origin.Get().return_route->completion, op.block};
        return_tests.push_back(yield->origin.Get().return_route->branch);
      }
    }
    std::ranges::sort(return_tests);
    std::ranges::sort(completions, {}, &Completion::pc);
    result_.loops.yield_exits.reserve(count);
    preserving_.reserve(count);
    std::size_t found = 0;
    for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      const auto* branch = std::get_if<ValueBranch>(&op.operation);
      if (!branch && !std::holds_alternative<ValueReturn>(op.operation)) continue;
      Require(op.origin.value < graph_.origins.size(), Error::kInput);
      const auto& origin = graph_.origins[op.origin.value];
      const auto pc = origin.original.value_or(origin.pc);
      if (branch) {
        if (branch->predicate == UnaryOperator::kFalseOrZero &&
            std::ranges::binary_search(return_tests, pc)) return_tests_.push_back({i});
        continue;
      }
      const auto at = std::ranges::lower_bound(completions, pc, {}, &Completion::pc);
      if (at != completions.end() && at->pc == pc) {
        Require(!at->matched, Error::kInput);
        at->matched = true;
        PreservingReturn route{{i}, {}};
        const auto after = std::ranges::upper_bound(at, completions.end(), pc, {}, &Completion::pc);
        // Shared terminals have no unique suspension owner.
        if (after == std::next(at)) route.suspension = at->suspension;
        preserving_.push_back(route);
        found += after - at;
      }
    }
    Require(found == completions.size(), Error::kInput);
  }
  bool Active(std::size_t r) const {
    return retained_.empty() ? !regions_.layout.regions[r].inactive : retained_[r]!=0;
  }
  Scope Resolve(Scope s) const {
    return !s || Active(s->region.value) ? s : parents_[s->region.value];
  }
  Scope Parent(std::size_t r) const {
    return retained_.empty()?ScopeOf(regions_.layout.regions[r].parent):parents_[r];
  }
  void Index() {
    if(!retained_.empty()) {
      Require(retained_.size()==regions_.regions.size(),Error::kInput);
      parents_.resize(regions_.regions.size());
      for(const auto r:regions_.layout.source_order){parents_[r.value]=Resolve(ScopeOf(regions_.layout.regions[r.value].parent));}
    }
    const auto count = regions_.regions.size();
    intervals_.resize(count);
    std::vector<std::optional<TryId>> heads, siblings;
    std::vector<RegionVisit> visits;
    heads.resize(count + 1); siblings.resize(count); visits.resize(2 * count);
    std::size_t entry = 0;
    for (std::uint32_t r = 0; r < count; ++r) {
      if (!Active(r)) continue;
      const TryId region{r};
      const auto parent = Parent(r);
      const auto slot = parent ? parent->region.value : count;
      siblings[r] = heads[slot]; heads[slot] = region;
      entries_[entry++] = {parent, regions_.regions[r].body, region};
    }
    std::size_t pending = 0;
    for (auto root = heads[count]; root; root = siblings[root->value]) {
      visits[pending++] = {*root, false};
    }
    std::uint32_t stamp = 0;
    while (pending != 0) {
      const auto visit = visits[--pending];
      auto& interval = intervals_[visit.region.value];
      if (visit.leave) { interval.end = stamp; continue; }
      interval.begin = stamp++;
      Require(pending < visits.size(), Error::kResourceLimit);
      visits[pending++] = {visit.region, true};
      for (auto child = heads[visit.region.value]; child; child = siblings[child->value]) {
        Require(pending < visits.size(), Error::kResourceLimit);
        visits[pending++] = {*child, false};
      }
    }
    Require(stamp == entries_.size(), Error::kRegion);
    std::sort(entries_.begin(), entries_.end(), [&](const auto& a, const auto& b) {
      return std::tie(a.parent, a.block) < std::tie(b.parent, b.block);
    });
    for (std::size_t i = 1; i < entries_.size(); ++i) {
      Require(entries_[i - 1].parent != entries_[i].parent ||
          entries_[i - 1].block != entries_[i].block, Error::kCrossEntry);
    }
    for (std::size_t b = 0; b < graph_.phases.size(); ++b) {
      owners_[b] = Resolve(ScopeOf(regions_.layout.scopes[graph_.phases[b].instruction.value]));
    }
    // Catch executes outside any nested try beginning at the handler's first
    // instruction. PC/range membership alone gives the wrong lexical owner.
    for (const auto id : regions_.layout.source_order) {
      const auto r = id.value; if(!Active(r))continue; const auto& binding = regions_.regions[r].binding;
      Require(binding.has_value(), Error::kRegion);
      owners_[binding->block.value] = ControlScope{{r}, CatchPart::kHandler};
    }
    std::vector<std::uint32_t> incoming;
    incoming.resize(graph_.blocks.size());
    for (const auto& edge : graph_.edges) { ++incoming[edge.target.value]; }
    std::size_t inactive = 0;
    for (std::uint32_t b = 1; b < graph_.blocks.size(); ++b) {
      if (incoming[b] != 0) continue;
      const auto& phase = graph_.phases[b]; const auto& block = graph_.blocks[b];
      Require(phase.reachability == PhaseReachability::kUnreachable && block.edge_count == 0 &&
          (block.op_count == 0 || (block.op_count == 1 &&
              graph_.ops[block.first_op.value].life == ValueLife::kRemoved)), Error::kInput);
      result_.mapping.inactive_phases[inactive++] = {b};
    }
    result_.mapping.inactive_phases.resize(inactive);
  }
  bool Inside(TryId region, WorkBlockId block) const {
    if (!owners_[block.value]) return false;
    const auto& outer = intervals_[region.value];
    const auto& inner = intervals_[owners_[block.value]->region.value];
    return outer.begin <= inner.begin && inner.begin < outer.end;
  }
  void Forwarders() {
    if (entries_.empty()) return;
    struct Forwarder {
      std::uint32_t pending = 0;
      Scope incoming;
      bool candidate = false, seen = false, examined = false;
    };
    std::vector<Forwarder> nodes;
    std::vector<WorkBlockId> queue;
    nodes.resize(graph_.blocks.size());
    queue.resize(graph_.blocks.size());
    // A pure corridor may leave several nested protected scopes at once.
    // Select the child scope just inside its original owner, not necessarily
    // the source's immediate parent. Binary lifting avoids an ancestor walk
    // per edge on deeply nested compiler catch/rethrow wrappers.
    const auto count = regions_.regions.size();
    const auto levels = std::bit_width(count);
    std::vector<std::size_t> depth;
    std::vector<Scope> ancestors;
    depth.resize(count);
    ancestors.resize(count * levels);
    for (const auto id : regions_.layout.source_order) {
      if(!Active(id.value))continue;
      const auto parent = Parent(id.value);
      depth[id.value] = parent ? depth[parent->region.value] + 1 : 1;
      ancestors[id.value * levels] = parent;
      for (std::size_t level = 1; level < levels; ++level) {
        const auto previous = ancestors[id.value * levels + level - 1];
        if (previous) ancestors[id.value * levels + level] = ancestors[previous->region.value * levels + level - 1];
      }
    }
    const auto entered_scope = [&](Scope source, Scope target) -> Scope {
      if (!source) return {};
      const auto target_depth = target ? depth[target->region.value] : 0;
      if (depth[source->region.value] <= target_depth) return {};
      auto distance = depth[source->region.value] - target_depth - 1;
      for (std::size_t level = 0; distance; ++level, distance >>= 1) {
        if (distance & 1U) source = ancestors[source->region.value * levels + level];
      }
      return ancestors[source->region.value * levels] == target ? source : Scope{};
    };
    const auto common_scope = [&](Scope a, Scope b) -> Scope {
      while (a != b) {
        if (!a || !b) return {};
        const auto da = depth[a->region.value], db = depth[b->region.value];
        if (da >= db) a = ancestors[a->region.value * levels];
        if (db >= da) b = ancestors[b->region.value * levels];
      }
      return a;
    };
    // An owner change must start at an edge leaving a protected scope.
    // Walk only potential forwarding chains from those targets. A candidate
    // has exactly one successor, so even a cycle is examined at most once.
    // Incoming edges from untouched blocks still participate in the join.
    const auto candidate = [&](std::uint32_t b) {
      const auto& phase = graph_.phases[b];
      if (phase.phase == ExceptionPhase::kCatch || !phase.operation ||
          graph_.blocks[b].edge_count != 1) return false;
      const auto& op = graph_.ops[phase.operation->value];
      // Pure temporary transport can belong to the arm that uniquely enters
      // it: compiler finally initializes its pending sentinel outside the
      // protected PC range before joining the catch arm. Keep original SSA,
      // edge copies and semantic scopes; never absorb a throwing/effectful op.
      // es2abc likewise defers a protected assignment's register move until
      // after the try range (`try { r = f(); } catch {}`): a pure copy that
      // only the protected arm's normal exit reaches belongs to that arm.
      const bool copy = std::holds_alternative<ValueCopy>(op.operation) && op.result && op.use_count == 1;
      // A deferred assignment's move only feeds the join phi, on the edge that
      // leaves this block or its following jump-only blocks. Any other
      // consumer (a predicate load, a later read) starts ordinary code and
      // keeps its original owner.
      const auto jump_only = [&](std::uint32_t block) {
        const auto& phase = graph_.phases[block];
        if (!phase.operation) return graph_.blocks[block].edge_count == 1;
        const auto& jump = graph_.ops[phase.operation->value];
        return std::holds_alternative<ValueJump>(jump.operation) && jump.use_count == 0 && !jump.result &&
            graph_.blocks[block].edge_count == 1;
      };
      const auto pure_copy = [&](std::uint32_t block) {
        const auto& at = graph_.phases[block];
        if (!at.operation || graph_.blocks[block].edge_count != 1) return false;
        const auto& move = graph_.ops[at.operation->value];
        return std::holds_alternative<ValueCopy>(move.operation) && move.normal == LanguageEffect::kNone &&
            move.before_throw == LanguageEffect::kNone && move.exceptional == ExceptionalCompletion::kImpossible;
      };
      const auto phi_transport = [&] {
        if (!std::holds_alternative<ValueId>(graph_.uses[op.first_use.value].operand)) return false;
        bool any = false;
        for (auto use = graph_.values[op.result->value].first_use; use; use = graph_.uses[use->value].next) {
          const auto& u = graph_.uses[use->value];
          if (u.life != ValueLife::kLive) continue;
          const auto* edge = u.incoming ? std::get_if<EdgeId>(&*u.incoming) : nullptr;
          if (!std::holds_alternative<ValueId>(u.owner) || u.role != OperandRole::kPhiInput || !edge) return false;
          auto at = static_cast<std::uint32_t>(b);
          for (std::size_t hops = 0; at != graph_.edges[edge->value].source.value; ++hops) {
            if (hops == graph_.blocks.size() || graph_.blocks[at].edge_count != 1) return false;
            at = graph_.edges[graph_.blocks[at].first_edge.value].target.value;
            // The copy's own Commit phase carries the same operation; a
            // deferred assignment may be several moves ending in one jump.
            if (at != graph_.edges[edge->value].source.value && !jump_only(at) &&
                graph_.phases[at].operation != phase.operation && !pure_copy(at)) return false;
          }
          any = true;
        }
        return any;
      };
      const bool transport = (copy && (graph_.values[op.result->value].domain.Contains(VmValueKind::kHole) ||
                                       phi_transport())) ||
          std::holds_alternative<ValueHole>(op.operation);
      const bool jump = std::holds_alternative<ValueJump>(op.operation) && op.use_count == 0 && !op.result;
      return (jump || transport) && op.normal == LanguageEffect::kNone &&
          op.before_throw == LanguageEffect::kNone &&
          op.exceptional == ExceptionalCompletion::kImpossible;
    };
    nodes.front().examined = true;
    for (const auto& entry : entries_) nodes[entry.block.value].examined = true;
    bool any_candidate = false;
    for (const auto& edge : graph_.edges) {
      auto b = edge.target.value;
      const auto& source = owners_[edge.source.value];
      if (!source || source == owners_[b]) continue;
      while (!nodes[b].examined) {
        nodes[b].examined = true;
        if (!candidate(b)) break;
        nodes[b].candidate = true;
        any_candidate = true;
        b = graph_.edges[graph_.blocks[b].first_edge.value].target.value;
      }
    }
    if (!any_candidate) return;
    for (const auto& edge : graph_.edges) {
      if (nodes[edge.target.value].candidate) ++nodes[edge.target.value].pending;
    }
    std::size_t first = 0, last = 0;
    for (std::uint32_t b = 0; b < nodes.size(); ++b) {
      if (!nodes[b].candidate || nodes[b].pending == 0) queue[last++] = {b};
    }
    // Kahn propagation visits every edge once. Shared targets require unanimous
    // owners; unentered cycles remain unchanged for ordinary cycle rejection.
    // Retain original blocks/edges so phi copies and jump PC anchors still emit.
    while (first != last) {
      const auto source = queue[first++];
      const auto& block = graph_.blocks[source.value];
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        const auto target = graph_.edges[block.first_edge.value + e].target;
        auto& next = nodes[target.value];
        if (!next.candidate) continue;
        // The corridor continues the exact arm that enters it (a deferred
        // protected move stays in the innermost try whose normal exit reaches
        // it, even inside a finally wrapper). Different entering arms meet at
        // their nearest common scope, never above the original owner.
        const auto scope = entered_scope(owners_[source.value], owners_[target.value])
            ? owners_[source.value] : owners_[target.value];
        if (!next.seen) { next.incoming = scope; next.seen = true; }
        else next.incoming = common_scope(next.incoming, scope);
        Require(next.pending != 0, Error::kInput);
        if (--next.pending != 0) continue;
        owners_[target.value] = next.incoming;
        Require(last < queue.size(), Error::kInput);
        queue[last++] = target;
      }
    }
  }
  void Exit(TryId region, WorkBlockId target) {
    auto& exits = exits_[region.value];
    if (exits.size() == exits.capacity()) {
      Require(exits.size() <= (std::numeric_limits<std::size_t>::max() - 1) / 2, Error::kResourceLimit);
      const auto capacity = exits.empty() ? 1 : exits.size() * 2;
      exits.reserve(capacity);
    }
    exits.push_back(target);
  }
  bool Leaves(ControlScope scope, WorkBlockId target) const {
    // A handler jumping to its protected entry closes this catch instance and
    // re-enters the try wrapper on the next loop iteration. A protected-body
    // backedge to the same PC instead stays inside the existing try.
    return !Inside(scope.region, target) ||
        (scope.part == CatchPart::kHandler && regions_.regions[scope.region.value].body == target);
  }
  struct EdgeCounts { std::size_t projected = 0, exit_edges = 0; };
  EdgeCounts Exits() {
    EdgeCounts counts;
    for (std::size_t e = 0; e < graph_.edges.size(); ++e) {
      if (std::holds_alternative<RaiseTransfer>(regions_.transfers[e])) continue;
      ++counts.projected;
      const auto& edge = graph_.edges[e]; const auto owner = owners_[edge.source.value];
      if (owner && Leaves(*owner, edge.target)) {
        ++counts.exit_edges;
        Exit(owner->region, edge.target);
      }
    }
    // One child summary propagates once, not a walk over ancestors per edge.
    for (std::size_t i = regions_.layout.source_order.size(); i != 0; --i) {
      const auto r = regions_.layout.source_order[i - 1];
      auto& exits = exits_[r.value];
      std::sort(exits.begin(), exits.end(), [&](auto a, auto b) { return a < b; });
      exits.erase(std::unique(exits.begin(), exits.end()), exits.end());
      const auto parent = regions_.layout.regions[r.value].parent;
      if (parent) for (const auto exit : exits) {
        if (Leaves(*ScopeOf(parent), exit)) Exit(parent->region, exit);
      }
    }
    return counts;
  }
  ControlId Wrapper(TryId region) const {
    Require(region.value < wrappers_.size() && wrappers_[region.value].has_value(), Error::kRegion);
    return *wrappers_[region.value];
  }
  ControlId Target(WorkBlockId block, Scope scope, std::optional<TryExitSource> source = {}) {
    if (owners_[block.value] == scope) return {block.value};
    const auto entry = std::lower_bound(entries_.begin(), entries_.end(), std::pair{scope, block},
        [&](const RegionEntry& item, const auto& key) {
          return std::pair{item.parent, item.block} < key;
        });
    if (entry != entries_.end() && entry->parent == scope && entry->block == block)
      return Wrapper(entry->region);
    Require(source && scope && Leaves(*scope, block),
        Error::kCrossEntry);
    Require(unit_count_ < result_.mapping.units.size(), Error::kResourceLimit);
    const ControlId id{unit_count_++};
    result_.mapping.units[id.value] = TryExitUnit{scope->region, scope->part, *source, block};
    result_.owners[id.value] = scope->region;
    return id;
  }
  void Arc(ControlId source, ControlId target, FlowEdgeKind kind, std::optional<EdgeId> original) {
    Require(edge_count_ < result_.edges.size(), Error::kResourceLimit);
    auto& block = result_.blocks[source.value];
    Require(block.arc_count < kMaxNormalSuccessors, Error::kInput);
    result_.edges[edge_count_] = {{source.value}, {target.value}, kind, block.arc_count++};
    result_.mapping.arcs[edge_count_++] = {original};
  }
  const ValueProgram& graph_;
  const ExceptionPlan& regions_;
  ExceptionTopology result_;
  struct PreservingReturn { OpId operation; std::optional<WorkBlockId> suspension; };
  std::vector<PreservingReturn> preserving_;
  std::vector<Scope> owners_,parents_;
  std::span<const std::uint8_t> retained_;
  std::vector<std::optional<ControlId>> wrappers_;
  std::uint32_t wrapper_end_ = 0;
  std::vector<RegionInterval> intervals_;
  std::vector<RegionEntry> entries_;
  std::vector<std::vector<WorkBlockId>> exits_;
  std::uint32_t unit_count_ = 0;
  std::uint32_t edge_count_ = 0;
};
}  // namespace
void ProjectPhasePrefix(const ValueProgram& graph, WorkBlockId block, ControlVertex& vertex) {
  const auto& phase = graph.phases[block.value];
  if (!phase.operation) return;
  const auto& operation = graph.ops[phase.operation->value];
  if (operation.block != block || operation.life != ValueLife::kLive) return;
  if (const auto* yield = std::get_if<ValueYield>(&operation.operation);
      yield && yield->origin.Get().return_route) {
    // Completion recovery needs a statement at the suspension site so a
    // pending RETURN can run its cleanup without executing the NEXT prefix.
    vertex.prefix = ControlPrefixPlacement::kExcluded;
    return;
  }
  if (!std::holds_alternative<ValueLexicalStore>(operation.operation)) return;
  vertex.lexical_store = true;
  if (!graph.environment_renewal) return;
  const auto& initializers = graph.environment_renewal->proof.initializers;
  if (phase.instruction.value < initializers.size() && initializers[phase.instruction.value])
    vertex.prefix = ControlPrefixPlacement::kLinearDeclaration;
}
std::vector<std::optional<CatchScope>> ProjectExceptionScopes(const ValueProgram& graph,
    const ExceptionPlan& regions,std::span<const std::uint8_t> retained) {
  return Projection(graph,regions,retained).Scopes();
}
ExceptionTopology ProjectExceptionControl(const ValueProgram& graph,
    const ExceptionPlan& regions, TryExitMode mode,
    std::optional<ControlLoopScopeDemand> loop_scope) {
  auto topology = Projection(graph, regions).Build(mode, loop_scope);
  topology.loops.ordinary_exception_projection = true;
  return topology;
}
}  // namespace abcd::source

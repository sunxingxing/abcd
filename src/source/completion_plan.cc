// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "completion_plan.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "control_skeleton.h"
#include "forward_control.h"

namespace abcd::source {
std::optional<ControlId> ForwardRethrowScope(const ExceptionControl& control,
    ControlId guard, analysis::WorkBlockId rethrow) {
  const auto& nodes = control.skeleton.nodes;
  const auto& forward = control.skeleton.forward_regions;
  if (!forward || guard.value >= nodes.size()) return {};
  const auto& branch = nodes[guard.value];
  if (!branch.arms || branch.next) return {};
  std::optional<ControlId> result;
  for (const auto arm : {branch.arms->taken, branch.arms->fallthrough}) {
    if (!arm || arm->value >= nodes.size()) return {};
    const auto& jump = nodes[arm->value];
    const auto* transfer = std::get_if<RegionTransfer>(&jump.synthetic);
    if (!transfer || jump.arms || jump.next || transfer->scope.value >= forward->regions.size()) return {};
    const auto& scope = forward->regions[transfer->scope.value];
    if (!scope.target || scope.wrapper.value >= nodes.size()) return {};
    auto cursor = nodes[scope.wrapper.value].next;
    if (!cursor || cursor->value >= nodes.size() || nodes[cursor->value].block != scope.target) return {};
    // Follow only the checked landing's straight-line phases. The throw
    // stays at its original site, including all preceding copies/effects.
    for (std::size_t count = 0; cursor && count < control.units.size(); ++count) {
      if (cursor->value >= control.units.size() || cursor->value >= nodes.size()) return {};
      const auto* phase = std::get_if<PhaseControlUnit>(&control.units[cursor->value]);
      const auto& node = nodes[cursor->value];
      if (!phase || node.arms || !std::holds_alternative<std::monostate>(node.synthetic)) break;
      if (phase->block == rethrow) {
        if (result || node.next) return {};
        result = scope.wrapper;
        break;
      }
      cursor = node.next;
    }
  }
  return result;
}
bool NeedsYieldCleanup(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    analysis::OpId id) {
  const auto* yield = std::get_if<analysis::ValueYield>(&graph.ops[id.value].operation);
  return yield && yield->origin.Get().return_route &&
      (!evaluation.for_of || !std::ranges::binary_search(evaluation.for_of->yield_returns, id, {}, &ForOfYieldReturn::yield));
}
namespace {
bool ValueThrowPayload(const analysis::ValueOperation& op){const auto* thrown=std::get_if<analysis::ValueThrow>(&op);return thrown&&thrown->kind==analysis::ThrowKind::kValue;}
using namespace analysis;
void Require(bool condition) { if (!condition) throw CompletionError::kInput; }
bool Same(const ValueOperand& a, const ValueOperand& b) {
  if (a.index() != b.index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    if constexpr (std::is_same_v<T, SpecialValue>) return value == std::get<T>(b);
    else return value.value == std::get<T>(b).value;
  }, a);
}
bool CleanupOperation(const ValueOperation& operation) {
  // Lexical/module/closure protocols need their own dynamic-environment pairing;
  // identical depth/slot numbers are NOT proof of the same dynamic storage.
  return std::visit([](const auto& op) {
    using T = std::decay_t<decltype(op)>;
    return std::is_same_v<T, ValueCopy> || std::is_same_v<T, ValueUnary> ||
        std::is_same_v<T, ValueBinary> || std::is_same_v<T, ValueString> ||
        std::is_same_v<T, ValueNamedRead> || std::is_same_v<T, ValueNamedWrite> ||
        std::is_same_v<T, ValuePropertyRead> || std::is_same_v<T, ValuePropertyWrite> || std::is_same_v<T, ValuePropertyDelete> ||
        std::is_same_v<T, ValueInvoke> || std::is_same_v<T, ValueSuperCall> || std::is_same_v<T, ValueSuperSpread> || std::is_same_v<T, ValueSuperCheck> || std::is_same_v<T, ValueConstruct> || std::is_same_v<T, ValueConstructApply> ||
        std::is_same_v<T, ValueArrayAllocation> || std::is_same_v<T, ValueObjectAllocation> ||
        std::is_same_v<T, ValueGlobalRead> || std::is_same_v<T, ValueGlobalObject> ||
        std::is_same_v<T, ValueSymbolConstructor> || std::is_same_v<T, ValueObjectRest> || std::is_same_v<T, ValueCopyProperties> || std::is_same_v<T, ValueThisProperty> || std::is_same_v<T, ValueNewTarget> || std::is_same_v<T, ValueFrameThis> ||
        std::is_same_v<T, ValueFrameFunction> || std::is_same_v<T, ValueDebugger> ||
        std::is_same_v<T, ValueYield>;
  }, operation);
}
bool SameCleanupOperation(const ValueOperation& a, const ValueOperation& b) {
  // Yield sites have different protocol PCs/registers, not different language
  // operators. The owner normalizes each site; Pair below must still match SSA
  // inputs, effects and throw dispatch. Both origins remain in the tree.
  if (const auto* yield = std::get_if<ValueYield>(&a)) {
    const auto* other = std::get_if<ValueYield>(&b);
    return other && yield->origin.Get().form == other->origin.Get().form &&
        yield->origin.Get().execution == other->origin.Get().execution;
  }
  return a == b;
}
struct Corridor {
  std::vector<ControlId> nodes;
  std::vector<OpId> operations;
  std::optional<ControlId> transfer;
  std::optional<OpId> return_guard;
  std::optional<ControlId> handler_boundary;
};
struct SharedCompletion {
  bool valid = true;
  bool uncaught = false;
  std::optional<WorkBlockId> handler;
  std::optional<LoopId> loop;
};
class CompletionBuilder {
 public:
  CompletionBuilder(const ValueProgram& graph, const ExceptionPlan& exceptions,
      const ExceptionControl& control, const EvaluationPlan& evaluation)
      : graph_(graph), exceptions_(exceptions), control_(control), evaluation_(evaluation) {}
  CompletionPlan Build() {
    Require(!graph_.phases.empty() && graph_.revision == exceptions_.revision &&
        graph_.cfg_revision == exceptions_.cfg_revision && graph_.revision == control_.skeleton.revision &&
        graph_.cfg_revision == control_.skeleton.cfg_revision && graph_.revision == evaluation_.revision &&
        graph_.cfg_revision == evaluation_.cfg_revision && evaluation_.flow == EvaluationFlow::kPhased &&
        evaluation_.operations.size() == graph_.ops.size() &&
        (evaluation_.aliases.empty() || evaluation_.aliases.size() == graph_.values.size()));
    incoming_.resize(control_.skeleton.nodes.size());
    visited_.resize(control_.skeleton.nodes.size());
    body_loops_.resize(control_.skeleton.loops.size());
    path_positions_.resize(graph_.blocks.size());
    peers_.resize(graph_.values.size());
    exits_.resize(graph_.ops.size());
    CanonicalCopies();
    for (const auto& node : control_.skeleton.nodes) {
      const auto count = [&](std::optional<ControlId> target) {
        if (target) { Require(target->value < incoming_.size()); ++incoming_[target->value]; }
      };
      count(node.next);
      if (node.arms) { count(node.arms->taken); count(node.arms->fallthrough); }
    }
    for (std::size_t e = 0; e < graph_.exceptional_exits.size(); ++e) {
      const auto op = graph_.exceptional_exits[e].op;
      Require(op.value < exits_.size() && !exits_[op.value]); exits_[op.value] = e;
    }
    Require(control_.regions.size() == exceptions_.regions.size());
    regions_.resize(control_.regions.size());
    Require(exceptions_.layout.source_order.size() <= regions_.size());
    SharedGuards();
    // Only implicit joins consume the per-region summaries. Forward joins
    // continue to use their independently checked rethrow and landing.
    if (std::ranges::any_of(shared_guards_, [](const auto& guard) { return guard.has_value(); }))
      PrepareSharedScopes();
    // Source order is outer-before-inner, independent of encoded TryId order.
    // Summarize each owned body/handler once; never replay descendant graphs
    // for every ancestor. Shared summaries retain unresolved ancestor-loop
    // transfers until the owning protected/handler scope consumes them.
    for (auto i = exceptions_.layout.source_order.rbegin(); i != exceptions_.layout.source_order.rend(); ++i) {
      const auto r = i->value;
      Require(r < regions_.size() && !regions_[r].ready);
      if (!control_.regions[r]) continue;
      stamp_ = static_cast<std::size_t>(r) + 1;
      const auto& region = *control_.regions[r];
      const auto body = Body(*i, region.body);
      const auto handler = Body(*i, region.handler);
      if (!shared_completions_.empty()) {
        auto shared = SharedScope(*i, region.body, false);
        Merge(shared, SharedScope(*i, region.handler, true));
        shared_completions_[r] = shared;
      }
      regions_[r] = {body, handler, true};
    }
    CompletionPlan plan{graph_.revision, graph_.cfg_revision, {}};
    for (std::uint32_t r = 0; r < control_.regions.size(); ++r) {
      if (!control_.regions[r]) continue;
      stamp_ = static_cast<std::size_t>(r) + 1;
      const auto& region = *control_.regions[r];
      const auto next = control_.skeleton.nodes[region.wrapper.value].next;
      if (next && !shared_completions_.empty() && shared_guards_[r] && SharedExit(r)) {
        const auto binding = exceptions_.regions[r].binding;
        Require(binding.has_value());
        FinalizerRegion shared{{r},
                               NormalCompletion{},
                               ThrowCompletion{binding->value},
                               {},
                               {},
                               {},
                               {},
                               {},
                               {}};
        shared.shared_guard = shared_guards_[r];
        Append(plan.finalizers, std::move(shared));
        continue;
      }
      if (!next) {
        // A bare abrupt suffix is consumed into the protected body's control
        // tree, not exposed as wrapper.next. Only straight tails qualify here;
        // moving a nonthrowing jump out of try preserves all body effects.
        Corridor normal, handler;
        const auto binding = exceptions_.regions[r].binding;
        if (!binding || !Path(region.body, normal, true) ||
            !Path(region.handler, handler, true) || !normal.transfer ||
            !handler.transfer || !handler.operations.empty()) continue;
        bool suspended = false;
        for (const auto op : normal.operations) {
          suspended |= std::holds_alternative<ValueYield>(graph_.ops[op.value].operation);
        }
        if (suspended) continue;
        const auto& left = std::get<LoopTransfer>(control_.skeleton.nodes[normal.transfer->value].synthetic);
        const auto& right = std::get<LoopTransfer>(control_.skeleton.nodes[handler.transfer->value].synthetic);
        if (left.loop != right.loop || left.kind != right.kind) continue;
        const PendingCompletion replacement = left.kind == LoopTransferKind::kBreak ?
            PendingCompletion{BreakCompletion{left.loop}} : PendingCompletion{ContinueCompletion{left.loop}};
        Append(plan.finalizers, FinalizerRegion{{r}, NormalCompletion{}, ThrowCompletion{binding->value},
            {}, {}, std::move(normal.nodes), std::move(handler.nodes), {}, replacement,
            CleanupTransferPair{*normal.transfer, *handler.transfer}, CleanupPlacement::kBodyTail});
        continue;
      }
      if (!regions_[r].body) continue;
      Corridor normal, handler;
      if (!Path(region.handler, handler, true)) continue;
      const bool complete_normal = Path(*next, normal, false) && !normal.transfer;
      if (normal.transfer && handler.transfer) {
        const auto& left = std::get<LoopTransfer>(control_.skeleton.nodes[normal.transfer->value].synthetic);
        const auto& right = std::get<LoopTransfer>(control_.skeleton.nodes[handler.transfer->value].synthetic);
        const auto binding = exceptions_.regions[r].binding;
        if (!binding || left.loop != right.loop || left.kind != right.kind ||
            normal.operations.size() != handler.operations.size()) continue;
        std::vector<CleanupPair> pairs;
        bool equal = true;
        for (std::size_t i = 0; i < normal.operations.size(); ++i) {
          const auto a = normal.operations[i], b = handler.operations[i];
          if (!Pair(a, b, {r})) { equal = false; break; }
          Append(pairs, CleanupPair{a, b});
        }
        if (!equal) continue;
        const PendingCompletion replacement = left.kind == LoopTransferKind::kBreak ?
            PendingCompletion{BreakCompletion{left.loop}} : PendingCompletion{ContinueCompletion{left.loop}};
        // A finalizer may consist solely of the overriding loop transfer.
        // Do not invent an opcode anchor or require an unrelated cleanup call.
        const auto normal_exit = pairs.empty() ? std::nullopt : std::optional{pairs.back().normal};
        const auto exceptional_exit = pairs.empty() ? std::nullopt : std::optional{pairs.back().exceptional};
        Append(plan.finalizers, FinalizerRegion{{r}, NormalCompletion{}, ThrowCompletion{binding->value},
            normal_exit, exceptional_exit, std::move(normal.nodes), std::move(handler.nodes),
            std::move(pairs), replacement, CleanupTransferPair{*normal.transfer, *handler.transfer}});
        continue;
      }
      // A normal completion continues after the paired cleanup prefix; those
      // following operations are not part of finally and must stay outside it.
      // Path retains its straight prefix at a branch/region boundary. Once the
      // entire cleanup fits there, the existing control tree owns the suffix.
      if (handler.operations.size() >= 2 &&
          ((!complete_normal && normal.operations.size() >= handler.operations.size() - 1) ||
           normal.operations.size() > handler.operations.size())) {
        const auto thrown = handler.operations.back();
        const auto binding = exceptions_.regions[r].binding;
        if (!binding || !ValueThrowPayload(graph_.ops[thrown.value].operation) ||
            !Same(Operand(thrown, 0), ValueOperand{binding->value})) continue;
        std::vector<CleanupPair> pairs;
        bool equal = true;
        for (std::size_t i = 0; i + 1 < handler.operations.size(); ++i) {
          const auto a = normal.operations[i], b = handler.operations[i];
          if (!Pair(a, b, {r})) { equal = false; break; }
          Append(pairs, CleanupPair{a, b});
        }
        if (!equal) continue;
        const auto last = pairs.back().normal;
        Append(plan.finalizers, FinalizerRegion{{r}, NormalCompletion{}, ThrowCompletion{binding->value},
            last, thrown, std::move(normal.nodes), std::move(handler.nodes), std::move(pairs), {}});
        continue;
      }
      if (!complete_normal) continue;
      if (normal.operations.empty() || handler.operations.size() != normal.operations.size()) continue;
      const auto returned = normal.operations.back(), thrown = handler.operations.back();
      const auto& normal_exit = graph_.ops[returned.value].operation;
      const auto& handler_exit = graph_.ops[thrown.value].operation;
      const auto binding = exceptions_.regions[r].binding;
      const bool preserve = (std::holds_alternative<ValueReturn>(normal_exit) ||
          ValueThrowPayload(normal_exit)) &&
          ValueThrowPayload(handler_exit) && binding &&
          Same(Operand(thrown, 0), ValueOperand{binding->value});
      const bool replace_return = std::holds_alternative<ValueReturn>(normal_exit) &&
          std::holds_alternative<ValueReturn>(handler_exit);
      const bool replace_throw = ValueThrowPayload(normal_exit) &&
          ValueThrowPayload(handler_exit);
      if (!preserve && !replace_return && !replace_throw) continue;
      // A replacement terminal is itself the finalizer action. Preserving an
      // incoming completion still needs actual cleanup before its terminal.
      if (preserve && normal.operations.size() < 2) continue;
      const auto pending = Operand(returned, 0);
      if (!binding || (preserve &&
          !Available(pending, graph_.ops[normal.operations.front().value].block))) continue;
      std::vector<CleanupPair> pairs;
      bool equal = true;
      for (std::size_t i = 0; i + 1 < normal.operations.size(); ++i) {
        const auto a = normal.operations[i], b = handler.operations[i];
        if (!Pair(a, b, {r})) { equal = false; break; }
        Append(pairs, CleanupPair{a, b});
      }
      if (!equal) continue;
      std::optional<PendingCompletion> replacement;
      if (!preserve) {
        if (!Pair(returned, thrown, {r}, true)) continue;
        Append(pairs, CleanupPair{returned, thrown});
        replacement = replace_return ? PendingCompletion{ReturnCompletion{pending}} :
            PendingCompletion{ThrowCompletion{pending}};
      }
      // An overwritten normal path need not invent a discarded source return.
      // Emit the actual protected effects and let finally supply its completion.
      const PendingCompletion incoming = !preserve ? PendingCompletion{NormalCompletion{}} :
          ValueThrowPayload(normal_exit) ? PendingCompletion{ThrowCompletion{pending}} :
          PendingCompletion{ReturnCompletion{pending}};
      Append(plan.finalizers, FinalizerRegion{{r}, incoming, ThrowCompletion{binding->value},
          returned, thrown, std::move(normal.nodes), std::move(handler.nodes), std::move(pairs), replacement});
    }
    YieldReturns(plan);
    RetainedReturns(plan);
    return plan;
  }
 private:
  std::optional<ControlId> PhysicalEntry(ControlId entry) const {
    if (control_.skeleton.forward_regions) {
      const auto& scopes = control_.skeleton.forward_regions->regions;
      // Region wrappers introduce labels, not executable sites.
      std::size_t wrappers = 0;
      while (entry.value < control_.skeleton.nodes.size()) {
        const auto* wrapper = std::get_if<RegionControl>(&control_.skeleton.nodes[entry.value].synthetic);
        if (!wrapper) break;
        if (++wrappers > scopes.size() || wrapper->scope.value >= scopes.size()) return {};
        const auto& scope = scopes[wrapper->scope.value];
        if (scope.wrapper != entry) return {};
        entry = scope.body;
      }
    }
    if (entry.value >= control_.skeleton.nodes.size()) return {};
    return entry;
  }
  void RetainedReturns(CompletionPlan& plan) {
    if (!evaluation_.for_of) return;
    stamp_ = regions_.size();
    for (std::uint32_t n = 0; n < control_.units.size(); ++n) {
      if (!rethrow_guards_.empty() && control_.skeleton.forward_regions &&
          control_.skeleton.nodes[n].arms) {
        if (const auto* phase = std::get_if<PhaseControlUnit>(&control_.units[n])) {
          const auto guard = graph_.phases[phase->block.value].operation;
          if (guard && rethrow_guards_.contains(*guard)) guard_controls_.emplace(*guard, ControlId{n});
        }
      }
      const auto* unit = std::get_if<ProtocolCloseUnit>(&control_.units[n]);
      if (!unit || unit->continuation != CloseContinuationPlacement::kRequiresFinalizer) continue;
      const auto next = control_.skeleton.nodes[n].next;
      if (!next) continue;
      // Match the pending target against the first physical phase, but
      // keep the complete wrapper chain in Path for join/ownership checks.
      const auto physical = PhysicalEntry(*next);
      if (!physical || physical->value >= control_.units.size()) continue;
      const auto& first = control_.units[physical->value];
      const auto* start = std::get_if<PhaseControlUnit>(&first);
      const auto* nested = std::get_if<TryControlUnit>(&first);
      if (!start && (!nested || nested->region.value >= control_.regions.size() ||
          !control_.regions[nested->region.value])) continue;
      const auto entry = start ? start->block : control_.regions[nested->region.value]->entry_phase;
      if (unit->pending.kind != PendingCompletionKind::kBreak ||
          unit->pending.target != CompletionTarget{graph_.phases[entry.value].input}) continue;
      Require(unit->first_port <= control_.protocol_ports.size() &&
          unit->port_count <= control_.protocol_ports.size() - unit->first_port);
      CompletionPlan::RetainedReturn route{{n}};
      bool preserves = true, success = false;
      for (const auto& port : std::span(control_.protocol_ports).subspan(unit->first_port, unit->port_count)) {
        if (port.pending.kind == PendingCompletionKind::kThrow) continue;
        const auto* edge = std::get_if<CompletionEdge>(&port.exit);
        if (!edge || port.pending != unit->pending) { preserves = false; break; }
        success = true;
      }
      if (!preserves || !success) continue;
      // The native action is still an original Break to the retained entry.
      // The corridor only proves its actual normal termination. Original
      // exception sites remain ordinary effects with their independent ports.
      Corridor path;
      ++stamp_;
      if (!Path(*next, path, false, {}, false, true) || path.transfer || path.operations.empty()) continue;
      route.return_guard = path.return_guard;
      route.terminal = path.operations.back();
      if (!std::holds_alternative<ValueReturn>(graph_.ops[route.terminal.value].operation)) continue;
      route.payload = Operand(route.terminal, 0);
      // A merge inside cleanup can still carry an unchanged pre-close
      // binding. Use the same verified alias as AvailableRetainedPayload.
      auto source = route.payload;
      if (const auto* value = std::get_if<ValueId>(&source); value && !evaluation_.aliases.empty())
        source = evaluation_.aliases[value->value];
      if (const auto block = DefinitionBlock(source);
          block && path_positions_[block->value].stamp == stamp_) continue;
      const auto scope = start ? Scope(entry) : exceptions_.layout.regions[nested->region.value].parent;
      if (!scope) continue;
      route.protection = *scope;
      path.operations.pop_back();
      // A literal spelled inside the return is not a cleanup statement.
      // Retain its original path and the independent payload availability
      // check. Materialized copies still participate in cleanup pairing.
      const auto terminal_use = graph_.ops[route.terminal.value].first_use;
      std::erase_if(path.operations, [&](OpId id) {
        const auto& placement = evaluation_.operations[id.value];
        return placement.kind == EvaluationKind::kInline && placement.consumer == terminal_use &&
            std::holds_alternative<ValueCopy>(graph_.ops[id.value].operation) &&
            !std::holds_alternative<ValueId>(route.payload) && Operand(id, 0) == route.payload;
      });
      route.path = std::move(path.nodes);
      route.cleanup = std::move(path.operations);
      Append(plan.retained_returns, std::move(route));
    }
    if (plan.retained_returns.empty()) return;
    std::vector<RethrowOwner> rethrows;
    std::vector<CompletionPlan::RetainedHandler> candidates;
    IndexHandlerRethrows(plan, rethrows, candidates);
    const auto handlers_stamp = ++stamp_;
    for (const auto& handler : candidates) MarkCleanupDefinitions(handler.path, handlers_stamp);
    BindCleanupOwners(plan, rethrows, candidates, handlers_stamp);
  }
  std::optional<CatchScope> Scope(WorkBlockId block) const {
    const auto instruction = graph_.phases[block.value].instruction;
    Require(instruction.value < exceptions_.layout.scopes.size());
    return exceptions_.layout.scopes[instruction.value];
  }
  struct RethrowOwner {
    std::optional<OpId> rethrow;
    std::optional<std::uint32_t> finalizer;
    bool ambiguous = false;
    bool required = false;
    bool shared_rethrow = false;
  };
  std::size_t ScopeIndex(CatchScope scope) const {
    return 2 * std::size_t(scope.region.value) + (scope.part == CatchPart::kHandler);
  }
  void IndexHandlerRethrows(const CompletionPlan& plan, std::vector<RethrowOwner>& rethrows,
                            std::vector<CompletionPlan::RetainedHandler>& candidates) {
    rethrows.resize(2 * exceptions_.regions.size());
    for (const auto& route : plan.retained_returns) {
      rethrows[ScopeIndex(route.protection)].required = true;
    }
    for (auto i = exceptions_.layout.source_order.rbegin(); i != exceptions_.layout.source_order.rend(); ++i) {
      if (!rethrows[ScopeIndex({*i, CatchPart::kProtected})].required &&
          !rethrows[ScopeIndex({*i, CatchPart::kHandler})].required) continue;
      if (const auto parent = exceptions_.layout.regions[i->value].parent)
        rethrows[ScopeIndex(*parent)].required = true;
    }
    struct HandlerBinding { ValueId value; TryId region; };
    std::vector<HandlerBinding> bindings;
    for (const auto region : exceptions_.layout.source_order) {
      const auto& binding = exceptions_.regions[region.value].binding;
      if (binding && control_.regions[region.value] && rethrows[ScopeIndex({region, CatchPart::kProtected})].required)
        Append(bindings, HandlerBinding{binding->value, region});
    }
    std::sort(bindings.begin(), bindings.end(), [&](const auto& a, const auto& b) {
      return a.value < b.value;
    });
    for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& operation = graph_.ops[i];
      if (operation.life != ValueLife::kLive || !ValueThrowPayload(operation.operation)) continue;
      const auto operand = Operand({i}, 0);
      const auto* input = std::get_if<ValueId>(&operand);
      if (!input) continue;
      // A transport phi can retain distinct storage while all incoming
      // edges carry the same caught exception. Preserve ambiguity checks.
      const auto value = RetainedIdentity(*input);
      if (!std::holds_alternative<CatchDefinition>(graph_.values[value.value].origin)) continue;
      const auto binding = std::lower_bound(bindings.begin(), bindings.end(), value,
          [&](const auto& entry, ValueId target) { return entry.value < target; });
      if (binding == bindings.end() || binding->value != value) continue;
      const auto next = std::next(binding);
      if (next != bindings.end() && next->value == value) continue;
      auto& owner = rethrows[ScopeIndex({binding->region, CatchPart::kProtected})];
      owner.ambiguous |= owner.rethrow.has_value();
      owner.rethrow = OpId{i};
    }
    // SharedGuards already verified the unique caught-value/Hole join,
    // comparison and rethrow. Retain that same operation across the join
    // instead of requiring the throw operand to be the raw catch value.
    for (std::size_t i = 0; i < shared_rethrows_.size(); ++i) {
      if ((!shared_guards_[i] && (forward_joins_.empty() || !forward_joins_[i])) || !shared_rethrows_[i]) continue;
      auto& owner = rethrows[ScopeIndex({TryId{static_cast<std::uint32_t>(i)}, CatchPart::kProtected})];
      if (!owner.required || owner.rethrow) continue;
      owner.rethrow = shared_rethrows_[i];
      owner.shared_rethrow = true;
    }
    // Record only local cleanup proposals. A handler executes outside
    // its own protected scope, so inheritance is resolved at the use.
    for (const auto region : exceptions_.layout.source_order) {
      auto& protected_arm = rethrows[ScopeIndex({region, CatchPart::kProtected})];
      // A direct identity-only handler can relay an exception after a
      // different handler has cleaned up. Its own dispatch is unchanged.
      if (protected_arm.rethrow && !protected_arm.ambiguous) {
        auto handler = RetainedHandler(region, *protected_arm.rethrow);
        if (handler) {
          if (handler->cleanup.empty()) protected_arm.rethrow.reset();
          else {
            protected_arm.finalizer = static_cast<std::uint32_t>(candidates.size());
            Append(candidates, std::move(*handler));
          }
        }
      }
    }
  }
  // A nested rethrow only competes for a return if its complete cleanup
  // could pair with that return. Index active protected scopes by cardinality,
  // then prove every operation and operand of the unique candidate. Never
  // choose between two plausible owners or bypass an unproved handler.
  void BindCleanupOwners(CompletionPlan& plan, const std::vector<RethrowOwner>& owners,
                         std::vector<CompletionPlan::RetainedHandler>& handlers,
                         std::size_t handlers_stamp) {
    if (handlers.empty()) return;
    struct Scope {
      std::vector<std::size_t> children, returns;
    };
    const auto root = owners.size();
    std::vector<Scope> scopes(root + 1);
    for (const auto region : exceptions_.layout.source_order) {
      const auto parent = exceptions_.layout.regions[region.value].parent;
      for (const auto part : {CatchPart::kProtected, CatchPart::kHandler}) {
        const auto id = ScopeIndex({region, part});
        if (owners[id].required) scopes[parent ? ScopeIndex(*parent) : root].children.push_back(id);
      }
    }
    for (std::size_t i = 0; i < plan.retained_returns.size(); ++i)
      scopes[ScopeIndex(plan.retained_returns[i].protection)].returns.push_back(i);
    struct Visit { std::size_t scope; bool leaving; };
    std::vector<Visit> pending{{root, false}};
    std::map<std::size_t, std::vector<std::size_t>> active;
    std::size_t depth = 0;
    while (!pending.empty()) {
      const auto [scope, leaving] = pending.back();
      pending.pop_back();
      if (scope != root && owners[scope].rethrow) {
        const auto& owner = owners[scope];
        if (owner.ambiguous || !owner.finalizer) continue;
        auto& candidates = active[handlers[*owner.finalizer].cleanup.size()];
        if (leaving) {
          candidates.pop_back();
          --depth;
          continue;
        }
        candidates.push_back(scope);
        ++depth;
        pending.push_back({scope, true});
      }
      for (const auto child : scopes[scope].children) pending.push_back({child, false});
      for (const auto index : scopes[scope].returns) {
        auto& route = plan.retained_returns[index];
        const auto found = active.find(route.cleanup.size());
        if (found == active.end() || found->second.size() != 1) continue;
        const auto& owner = owners[found->second.front()];
        ++stamp_;
        if (MatchesRetainedCleanup(route, handlers[*owner.finalizer], handlers_stamp)) {
          route.finalizer = owner.finalizer;
          route.shared_rethrow = owner.shared_rethrow || depth > 1;
        }
      }
    }
    // A rethrow alone is not a cleanup certificate. Publish only handlers
    // paired to an actual return, sharing one owner across matching routes.
    std::vector<std::optional<std::uint32_t>> published(handlers.size());
    for (auto& route : plan.retained_returns) {
      if (!route.finalizer) continue;
      auto& index = published[*route.finalizer];
      if (!index) {
        index = static_cast<std::uint32_t>(plan.retained_handlers.size());
        Append(plan.retained_handlers, std::move(handlers[*route.finalizer]));
      }
      route.finalizer = index;
    }
  }
  // A checked break to the cleanup boundary skips the remaining lexical
  // suffix. Preserve predicate polarity and count that suffix in the other
  // arm, never as an unconditional continuation.
  bool SplitCleanup(ControlArms& arms, std::optional<ControlId>& next, ForwardScopeId boundary) const {
    const auto exits = [&](std::optional<ControlId> id) {
      if (!id || id->value >= control_.skeleton.nodes.size()) return false;
      const auto& node = control_.skeleton.nodes[id->value];
      const auto* exit = std::get_if<RegionTransfer>(&node.synthetic);
      return exit && exit->scope == boundary && !node.next && !node.arms;
    };
    if (!next) return false;
    if (!arms.fallthrough && exits(arms.taken)) arms = {{}, next};
    else if (!arms.taken && exits(arms.fallthrough)) arms = {next, {}};
    else return false;
    next.reset();
    return true;
  }
  std::optional<CompletionPlan::RetainedHandler> RetainedHandler(TryId region, OpId rethrow) {
    const auto& original = *control_.regions[region.value];
    Corridor path;
    const auto join = forward_joins_.empty() || shared_rethrows_.empty() ||
        shared_rethrows_[region.value] != rethrow ? std::nullopt : forward_joins_[region.value];
    const auto first = PhysicalEntry(original.handler);
    if (!first) return {};
    const auto entry = *first;
    bool complete = Path(entry, path, true, {}, false, true);
    // When the normal path cannot reach a shared finalizer, the caught
    // value can reach its Hole comparison directly. The whole handler then
    // includes dispatch and rethrow. Pair only the guarded cleanup arm.
    const auto guarded_rethrow = [&] {
      if (!path.handler_boundary || !evaluation_.holes) return false;
      // The other arm may contain the implicit return. Only value copies
      // may precede that return, never a second cleanup or an effect.
      auto count = path.operations.size();
      if (count >= 2 && std::holds_alternative<ValueReturn>(graph_.ops[path.operations[count - 2].value].operation)) {
        --count;
        while (count >= 2 && std::holds_alternative<ValueCopy>(graph_.ops[path.operations[count - 2].value].operation))
          --count;
      }
      if (count < 3) return false;
      const auto branch = path.operations[count - 2];
      if (!std::holds_alternative<ValueBranch>(graph_.ops[branch.value].operation)) return false;
      const auto predicate = Operand(branch, 0);
      const auto* value = std::get_if<ValueId>(&predicate);
      const auto* producer = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
      if (!producer || producer->op != path.operations[count - 3]) return false;
      const auto& comparisons = evaluation_.holes->comparisons;
      const auto found = std::ranges::lower_bound(comparisons, producer->op, {}, &HoleComparison::operation);
      const auto payload = Operand(rethrow, 0);
      const auto* caught = std::get_if<ValueId>(&payload);
      return found != comparisons.end() && found->operation == producer->op && caught &&
          RetainedIdentity(found->payload) == RetainedIdentity(*caught);
    };
    if (complete && !path.transfer && !path.operations.empty() && path.operations.back() == rethrow &&
        !guarded_rethrow()) {
      path.operations.pop_back();
      return CompletionPlan::RetainedHandler{region, rethrow, {}, CleanupPlacement::kBodyTail,
          std::move(path.nodes), std::move(path.operations)};
    }
    if (path.nodes.empty()) return {};
    // A failed whole-handler walk may have crossed the guard and stopped
    // inside a nested rethrow. Start the conditional proof at its enclosing
    // boundary, never at the last visited nested operation.
    auto guard = path.handler_boundary ? path.handler_boundary : control_.skeleton.nodes[path.nodes.back().value].next;
    std::optional<ControlId> forward_scope;
    auto placement = CleanupPlacement::kBodyTail;
    // Encoded protection can end at an independently verified region port.
    // The lexical continuation already carries the registered original target.
    if (guard && guard->value < control_.units.size()) {
      const auto* exit = std::get_if<TryExitUnit>(&control_.units[guard->value]);
      if (exit && exit->region == region && exit->part == CatchPart::kHandler &&
          exit->target == (join ? join : original.exit)) {
        auto next = control_.skeleton.nodes[original.wrapper.value].next;
        if (join) {
          const auto port = control_.skeleton.nodes[guard->value].next;
          if (!port || port->value >= control_.skeleton.nodes.size()) return {};
          const auto* transfer = std::get_if<RegionTransfer>(&control_.skeleton.nodes[port->value].synthetic);
          const auto& scopes = control_.skeleton.forward_regions->regions;
          if (!transfer || transfer->scope.value >= scopes.size()) return {};
          const auto& scope = scopes[transfer->scope.value];
          if (scope.wrapper.value >= control_.skeleton.nodes.size()) return {};
          forward_scope = scope.wrapper;
          next = control_.skeleton.nodes[scope.wrapper.value].next;
          if (!next || next->value >= control_.units.size()) return {};
          const auto* phase = std::get_if<PhaseControlUnit>(&control_.units[next->value]);
          if (!phase || phase->block != *join) return {};
        }
        if (!next) return {};
        path = {};
        complete = Path(*next, path, false, {}, true);
        if (complete || path.nodes.empty()) return {};
        guard = control_.skeleton.nodes[path.nodes.back().value].next;
        placement = CleanupPlacement::kAfterTry;
      }
    }
    if (join && !forward_scope) return {};
    if (!guard || guard->value >= control_.skeleton.nodes.size()) return {};
    std::optional<ForwardScopeId> boundary;
    std::optional<ControlId> landing;
    std::size_t depth = 0;
    while (const auto* wrapper = std::get_if<RegionControl>(&control_.skeleton.nodes[guard->value].synthetic)) {
      const auto& regions = control_.skeleton.forward_regions;
      if (!regions || ++depth > regions->regions.size() || wrapper->scope.value >= regions->regions.size()) return {};
      const auto& scope = regions->regions[wrapper->scope.value];
      landing = control_.skeleton.nodes[guard->value].next;
      if (scope.wrapper != guard || !landing || landing->value >= control_.units.size() ||
          scope.body.value >= control_.skeleton.nodes.size()) return {};
      // Forward targets index the projected skeleton, not the original SSA graph.
      if (control_.skeleton.nodes[landing->value].block != scope.target) return {};
      boundary = wrapper->scope;
      guard = scope.body;
    }
    const auto& branch = control_.skeleton.nodes[guard->value];
    if (!branch.arms || !branch.next) return {};
    auto arms = *branch.arms;
    auto next = branch.next;
    if (boundary && !SplitCleanup(arms, next, *boundary)) return {};
    std::optional<Corridor> cleanup;
    for (const auto arm : {arms.taken, arms.fallthrough}) {
      if (!arm) continue;
      Corridor path;
      if (!Path(*arm, path, false, boundary ? landing : next, false, true, boundary) || path.transfer) return {};
      if (path.operations.empty()) continue;
      if (cleanup) return {};  // This proposal needs one unambiguous effect episode.
      cleanup.emplace(std::move(path));
    }
    if (!cleanup) return {};
    // A shared Hole guard can exit through a separate label on each arm.
    // Bind the precise wrapper exited by the rethrow arm. Tree ownership
    // still requires that wrapper to enclose the protected try.
    if (!forward_scope && placement == CleanupPlacement::kAfterTry &&
        !shared_rethrows_.empty() && shared_rethrows_[region.value] == rethrow &&
        shared_guards_[region.value]) {
      const auto found = guard_controls_.find(*shared_guards_[region.value]);
      if (found != guard_controls_.end())
        forward_scope = ForwardRethrowScope(control_, found->second, graph_.ops[rethrow.value].block);
    }
    // Keep the guard and the original join. Pairing the effect occurrences
    // grants no permission to execute this handler's cleanup unconditionally.
    return CompletionPlan::RetainedHandler{region, rethrow, guard, placement,
        std::move(cleanup->nodes), std::move(cleanup->operations), forward_scope};
  }
  void MarkCleanupDefinitions(std::span<const ControlId> path, std::size_t stamp,
      std::optional<std::size_t> preserve = {}) {
    for (const auto control : path) {
      if (const auto* phase = std::get_if<PhaseControlUnit>(&control_.units[control.value])) {
        auto& position = path_positions_[phase->block.value];
        if (position.stamp != preserve) position = {stamp, 0};
      }
    }
  }
  bool MatchesRetainedCleanup(const CompletionPlan::RetainedReturn& normal, const CompletionPlan::RetainedHandler& candidate,
      std::size_t handler_stamp) {
    const auto& handler = candidate.cleanup;
    if (normal.cleanup.empty() || normal.cleanup.size() != handler.size()) return false;
    paired_rethrows_.clear();
    if (!protected_arms_.empty()) {
      // Match protected intervals before pairing instructions. A caught
      // exception is an implicit producer specific to that handler.
      const auto regions = [&](const auto& nodes) -> std::span<const ProtectedInterval> {
        if (nodes.empty()) return {};
        const auto found = protected_arms_.find(nodes.front());
        if (found == protected_arms_.end()) return {};
        return found->second;
      };
      const auto first = regions(normal.path), second = regions(candidate.path);
      if (first.size() != second.size()) return false;
      for (std::size_t i = 0; i < first.size(); ++i) {
        if (first[i].begin != second[i].begin || first[i].counts != second[i].counts) return false;
        const auto& a = exceptions_.regions[first[i].region.value].binding;
        const auto& b = exceptions_.regions[second[i].region.value].binding;
        if (bool(a) != bool(b)) return false;
        if (a) peers_[b->value.value] = {stamp_, a->value};
        if (!shared_rethrows_.empty()) {
          const auto x = shared_rethrows_[first[i].region.value], y = shared_rethrows_[second[i].region.value];
          if (bool(x) != bool(y)) return false;
          if (x) {
            const auto u = Operand(*x, 0), v = Operand(*y, 0);
            if (!std::holds_alternative<ValueId>(u) || !std::holds_alternative<ValueId>(v)) return false;
            peers_[RetainedIdentity(std::get<ValueId>(v)).value] = {stamp_, RetainedIdentity(std::get<ValueId>(u))};
            paired_rethrows_[*x] = *y;
          }
        }
      }
    }
    MarkCleanupDefinitions(normal.path, stamp_, handler_stamp);
    // Different physical copies keep their own dispatch and input bindings.
    // Compare cleanup operations and producer uses without substituting a
    // canonical handler's current receiver, arguments or exception targets.
    for (std::size_t i = 0; i < normal.cleanup.size(); ++i) {
      if (!PairOperation(normal.cleanup[i], handler[i], CleanupComparison::kRetainedClose, handler_stamp)) return false;
    }
    return true;
  }
  void YieldReturns(CompletionPlan& plan) {
    bool needed = false;
for (std::uint32_t i = 0; i < graph_.ops.size() && !needed; ++i) {
      needed = NeedsYieldCleanup(graph_, evaluation_, {i});
    }
    if (!needed) return;
    struct Site { abc::CodeOffset pc; OpId operation; };
    std::vector<Site> sites;
    sites.resize(graph_.ops.size());
    for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& origin = graph_.origins[graph_.ops[i].origin.value];
      sites[i] = {origin.original.value_or(origin.pc), {i}};
    }
    std::sort(sites.begin(), sites.end(), [&](const auto& a, const auto& b) {
      return a.pc < b.pc;
    });
    const auto find = [&](abc::CodeOffset pc) {
      const auto at = std::lower_bound(sites.begin(), sites.end(), pc, [&](const auto& site, auto target) {
        return site.pc < target;
      });
      Require(at != sites.end() && at->pc == pc); return at->operation;
    };
    for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
      if (!NeedsYieldCleanup(graph_, evaluation_, {i})) continue;
      const auto& route = *std::get<ValueYield>(graph_.ops[i].operation).origin.Get().return_route;
      const auto branch = find(route.branch);
      const auto completion = route.completion ? std::optional{find(*route.completion)} : std::nullopt;
      Require(std::holds_alternative<ValueBranch>(graph_.ops[branch.value].operation) &&
          (!completion || std::holds_alternative<ValueReturn>(graph_.ops[completion->value].operation)));
      Append(plan.yield_returns, CompletionPlan::YieldReturn{{i}, branch, completion});
    }
  }
  // A checked copy/phi identity can be used for comparison even when
  // source placement requires a distinct mutable binding at the join.
  ValueId RetainedIdentity(ValueId value) const {
    if (!evaluation_.for_of) return value;
    const auto& proof = evaluation_.for_of->identity;
    Require(proof.revision == graph_.revision && proof.cfg_revision == graph_.cfg_revision &&
        value.value < proof.canonical.size());
    return proof.canonical[value.value];
  }
  bool SharedExit(std::uint32_t region) const {
    const auto& exit = shared_completions_[region];
    return exit.valid && !exit.uncaught && !exit.handler && !exit.loop;
  }
  void PrepareSharedScopes() {
    shared_completions_.resize(control_.regions.size());
    shared_visits_.resize(control_.skeleton.nodes.size());
    shared_loops_.resize(control_.skeleton.loops.size());
    loop_depths_.resize(control_.skeleton.loops.size());
    std::vector<LoopId> path;
    for (std::uint32_t l = 0; l < loop_depths_.size(); ++l) {
      std::optional<LoopId> cursor{LoopId{l}};
      while (cursor) {
        Require(cursor->value < loop_depths_.size());
        if (loop_depths_[cursor->value]) break;
        Require(path.size() < loop_depths_.size());
        Append(path, *cursor);
        cursor = control_.skeleton.loops[cursor->value].parent;
      }
      auto depth = cursor ? loop_depths_[cursor->value] : 0;
      while (!path.empty()) {
        loop_depths_[path.back().value] = ++depth;
        path.pop_back();
      }
    }
  }
  void SharedGuards() {
    if (!evaluation_.holes || evaluation_.holes->comparisons.empty() ||
        evaluation_.holes->rethrows.empty()) return;
    shared_guards_.resize(exceptions_.regions.size());
    struct Incoming {
      bool hole = false, invalid = false;
      std::optional<ValueId> caught;
    };
    std::vector<Incoming> inputs;
    std::vector<std::optional<TryId>> catches;
    std::vector<std::optional<OpId>> guards;
    std::vector<std::uint8_t> multiple, rethrows;
    std::vector<std::uint8_t> candidates;
    inputs.resize(graph_.values.size());
    catches.resize(graph_.values.size());
    guards.resize(graph_.ops.size());
    multiple.resize(graph_.ops.size());
    rethrows.resize(graph_.ops.size());
    candidates.resize(exceptions_.regions.size());
    for (std::uint32_t r = 0; r < exceptions_.regions.size(); ++r) {
      if (const auto binding = exceptions_.regions[r].binding)
        catches[binding->value.value] = TryId{r};
    }
    for (const auto& use : graph_.uses) {
      const auto* target = std::get_if<ValueId>(&use.owner);
      if (!target || use.life != ValueLife::kLive) continue;
      auto& input = inputs[target->value];
      const auto* raw = std::get_if<ValueId>(&use.operand);
      const auto* value =
          raw ? std::get_if<ValueId>(&*canonical_[raw->value]) : nullptr;
      if (!value) {
        input.invalid = true;
        continue;
      }
      if (graph_.values[value->value].domain == ValueKinds::Hole())
        input.hole = true;
      else if (catches[value->value] &&
               (!input.caught || input.caught == *value))
        input.caught = *value;
      else
        input.invalid = true;
    }
    for (std::uint32_t o = 0; o < graph_.ops.size(); ++o) {
      const auto& op = graph_.ops[o];
      if (!std::holds_alternative<ValueBranch>(op.operation)) continue;
      const auto condition = Operand({o}, 0);
      const auto* value = std::get_if<ValueId>(&condition);
      const auto* result =
          value ? std::get_if<OpResult>(&graph_.values[value->value].origin)
                : nullptr;
      if (!result) continue;
      if (guards[result->op.value]) multiple[result->op.value] = 1;
      guards[result->op.value] = OpId{o};
    }
    for (const auto& rethrow : evaluation_.holes->rethrows)
      rethrows[rethrow.comparison.value] = 1;
    std::vector<HoleRethrow> by_comparison;
    if (evaluation_.for_of) {
      const auto& throws = evaluation_.holes->rethrows;
      by_comparison.assign(throws.begin(), throws.end());
      std::ranges::sort(by_comparison, {}, &HoleRethrow::comparison);
    }
    for (const auto& comparison : evaluation_.holes->comparisons) {
      const auto o = comparison.operation.value;
      const auto payload = RetainedIdentity(comparison.payload);
      const auto& input = inputs[payload.value];
      const auto* phi = std::get_if<PhiDefinition>(
          &graph_.values[payload.value].origin);
      if (!phi || !input.hole || !input.caught || input.invalid || !guards[o] ||
          multiple[o] || !rethrows[o])
        continue;
      const auto region = *catches[input.caught->value];
      if (!control_.regions[region.value]) continue;
      const bool implicit = control_.regions[region.value]->exit == phi->block;
      if (!implicit && (!evaluation_.for_of || !control_.skeleton.forward_regions)) continue;
      // Multiple tests are still printable, but do not choose a finalizer
      // boundary arbitrarily.
      if (candidates[region.value]) {
        shared_guards_[region.value].reset();
        if (!forward_joins_.empty()) forward_joins_[region.value].reset();
        continue;
      }
      candidates[region.value] = 1;
      if (implicit) shared_guards_[region.value] = guards[o];
      else {
        if (forward_joins_.empty()) forward_joins_.resize(control_.regions.size());
        forward_joins_[region.value] = phi->block;
      }
      if (!by_comparison.empty()) {
        const auto matches = std::ranges::equal_range(by_comparison, comparison.operation, {},
            &HoleRethrow::comparison);
        if (matches.size() != 1) continue;
        if (shared_rethrows_.empty()) shared_rethrows_.resize(exceptions_.regions.size());
        shared_rethrows_[region.value] = matches.front().operation;
        rethrow_guards_.emplace(*guards[o], matches.front().operation);
      }
    }
  }
  void Merge(SharedCompletion& result, const SharedCompletion& other) {
    result.valid &= other.valid;
    if (result.handler && other.handler && result.handler != other.handler) result.valid = false;
    if (other.handler) result.handler = other.handler;
    result.uncaught |= other.uncaught;
    if (result.uncaught && result.handler) result.valid = false;
    // After internal loops are discharged, valid transfers from this lexical
    // scope target its active ancestor-loop chain (checked by common control).
    // Retaining its outermost target represents all required enclosing loops
    // without copying a destination set through every nested try.
    if (other.loop && (!result.loop || loop_depths_[other.loop->value] < loop_depths_[result.loop->value]))
      result.loop = other.loop;
  }
  SharedCompletion SharedScope(TryId region, ControlId entry, bool handler) {
    struct Task {
      ControlId entry;
      std::optional<ControlId> stop;
    };
    std::vector<Task> pending;
    Append(pending, Task{entry, {}});
    const auto binding = exceptions_.regions[region.value].binding;
    if (!binding) return {false};
    SharedCompletion result;
    const auto consume = [&](SharedCompletion completion) {
      // A nested rethrow may enter this region's catch. That catch is
      // summarized separately, not mistaken for an escaping completion.
      if (!handler && completion.handler == binding->block) completion.handler.reset();
      if (completion.loop && shared_loops_[completion.loop->value] == entry) completion.loop.reset();
      Merge(result, completion);
    };
    while (!pending.empty()) {
      const auto task = pending.back();
      pending.pop_back();
      if (task.stop == task.entry) continue;
      const auto id = task.entry;
      if (id.value >= control_.skeleton.nodes.size() || shared_visits_[id.value])
        return {false};
      shared_visits_[id.value] = 1;
      const auto& node = control_.skeleton.nodes[id.value];
      if (const auto* wrapper = std::get_if<LoopControl>(&node.synthetic)) {
        const auto& loop = control_.skeleton.loops[wrapper->loop.value];
        // The common loop forest has already bound transfers. Only loops
        // entered by this exact protected/handler scope are internal exits;
        // a jump to an enclosing loop still prevents shared-finally folding.
        shared_loops_[wrapper->loop.value] = entry;
        if (node.next) Append(pending, Task{*node.next, task.stop});
        Append(pending, Task{loop.body, {}});
        continue;
      }
      if (const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic)) {
        consume({true, false, {}, transfer->loop});
        continue;
      }
      if (id.value >= control_.units.size()) return {false};
      if (const auto* exit =
              std::get_if<TryExitUnit>(&control_.units[id.value])) {
        if (exit->region != region) return {false};
        if (node.next) {
          const auto& route = control_.skeleton.nodes[node.next->value];
          if (!std::holds_alternative<LoopTransfer>(route.synthetic)) return {false};
          Append(pending, Task{*node.next, task.stop});
        }
        continue;
      }
      if (const auto* nested = std::get_if<TryControlUnit>(&control_.units[id.value])) {
        Require(regions_[nested->region.value].ready);
        consume(shared_completions_[nested->region.value]);
        if (!result.valid) return result;
        if (node.next) Append(pending, Task{*node.next, task.stop});
        else if (control_.regions[nested->region.value]->exit && !task.stop) return {false};
        continue;
      }
      const auto* phase =
          std::get_if<PhaseControlUnit>(&control_.units[id.value]);
      if (!phase) return {false};
      const auto& block = graph_.blocks[phase->block.value];
      bool caught_throw = false;
      for (std::uint32_t o = 0; o < block.op_count; ++o) {
        const auto index = block.first_op.value + o;
        const auto& op = graph_.ops[index];
        // A yield's native RETURN is not a normal/throw edge in this graph.
        // Until its raw RETURN cleanup is recovered, moving following cleanup
        // into finally would add effects on a route that originally bypassed it.
        if (std::holds_alternative<ValueReturn>(op.operation) ||
            std::holds_alternative<ValueYield>(op.operation)) return {false};
        if (exits_[index]) {
          const auto& exit = graph_.exceptional_exits[*exits_[index]];
          consume({true, !exit.handler, exit.handler ? std::optional{exit.handler->entry} : std::nullopt});
        }
        caught_throw |= ValueThrowPayload(op.operation);
      }
      if (node.next) Append(pending, Task{*node.next, task.stop});
      if (node.arms) {
        const auto join = node.next ? node.next : task.stop;
        if (node.arms->taken) Append(pending, Task{*node.arms->taken, join});
        if (node.arms->fallthrough)
          Append(pending, Task{*node.arms->fallthrough, join});
      }
      if (!node.next && !node.arms && !task.stop && !caught_throw) return {false};
    }
    return result;
  }
  template <class T> void Append(std::vector<T>& values, T value) {
    if (values.size() == values.capacity()) {
      if (values.size() > (std::numeric_limits<std::size_t>::max() - 1) / 2)
        throw CompletionError::kResourceLimit;
      const auto capacity = values.empty() ? 1 : values.size() * 2;
      values.reserve(capacity);
    }
    values.push_back(std::move(value));
  }
  ValueOperand Operand(OpId op, std::uint32_t index) const {
    const auto& operation = graph_.ops[op.value];
    Require(index < operation.use_count && operation.first_use.value + index < graph_.uses.size());
    const auto& operand = graph_.uses[operation.first_use.value + index].operand;
    if (const auto* value = std::get_if<ValueId>(&operand)) {
      Require(value->value < canonical_.size() && canonical_[value->value].has_value());
      return *canonical_[value->value];
    }
    return operand;
  }
  void CanonicalCopies() {
    // Unlike expression inlining, identity comparison may follow a catch
    // snapshot copy. This does not remove its source binding or move its read.
    // Memoization avoids a copy-chain walk for every operand/region.
    canonical_.resize(graph_.values.size());
    std::vector<std::uint8_t> active;
    std::vector<ValueId> pending;
    active.resize(graph_.values.size());
    for (std::uint32_t v = 0; v < graph_.values.size(); ++v) {
      if (canonical_[v]) continue;
      ValueOperand current = ValueId{v};
      while (const auto* value = std::get_if<ValueId>(&current)) {
        const auto id = *value; Require(id.value < canonical_.size());
        if (canonical_[id.value]) { current = *canonical_[id.value]; break; }
        Require(!active[id.value]);
        const auto* definition = std::get_if<OpResult>(&graph_.values[id.value].origin);
        if (!definition || !std::holds_alternative<ValueCopy>(graph_.ops[definition->op.value].operation)) {
          canonical_[id.value] = current; break;
        }
        const auto& op = graph_.ops[definition->op.value];
        Require(op.use_count == 1 && op.normal == LanguageEffect::kNone &&
            op.before_throw == LanguageEffect::kNone && op.exceptional == ExceptionalCompletion::kImpossible);
        active[id.value] = 1;
        Append(pending, id);
        current = graph_.uses[op.first_use.value].operand;
      }
      // Reuse scratch up to the longest unresolved chain, not the value count.
      for (auto id : pending) canonical_[id.value] = current;
      pending.clear();
    }
  }
  bool Body(TryId region, ControlId entry) {
    // Shared RegionPlan arms stop at their enclosing continuation. A missing
    // node.next at that boundary is a checked join, not an abrupt body exit.
    // Follow the same stop convention as VerifyControlSkeleton; never invent
    // a successor from instruction adjacency or cleanup PC proximity.
    struct Task { ControlId entry; std::optional<ControlId> stop; };
    std::vector<Task> pending;
    Append(pending, Task{entry, {}});
    while (!pending.empty()) {
      const auto task = pending.back(); pending.pop_back();
      const auto id = task.entry;
      Require(id.value < control_.skeleton.nodes.size());
      if (visited_[id.value] == stamp_) continue;
      visited_[id.value] = stamp_;
      const auto& node = control_.skeleton.nodes[id.value];
      if (const auto* wrapper = std::get_if<LoopControl>(&node.synthetic)) {
        const auto& loop = control_.skeleton.loops[wrapper->loop.value];
        body_loops_[wrapper->loop.value] = stamp_;
        // This loop is wholly in the protected body. Its transfers are already
        // checked against the common loop forest; completion only asks whether
        // their destination stays inside this try, not how to rediscover loops.
        if (node.next) Append(pending, Task{*node.next, task.stop});
        Append(pending, Task{loop.body, {}});
        continue;
      }
      if (const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic)) {
        if (body_loops_[transfer->loop.value] != stamp_) return false;
        continue;
      }
      if (id.value >= control_.units.size()) return false;
      if (const auto* port = std::get_if<TryExitUnit>(&control_.units[id.value])) {
        if (port->region != region || node.next) return false;
        continue;
      }
      if (const auto* nested = std::get_if<TryControlUnit>(&control_.units[id.value])) {
        const auto& summary = regions_[nested->region.value];
        Require(summary.ready);
        if (!summary.body || !summary.handler) return false;
        if (node.next) Append(pending, Task{*node.next, task.stop});
        else if (control_.regions[nested->region.value]->exit && !task.stop) return false;
        continue;
      }
      const auto* phase = std::get_if<PhaseControlUnit>(&control_.units[id.value]);
      if (!phase) return false;
      const auto& block = graph_.blocks[phase->block.value];
      bool throwing = false;
      for (std::uint32_t o = 0; o < block.op_count; ++o) {
        const auto& op = graph_.ops[block.first_op.value + o];
        if (std::holds_alternative<ValueReturn>(op.operation) || std::holds_alternative<ValueYield>(op.operation)) return false;
        throwing |= ValueThrowPayload(op.operation);
      }
      if (node.next) Append(pending, Task{*node.next, task.stop});
      if (node.arms) {
        const auto join = node.next ? node.next : task.stop;
        if (node.arms->taken) Append(pending, Task{*node.arms->taken, join});
        if (node.arms->fallthrough) Append(pending, Task{*node.arms->fallthrough, join});
      }
      if (!node.next && !node.arms && !throwing && !task.stop) return false;
    }
    return true;
  }
  bool Path(ControlId entry, Corridor& path, bool handler, std::optional<ControlId> stop = {},
      bool shared_entry = false, bool retained = false, std::optional<ForwardScopeId> boundary = {}) {
    // The checked skeleton owns joins. Compare the two arms separately
    // in preorder, so a matching operation list cannot move effects across
    // a predicate. An arm can end at the enclosing corridor's implicit join.
    struct Branch {
      std::optional<ControlId> join, other;
      std::variant<OpId, std::size_t> owner;
      std::size_t begin;
      bool taken = true;
      std::optional<CatchScope> parent;
      std::optional<ForwardScopeId> implicit_exit;
    };
    std::vector<Branch> branches;
    std::optional<CatchScope> protection;
    std::optional<std::pair<WorkBlockId, OpId>> implicit_join;
    std::optional<OpId> deferred_return;
    std::optional<WorkBlockId> terminal_exit;
    std::vector<ProtectedInterval>* intervals = nullptr;
    const auto& skeleton = control_.skeleton;
    const auto& forward = skeleton.forward_regions;
    struct Label {
      ForwardScopeId id;
      std::size_t depth;
      std::optional<ControlId> next;
    };
    std::vector<Label> labels;
    std::set<std::uint32_t> active;
    bool label_entry = false;
    auto cursor = std::optional{entry};
    while (cursor || !branches.empty() || !labels.empty()) {
      if (!cursor && !labels.empty() && labels.back().depth == branches.size()) {
        cursor = labels.back().next;
        active.erase(labels.back().id.value);
        labels.pop_back();
        continue;
      }
      if (!cursor) {
        auto& branch = branches.back();
        const auto* predicate = std::get_if<OpId>(&branch.owner);
        auto& counts = predicate ? arms_[*predicate] : (*intervals)[std::get<std::size_t>(branch.owner)].counts;
        if (branch.taken) {
          counts.first = path.operations.size() - branch.begin;
          branch.begin = path.operations.size();
          if (!predicate) protection->part = CatchPart::kHandler;
          cursor = branch.other;
          branch.taken = false;
        } else {
          counts.second = path.operations.size() - branch.begin;
          cursor = branch.join;
          if (!predicate) {
            protection = branch.parent;
            const auto region = (*intervals)[std::get<std::size_t>(branch.owner)].region;
            if (branches.size() == 1) terminal_exit = control_.regions[region.value]->exit;
          }
          branches.pop_back();
        }
        continue;
      }
      const auto id = *cursor;
      if (id == stop) return branches.empty();
      terminal_exit.reset();
      if (id.value < control_.skeleton.nodes.size() &&
          std::holds_alternative<LoopTransfer>(control_.skeleton.nodes[id.value].synthetic)) {
        path.transfer = id;
        return true;
      }
      if (retained && forward && id.value < skeleton.nodes.size()) {
        const auto& label = skeleton.nodes[id.value];
        if (const auto* wrapper = std::get_if<RegionControl>(&label.synthetic)) {
          if (handler && !path.handler_boundary && !path.nodes.empty() && labels.empty() && branches.empty())
            path.handler_boundary = id;
          if (wrapper->scope.value >= forward->regions.size() || labels.size() >= forward->regions.size()) return false;
          const auto& scope = forward->regions[wrapper->scope.value];
          if (scope.wrapper != id || (scope.target && (!label.next ||
              skeleton.nodes[label.next->value].block != scope.target))) return false;
          if (!active.insert(wrapper->scope.value).second) return false;
          labels.push_back({wrapper->scope, branches.size(), label.next});
          cursor = scope.body;
          label_entry = true;
          continue;
        }
      }
      if (id.value >= control_.units.size()) return false;
      const auto* phase = std::get_if<PhaseControlUnit>(&control_.units[id.value]);
      const auto& node = control_.skeleton.nodes[id.value];
      const auto* enclosing = protection ? &*control_.regions[protection->region.value] : nullptr;
      const bool root = std::exchange(label_entry, false) || (handler && path.nodes.empty()) ||
          (enclosing && (enclosing->body == id || enclosing->handler == id));
      if ((!shared_entry || !path.nodes.empty()) && incoming_[id.value] != (root ? 0U : 1U)) return false;
      if (retained) {
        // Keep inner protection and its handler as a single statement.
        // A transfer outside their shared normal exit needs a separate proof.
        if (const auto* nested = std::get_if<TryControlUnit>(&control_.units[id.value])) {
          if (nested->region.value >= control_.regions.size()) return false;
          const auto& region = control_.regions[nested->region.value];
          if (!region || region->wrapper != id || node.arms || (!region->exit && labels.empty()) ||
              !std::holds_alternative<std::monostate>(node.synthetic)) return false;
          Append(path.nodes, id);
          // Index by corridor entry. The same nested region can appear in
          // different candidate walks at different operation offsets.
          if (!intervals) {
            intervals = &protected_arms_[entry];
            intervals->clear();
          }
          branches.push_back({node.next, region->handler, intervals->size(), path.operations.size(), true, protection});
          intervals->push_back({nested->region, path.operations.size(), {}});
          protection = CatchScope{nested->region, CatchPart::kProtected};
          cursor = region->body;
          continue;
        }
        if (const auto* port = std::get_if<TryExitUnit>(&control_.units[id.value]); port && protection) {
          if (port->region != protection->region || port->part != protection->part || node.arms) return false;
          if (node.next) {
            const auto* transfer = std::get_if<RegionTransfer>(&skeleton.nodes[node.next->value].synthetic);
            if (!forward || !transfer || transfer->scope.value >= forward->regions.size()) return false;
            const auto& scope = forward->regions[transfer->scope.value];
            if (scope.target) {
              if (!active.contains(transfer->scope.value)) return false;
              const auto landing = skeleton.nodes[scope.wrapper.value].next;
              if (!landing || landing->value >= control_.units.size()) return false;
              const auto* target = std::get_if<PhaseControlUnit>(&control_.units[landing->value]);
              if (!target || target->block != port->target) return false;
            } else if (port->target != enclosing->exit) return false;
          } else if (port->target != enclosing->exit) return false;
          cursor.reset();
          continue;
        }
      }
      // A routed try exit carries no value/effect operation. Follow only its
      // checked direct loop-transfer successor, retaining both control IDs.
      if (std::holds_alternative<TryExitUnit>(control_.units[id.value]) && node.next &&
          incoming_[id.value] == 1 && !node.arms &&
          std::holds_alternative<LoopTransfer>(control_.skeleton.nodes[node.next->value].synthetic)) {
        Append(path.nodes, id); path.transfer = *node.next; return true;
      }
      if (node.arms && !retained) return false;
      if (!phase || !std::holds_alternative<std::monostate>(node.synthetic)) return false;
      if (path.nodes.size() >= control_.units.size()) return false;
      Append(path.nodes, id);
      if (!handler) path_positions_[phase->block.value] = {stamp_, path.nodes.size()};
      const auto& block = graph_.blocks[phase->block.value];
      for (std::uint32_t o = 0; o < block.op_count; ++o) {
        const OpId op{block.first_op.value + o};
        const auto kind = evaluation_.operations[op.value].kind;
        if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
            kind == EvaluationKind::kRemoved || std::holds_alternative<ValueJump>(graph_.ops[op.value].operation)) continue;
        // Materialized literal copies are real cleanup roots (e.g. the value
        // for `return undefined`). Keep them paired, not orphaned before the
        // finalizer. SSA/catch snapshots retain their existing separate route.
        if (std::holds_alternative<ValueCopy>(graph_.ops[op.value].operation) &&
            std::holds_alternative<ValueId>(Operand(op, 0))) continue;
        // Keep the successful return separate from the cleanup comparison.
        // The tree must prove it is the sole statement in the non-throw arm.
        if (retained && evaluation_.holes && std::holds_alternative<ValueHole>(graph_.ops[op.value].operation))
          continue;
        if (path.return_guard && std::holds_alternative<ValueReturn>(graph_.ops[op.value].operation)) {
          if (deferred_return) return false;
          deferred_return = op;
          continue;
        }
        Append(path.operations, op);
      }
      if (node.arms) {
        // A later dispatch can end the whole-handler walk. Keep the outer
        // conditional just as for a labelled region. RetainedHandler still
        // checks both arms and pairs the single effect interval independently.
        if (retained && handler && !path.handler_boundary && branches.empty() && labels.empty())
          path.handler_boundary = id;
        if (path.operations.empty()) return false;
        const auto predicate = path.operations.back();
        if (!std::holds_alternative<ValueBranch>(graph_.ops[predicate.value].operation)) return false;
        if (!node.next && branches.empty()) {
          if (!stop) {
            if (!rethrow_guards_.contains(predicate)) return false;
            path.return_guard = predicate;
          } else if (rethrow_guards_.contains(predicate)) {
            implicit_join = {phase->block, rethrow_guards_.at(predicate)};
          }
        }
        arms_[predicate] = {};
        auto arms = *node.arms;
        auto next = node.next;
        // A tail branch inherits its enclosing join until a nearer join
        // or protection boundary intervenes.
        auto exit = branches.empty() ? boundary : branches.back().implicit_exit;
        if (!labels.empty() && labels.back().depth == branches.size()) exit = labels.back().id;
        const auto rethrow = rethrow_guards_.find(predicate);
        if (rethrow != rethrow_guards_.end() && forward && branches.empty()) {
          const auto resolve = [&](std::optional<ControlId>& arm, std::optional<ControlId>& other) {
            if (!arm) return false;
            const auto* transfer = std::get_if<RegionTransfer>(&skeleton.nodes[arm->value].synthetic);
            if (!transfer || transfer->scope.value >= forward->regions.size()) return false;
            const auto& scope = forward->regions[transfer->scope.value];
            const auto landing = skeleton.nodes[scope.wrapper.value].next;
            if (!landing || landing->value >= control_.units.size()) return false;
            if (!labels.empty() && transfer->scope == labels.back().id && next && !other) {
              other = next;
              next.reset();
              path.return_guard = predicate;
              labels.back().next.reset();
            } else if (!stop || next || other) return false;
            arm = landing;
            return true;
          };
          if (!resolve(arms.taken, arms.fallthrough)) resolve(arms.fallthrough, arms.taken);
        } else if (exit) SplitCleanup(arms, next, *exit);
        branches.push_back({next, arms.fallthrough, predicate, path.operations.size(), true, {}, next ? std::nullopt : exit});
        cursor = arms.taken;
      } else cursor = node.next;
    }
    if (path.return_guard) {
      if (!deferred_return || path.operations.back() != rethrow_guards_.at(*path.return_guard)) return false;
      Append(path.operations, *deferred_return);
    }
    if (!stop) return true;
    if (path.nodes.empty() || stop->value >= control_.units.size()) return false;
    const auto* from = std::get_if<PhaseControlUnit>(&control_.units[path.nodes.back().value]);
    const auto* to = std::get_if<PhaseControlUnit>(&control_.units[stop->value]);
    // Both arms returned through the checked try ports. The last visited
    // instruction may be a throw in the handler and has no normal edge.
    if (terminal_exit) return to && *terminal_exit == to->block;
    if (!from || !to) return false;
    if (implicit_join && !path.operations.empty() && path.operations.back() == implicit_join->second) {
      // The throwing arm cannot reach the join. Check the normal edge
      // directly on the predicate, even when the last visited arm throws.
      const auto& guard = graph_.blocks[implicit_join->first.value];
      for (std::uint32_t i = 0; i < guard.edge_count; ++i) {
        const auto& edge = graph_.edges[guard.first_edge.value + i];
        if (edge.kind != FlowEdgeKind::kException && edge.target == to->block) return true;
      }
    }
    const auto& source = graph_.blocks[from->block.value];
    // A structured arm can omit its checked normal join from node.next.
    // Its original normal edge still names that exact landing.
    bool joined = false;
    for (std::uint32_t i = 0; i < source.edge_count; ++i) {
      const auto& edge = graph_.edges[source.first_edge.value + i];
      if (edge.kind == FlowEdgeKind::kException) continue;
      if (edge.target != to->block) return false;
      joined = true;
    }
    return joined;
  }
  std::optional<WorkBlockId> DefinitionBlock(const ValueOperand& operand) const {
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value) return {};
    const auto& definition = graph_.values[value->value].origin;
    if (const auto* result = std::get_if<OpResult>(&definition)) return result->commit;
    if (const auto* phi = std::get_if<PhiDefinition>(&definition)) return phi->block;
    if (const auto* caught = std::get_if<CatchDefinition>(&definition)) return caught->block;
    return {};
  }
  bool Available(const ValueOperand& operand, WorkBlockId first) {
    if (const auto* value = std::get_if<ValueId>(&operand)) {
      const auto& definition = graph_.values[value->value].origin;
      if (std::holds_alternative<CatchDefinition>(definition)) return false;
      if (const auto* result = std::get_if<OpResult>(&definition); result && !result->commit) return false;
    }
    const auto block = DefinitionBlock(operand);
    if (!block) return true;
    const auto position = path_positions_[block->value];
    return position.stamp != stamp_ || position.index <= path_positions_[first.value].index;
  }
  bool Pair(OpId a, OpId b, TryId region, bool completion = false) {
    if (exits_[a.value].has_value() != exits_[b.value].has_value()) return false;
    if (exits_[a.value]) {
      const auto& x = graph_.exceptional_exits[*exits_[a.value]];
      const auto& y = graph_.exceptional_exits[*exits_[b.value]];
      if (x.handler != y.handler || x.before_throw != y.before_throw ||
          (x.handler && exceptions_.regions[region.value].binding &&
           x.handler->entry == exceptions_.regions[region.value].binding->block)) return false;
    }
    return PairOperation(a, b, completion ? CleanupComparison::kTerminal : CleanupComparison::kOrdinary);
  }
  bool SameCellRead(OpId a, OpId b) const {
    if (!evaluation_.cells) return false;
    const auto& cells = evaluation_.cells->cells;
    const auto left = cells.operations[a.value], right = cells.operations[b.value];
    // Both reads stay in their original environments. Compare resolved
    // storage (allocation and slot or incoming binding), never load values.
    return left && right && *left == *right;
  }
  enum class CleanupComparison : std::uint8_t { kOrdinary, kTerminal, kRetainedClose };
  bool RetainedInput(const ValueOperand& input) const {
    if (const auto* value = std::get_if<ValueId>(&input)) return graph_.values[value->value].domain.IsLanguage();
    return true;
  }
  bool SameModuleRead(OpId a, OpId b) const {
    // Module evaluation is ordered by read ID. Match the resolved binding,
    // not just the encoded slots. Both physical reads remain in the tree.
    const auto& modules = evaluation_.modules;
    const auto find = [&](OpId id) {
      return std::ranges::lower_bound(modules, id, {}, [](const auto& entry) { return entry.pair.read; });
    };
    const auto left = find(a), right = find(b);
    return left != modules.end() && right != modules.end() && left->pair.read == a &&
        right->pair.read == b && left->target == right->target;
  }
  // Module reads and their TDZ guards are distinct effects. A guard is
  // eligible only when its own verified read is paired in this corridor.
  bool PairedModuleGuards(OpId a, OpId b) const {
    const auto& modules = evaluation_.modules;
    const auto read = [&](OpId guard) -> std::optional<OpId> {
      const auto it = std::ranges::lower_bound(modules, guard, {}, [](const auto& item) { return item.pair.read; });
      if (it == modules.begin()) return {};
      const auto& pair = std::prev(it)->pair;
      if (pair.guard != guard || pair.approximate) return {};
      return pair.read;
    };
    const auto first = read(a), second = read(b);
    if (!first || !second || !SameModuleRead(*first, *second)) return false;
    const auto left = graph_.ops[first->value].result, right = graph_.ops[second->value].result;
    return left && right && peers_[right->value].stamp == stamp_ && peers_[right->value].value == *left;
  }
  // A conditional expression inside duplicated cleanup can merge before
  // its consumer. Pair each arrival by its already matched producer and
  // branch direction. SSA input order and physical block numbers may differ.
  bool PairCleanupMerge(ValueId a, ValueId b, std::size_t handler_stamp) {
    const auto* left = std::get_if<PhiDefinition>(&graph_.values[a.value].origin);
    const auto* right = std::get_if<PhiDefinition>(&graph_.values[b.value].origin);
    if (!left || !right || path_positions_[left->block.value].stamp != stamp_ ||
        path_positions_[right->block.value].stamp != handler_stamp) return false;
    if (!merge_inputs_) {
      merge_inputs_.emplace();
      for (const auto& use : graph_.uses) {
        if (use.life != ValueLife::kLive) continue;
        if (const auto* id = std::get_if<ValueId>(&use.owner))
          (*merge_inputs_)[*id].push_back(&use);
      }
    }
    using Key = std::pair<ValueId, FlowEdgeKind>;
    const auto arrivals = [&](ValueId phi, WorkBlockId join, bool handler,
                              std::set<Key>& keys) {
      const auto found = merge_inputs_->find(phi);
      if (found == merge_inputs_->end()) return false;
      for (const auto* input : found->second) {
        const auto* raw = std::get_if<ValueId>(&input->operand);
        const auto* edge = input->incoming ? std::get_if<EdgeId>(&*input->incoming) : nullptr;
        if (!raw || !edge) return false;
        const auto& arrival = graph_.edges[edge->value];
        if (arrival.target != join || arrival.kind == FlowEdgeKind::kException) return false;
        const auto value = RetainedIdentity(*raw);
        const auto* producer = std::get_if<OpResult>(&graph_.values[value.value].origin);
        if (!producer || !producer->commit) return false;
        const auto& peer = peers_[value.value];
        if (handler && peer.stamp != stamp_) return false;
        // Require a straight normal path up to the incoming edge. A
        // different branch or a loop cannot silently select another value.
        auto block = *producer->commit;
        while (block != arrival.source) {
          const auto& row = graph_.blocks[block.value];
          const WorkEdge* next = nullptr;
          for (unsigned i = 0; i < row.edge_count; ++i) {
            const auto& step = graph_.edges[row.first_edge.value + i];
            if (step.kind == FlowEdgeKind::kException) continue;
            if (next) return false;
            next = &step;
          }
          if (!next || next->target <= block || next->target == join) return false;
          block = next->target;
        }
        if (!keys.emplace(handler ? peer.value : value, arrival.kind).second) return false;
      }
      return keys.size() >= 2;
    };
    std::set<Key> normal, handler;
    if (!arrivals(a, left->block, false, normal) ||
        !arrivals(b, right->block, true, handler) || normal != handler) return false;
    peers_[b.value] = {stamp_, a};
    return true;
  }
  bool PairOperation(OpId a, OpId b, CleanupComparison comparison, std::size_t handler_stamp = 0) {
    const auto& left = graph_.ops[a.value]; const auto& right = graph_.ops[b.value];
    const bool retained = comparison == CleanupComparison::kRetainedClose;
    const bool branch = retained && std::holds_alternative<ValueBranch>(left.operation) &&
        arms_.contains(a) && arms_.contains(b) && arms_.at(a) == arms_.at(b);
    const bool direct = comparison == CleanupComparison::kTerminal ?
        (std::holds_alternative<ValueReturn>(left.operation) ||
        ValueThrowPayload(left.operation)) : CleanupOperation(left.operation);
    const bool cell = retained && std::holds_alternative<ValueLexicalLoad>(left.operation) &&
        std::holds_alternative<ValueLexicalLoad>(right.operation) && SameCellRead(a, b);
    const bool guard = retained && std::holds_alternative<ValueGuard>(left.operation) &&
        ((evaluation_.cells && IsInitializedCellGuard(graph_, *evaluation_.cells, a) &&
          IsInitializedCellGuard(graph_, *evaluation_.cells, b)) || PairedModuleGuards(a, b));
    const bool module = retained && std::holds_alternative<ValueModuleRead>(left.operation) &&
        SameModuleRead(a, b);
    const auto direct_rethrow = [&] {
      if (!retained || !ValueThrowPayload(left.operation) || !ValueThrowPayload(right.operation)) return false;
      const auto first = Operand(a, 0), second = Operand(b, 0);
      if (!std::holds_alternative<ValueId>(first) || !std::holds_alternative<ValueId>(second)) return false;
      const auto caught = RetainedIdentity(std::get<ValueId>(second));
      return std::holds_alternative<CatchDefinition>(graph_.values[caught.value].origin) &&
          peers_[caught.value].stamp == stamp_ && peers_[caught.value].value == RetainedIdentity(std::get<ValueId>(first));
    };
    const bool marker = retained && evaluation_.holes &&
        ValueThrowPayload(left.operation) && paired_rethrows_.contains(a) && paired_rethrows_.at(a) == b;
    if ((!marker && !direct_rethrow() && !direct && !cell && !guard && !module && !branch) ||
        (!cell && !SameCleanupOperation(left.operation, right.operation)) ||
        left.normal != right.normal || left.before_throw != right.before_throw ||
        left.exceptional != right.exceptional || left.exception_cause != right.exception_cause ||
        left.use_count != right.use_count || left.result.has_value() != right.result.has_value() ||
        exits_[a.value].has_value() != exits_[b.value].has_value()) return false;
    for (std::uint32_t u = 0; u < left.use_count; ++u) {
      const auto& x = graph_.uses[left.first_use.value + u];
      const auto& y = graph_.uses[right.first_use.value + u];
      if (x.role != y.role || x.purpose != y.purpose) return false;
      auto first = Operand(a, u);
      auto second = Operand(b, u);
      if (retained) {
        if (auto* id = std::get_if<ValueId>(&first)) *id = RetainedIdentity(*id);
        if (auto* id = std::get_if<ValueId>(&second)) *id = RetainedIdentity(*id);
      }
      const auto* value = std::get_if<ValueId>(&second);
      const bool paired_producer = value && peers_[value->value].stamp == stamp_;
      if (paired_producer) second = peers_[value->value].value;
      if (Same(first, second)) continue;
      if (retained && evaluation_.holes && std::holds_alternative<ValueId>(first) && std::holds_alternative<ValueId>(second) &&
          graph_.values[std::get<ValueId>(first).value].domain == ValueKinds::Hole() &&
          graph_.values[std::get<ValueId>(second).value].domain == ValueKinds::Hole()) continue;
      if (retained && !paired_producer && value && std::holds_alternative<ValueId>(first) &&
          PairCleanupMerge(std::get<ValueId>(first), *value, handler_stamp)) continue;
      if (!retained || paired_producer || !RetainedInput(first) || !RetainedInput(second)) return false;
      const auto definition = DefinitionBlock(first), handler_definition = DefinitionBlock(second);
      const auto definition_stamp = definition ? path_positions_[definition->value].stamp : 0;
      if (definition_stamp == stamp_ || definition_stamp == handler_stamp ||
          (handler_definition && path_positions_[handler_definition->value].stamp == handler_stamp)) return false;
      // Distinct live-ins stay attached to their own source occurrence. The
      // verifier still checks the actual use and binding for those operands.

    }
    if (left.result) peers_[right.result->value] = {stamp_, *left.result};
    return true;
  }
  struct ProtectedInterval {
    TryId region;
    std::size_t begin;
    std::pair<std::size_t, std::size_t> counts;
  };
  std::map<ControlId, std::vector<ProtectedInterval>> protected_arms_;
  std::map<OpId, OpId> rethrow_guards_, paired_rethrows_;
  std::map<OpId, ControlId> guard_controls_;
  std::map<OpId, std::pair<std::size_t, std::size_t>> arms_;
  struct Position { std::size_t stamp = 0, index = 0; };
  struct Peer { std::size_t stamp = 0; ValueId value; };
  struct RegionCompletion { bool body = false, handler = false, ready = false; };
  const ValueProgram& graph_;
  const ExceptionPlan& exceptions_;
  const ExceptionControl& control_;
  const EvaluationPlan& evaluation_;
  std::size_t stamp_ = 0;
  std::vector<std::size_t> incoming_, visited_, body_loops_;
  std::vector<RegionCompletion> regions_;
  std::vector<Position> path_positions_;
  std::vector<Peer> peers_;
  std::optional<std::map<ValueId, std::vector<const OperandUse*>>> merge_inputs_;
  std::vector<std::optional<ValueOperand>> canonical_;
  std::vector<std::optional<std::size_t>> exits_;
  std::vector<std::optional<WorkBlockId>> forward_joins_;
  std::vector<std::optional<OpId>> shared_guards_, shared_rethrows_;
  std::vector<std::uint8_t> shared_visits_;
  std::vector<std::optional<ControlId>> shared_loops_;
  std::vector<std::size_t> loop_depths_;
  std::vector<SharedCompletion> shared_completions_;
};
}  // namespace
std::size_t CompletionPlan::RetainedReturnBytes() const {
  const auto bytes = []<class T>(const std::vector<T>& values) {
    return values.capacity() * sizeof(T);
  };
  auto result = bytes(retained_handlers) + bytes(retained_returns);
  for (const auto& handler : retained_handlers) result += bytes(handler.path) + bytes(handler.cleanup);
  for (const auto& route : retained_returns) result += bytes(route.path) + bytes(route.cleanup);
  return result;
}
std::variant<CompletionPlan, CompletionError> BuildCompletionPlan(const ValueProgram& graph,
    const ExceptionPlan& exceptions, const ExceptionControl& control,
    const EvaluationPlan& evaluation) {
  try {
    return CompletionBuilder(graph, exceptions, control, evaluation).Build();
  } catch (CompletionError error) { return error;
  } catch (ControlError error) {
    return error == ControlError::kWorkLimit ? CompletionError::kWorkLimit : CompletionError::kResourceLimit;
  } catch (const std::bad_alloc&) { return CompletionError::kResourceLimit;
  } catch (const std::length_error&) { return CompletionError::kResourceLimit; }
}
}  // namespace abcd::source

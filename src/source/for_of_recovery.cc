// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "recovery_flow.h"
#include "recovery_projection.h"
#include "recovery_scratch.h"
#include "flow_dominance.h"
#include "forwarded_exclusion.h"
#include "completion_ports.h"
#include "iterator_continuation.h"
#include "close_frame_selection.h"
#include <bit>
#include <map>
#include <tuple>
namespace abcd::source {
namespace {
using namespace analysis;
template<class T>void Need(const T& value){RequireTree(bool(value),TreeStructureError::kOwnership);}
std::optional<FlowPoint> UniqueArcTarget(const RecoveryFlow& flow, FlowPoint from,
    FlowCompletion kind) {
  if (from.value >= flow.events.size()) return {};
  std::optional<FlowPoint> found;
  for (auto e = flow.events[from.value].outgoing; e; e = flow.edges[*e].outgoing) {
    const auto& edge = flow.edges[*e];
    if (edge.completion != kind) continue;
    if (found) return {};
    found = edge.to;
  }
  return found;
}
FlowPoint ArcTarget(const RecoveryFlow& f,FlowPoint a,FlowCompletion k){
  const auto found = UniqueArcTarget(f, a, k);
  Need(found);return *found;
}
void Arc(const RecoveryFlow& f,FlowPoint a,FlowPoint b,FlowCompletion k){
  Need(b.value<f.events.size() && ArcTarget(f,a,k)==b);
}
// Replayed for initial and every trial flow. Immutable original ports do not
// authorize a moved source action, a different native iterator or a new target.
void VerifyIteratorAwait(const RecoveryFlow& flow, const FlowIteratorAwait& await) {
  for (const auto point : {await.before, await.resumed, await.rejected}) Need(point.value < flow.events.size());
  const auto& event = flow.events[await.before.value];
  const auto expected = CallbackEffects(LanguageEffect::kSuspension);
  Need(event.kind == FlowEventKind::kSuspend && !event.expression && !event.definition &&
      event.effect == ExpressionEvaluation::kRequired && event.effects &&
      event.effects->normal == expected.normal && event.effects->before_throw == expected.before_throw &&
      event.effects->exceptional == expected.exceptional);
  Arc(flow, await.before, await.resumed, FlowCompletion::kResumeNext);
  Arc(flow, await.before, await.rejected, FlowCompletion::kResumeThrow);
}
void Close(const RecoveryFlow& f,const FlowIterationClose& c){
  for(const auto p:{c.entry,c.read,c.missing,c.call,c.check,c.success,c.getter_error,c.call_error,c.primitive,c.target,c.thrown})Need(p.value<f.events.size());
  if(c.guard_bypass) {
    Arc(f,c.entry,*c.guard_bypass,FlowCompletion::kTaken);
    Arc(f,c.entry,c.read,FlowCompletion::kNotTaken);
    Arc(f,*c.guard_bypass,c.target,c.completion);
    const auto& effect=f.events[c.guard_bypass->value];
    Need(!effect.effects && !effect.expression && !effect.definition);
  } else Arc(f,c.entry,c.read,FlowCompletion::kNormal);
  Arc(f,c.read,c.missing,FlowCompletion::kNormal);Arc(f,c.read,c.getter_error,FlowCompletion::kThrow);
  Arc(f,c.missing,c.success,FlowCompletion::kTaken);Arc(f,c.missing,c.call,FlowCompletion::kNotTaken);
  Arc(f,c.call,c.await ? c.await->port.before : c.check,FlowCompletion::kNormal);
  Arc(f,c.call,c.call_error,FlowCompletion::kThrow);
  Arc(f,c.check,c.success,FlowCompletion::kTaken);Arc(f,c.check,c.primitive,FlowCompletion::kNotTaken);
  Arc(f,c.success,c.target,c.completion);
  const auto original=c.pending==PendingCompletionKind::kThrow;
  if (c.await) {
    const auto& [port, outcome] = *c.await;
    VerifyIteratorAwait(f, port);
    Need(port.resumed == c.check);
    const auto destination = original ? c.target : c.thrown;
    Arc(f, port.rejected, destination, FlowCompletion::kThrow);
    Need(outcome.outcome == CloseOutcomeKind::kAwaitReject &&
        outcome.completion == PendingCompletionKind::kThrow && outcome.target == destination);
    Need(outcome.payload == (original ? FlowClosePayload{FlowPendingPayload{c.entry}} :
        FlowClosePayload{FlowCloseErrorPayload{port.before}}));
  }
  for(const auto p:{c.getter_error,c.call_error,c.primitive})Arc(f,p,original?c.target:c.thrown,FlowCompletion::kThrow);
  for(std::size_t i=0;i<c.outcomes.size();++i){
    const auto& outcome=c.outcomes[i];const auto kind=static_cast<CloseOutcomeKind>(i+1);
    const bool preserved=original||kind==CloseOutcomeKind::kSuccessObject||kind==CloseOutcomeKind::kMissingOrNullish;
    Need(outcome.outcome==kind&&outcome.completion==(preserved?c.pending:PendingCompletionKind::kThrow)&&outcome.target==(preserved?c.target:c.thrown));
    if(preserved)Need(outcome.payload==FlowClosePayload{FlowPendingPayload{c.entry}});
    else {const auto operation=kind==CloseOutcomeKind::kGetterThrow?c.read:kind==CloseOutcomeKind::kCallThrow?c.call:c.check;Need(outcome.payload==FlowClosePayload{FlowCloseErrorPayload{operation}});}
  }
  for(const auto p:{c.read,c.call})Need(!f.events[p.value].expression&&f.events[p.value].effects&&f.events[p.value].effects->exceptional==ExceptionalCompletion::kMayThrow&&f.events[p.value].effect==ExpressionEvaluation::kRequired);
}
std::optional<std::size_t> FrameReturn(const ForOfEmissionClose& close, std::optional<StmtId> statement,
                                      std::span<const StmtId> returns) {
  if (returns.empty() || !statement || close.closed_return || close.pending.kind != PendingCompletionKind::kReturn)
    return {};
  const auto found = std::ranges::lower_bound(returns, *statement);
  if (found == returns.end() || *found != *statement) return {};
  return found - returns.begin();
}

// A forward label may end inside the iterator and resume at another
// break. Only effect-free jumps can relay the pending completion. Share
// checked suffixes across incoming labels, never across flow revisions.
class BreakRelays {
 public:
  explicit BreakRelays(std::pmr::memory_resource& scratch) : jumps_(&scratch), path_(&scratch) {}

  FlowPoint Resolve(const FunctionTree& tree, const RecoveryFlow& flow,
      std::span<const std::optional<std::uint32_t>> entries, FlowPoint start, StmtId loop) {
    if (jumps_.empty()) {
      for (std::size_t i = 0; i < tree.statements.size(); ++i) {
        const auto* jump = std::get_if<BreakStmt>(&tree.statements[i].statement);
        if (!jump || !flow.statement_semantics[i]) continue;
        const auto& action = *flow.statement_semantics[i];
        if (action.abrupt != flow.statements[i] || action.entry_value) continue;
        Need(jumps_.try_emplace(flow.statements[i], Jump{jump->target, {}}).second);
      }
    }
    path_.clear();
    auto point = start;
    while (point.value < entries.size() && !entries[point.value]) {
      const auto found = jumps_.find(point);
      Need(found != jumps_.end());
      auto& jump = found->second;
      if (jump.resolved) {
        point = *jump.resolved;
        break;
      }
      Need(path_.size() < jumps_.size());
      path_.push_back(&jump);
      const auto& event = flow.events[point.value];
      Need(event.kind == FlowEventKind::kControl && event.effect == ExpressionEvaluation::kInert &&
          !event.effects && !event.expression && !event.definition && event.outgoing);
      const auto& edge = flow.edges[*event.outgoing];
      Need(edge.present && !edge.outgoing && edge.from == point && edge.completion == FlowCompletion::kJump);
      point = edge.to;
      Need(point.value < entries.size());
      if (entries[point.value]) {
        Need(jump.target == loop);
      } else {
        Need(jump.target.value < tree.statements.size() &&
            std::holds_alternative<BlockStmt>(tree.statements[jump.target.value].statement) &&
            flow.statement_semantics[jump.target.value] &&
            flow.statement_semantics[jump.target.value]->normal_exit == point);
      }
    }
    Need(point.value < entries.size() && entries[point.value]);
    const auto& close = flow.iteration_closes[*entries[point.value]];
    Need(close.loop == loop && close.pending == PendingCompletionKind::kBreak &&
        close.target == flow.iterations[loop.value]->exit);
    for (auto* step : path_) step->resolved = point;
    return point;
  }

  bool Relays(FlowPoint point, FlowPoint close) const {
    const auto found = jumps_.find(point);
    return found != jumps_.end() && found->second.resolved == close;
  }

 private:
  struct Jump { StmtId target; std::optional<FlowPoint> resolved; };
  std::pmr::map<FlowPoint, Jump> jumps_;
  std::pmr::vector<Jump*> path_;
};

// The first leg of a staged continue leaves the copy scope by break.
// The emission proof checks the original loop destination and IterationLoop
// checks the resumed statement. Throws never resume this transfer.
PendingCompletionKind EmittedPending(const ForOfEmissionView& view, const ForOfEmissionClose& close) {
  const auto kind = close.ResumeKind();
  if (!close.transfer || kind != PendingCompletionKind::kContinue) return kind;
  const auto index = view.exit_copies.Transfer(*close.transfer);
  if (!index) return kind;
  Need(*index < view.exit_copies.routes.size());
  const auto& resume = view.exit_copies.routes[*index].resume;
  const auto* jump = resume ? std::get_if<ForOfLoopResume>(&*resume) : nullptr;
  Need(jump && jump->kind == LoopTransferKind::kContinue);
  return PendingCompletionKind::kBreak;
}

void BindCloseActions(BreakRelays& relays, const FunctionTree& tree,const OriginalIterations& original,
    const RecoveryFlow& flow,std::span<const std::optional<std::uint32_t>> entries,
    std::pmr::vector<std::optional<std::uint32_t>>& bound,std::pmr::memory_resource& scratch,bool bind_emitted_actions, std::span<const StmtId> frame_returns) {
  const auto size=flow.iteration_closes.size();
  using Index=std::optional<std::uint32_t>;
  std::pmr::vector<Index> first_query(size,{},&scratch),next_query(bound.size(),{},&scratch);
  auto enclosing=original.enclosing_transfers.begin();
  for(std::uint32_t unit=0;unit<bound.size();++unit) {
    const auto& close=original.view.closes[unit];
    const bool outward=enclosing!=original.enclosing_transfers.end() && enclosing->close.value==unit;
    if(outward)++enclosing;
    // A resumed return is bound through its suspension, not a return statement.
    if (!close || close->closed_return || close->yield) continue;
    const auto statement = unit < original.closes.size() ? original.closes[unit] : std::nullopt;
    const bool required = (bind_emitted_actions && statement) || outward ||
        original.view.loops[close->protocol.value].lowering == ForOfLowering::kArkInlineClose;
    if (!required && !FrameReturn(*close, statement, frame_returns)) continue;
    const auto loop=original.statements[close->protocol.value];
    if(close->pending.kind==PendingCompletionKind::kThrow) {
      bound[unit]=flow.iterations[loop.value]->throw_close;
      continue;
    }
    if (!statement || statement->value >= tree.statements.size() || !flow.statement_semantics[statement->value] ||
        !flow.statement_semantics[statement->value]->abrupt) {
      Need(!required);
      continue;
    }
    const auto completion=close->pending.kind==PendingCompletionKind::kReturn
        ? FlowCompletion::kReturn : FlowCompletion::kJump;
    auto entry = UniqueArcTarget(flow, *flow.statement_semantics[statement->value]->abrupt, completion);
    if (outward && close->label_resume && close->label_resume->iterator_exit &&
        close->pending.kind == PendingCompletionKind::kBreak && entry &&
        entry->value < entries.size() && !entries[entry->value]) {
      const auto* jump = std::get_if<BreakStmt>(&tree.statements[statement->value].statement);
      Need(jump && jump->target.value < flow.statement_semantics.size() &&
          flow.statement_semantics[jump->target.value] &&
          flow.statement_semantics[jump->target.value]->normal_exit == entry);
      entry = relays.Resolve(tree, flow, entries, *entry, loop);
    }
    if (!entry || entry->value >= entries.size() || !entries[entry->value] ||
        flow.iteration_closes[*entries[entry->value]].pending != EmittedPending(original.view, *close)) {
      Need(!required);
      continue;
    }
    const auto head = *entries[entry->value];
    next_query[unit]=first_query[head];
    first_query[head]=unit;
  }
  Need(enclosing==original.enclosing_transfers.end());

  // The next close is an outer ancestor of the current one. Visit the
  // reverse forest once to resolve all action/loop queries, including tails
  // shared by many statements. Each active loop has one close in a chain.
  std::pmr::vector<Index> first_child(size,{},&scratch),siblings(size,{},&scratch);
  std::pmr::vector<std::uint32_t> roots(&scratch);
  for(std::uint32_t index=0;index<size;++index) {
    const auto& close=flow.iteration_closes[index];
    if(close.pending==PendingCompletionKind::kThrow)continue;
    const auto parent=close.target.value<entries.size()?entries[close.target.value]:std::nullopt;
    if(!parent){roots.push_back(index);continue;}
    Need(flow.iteration_closes[*parent].pending==close.pending);
    siblings[index]=first_child[*parent];first_child[*parent]=index;
  }
  std::pmr::vector<Index> active(tree.statements.size(),{},&scratch);
  struct Visit {std::uint32_t index; bool leave;};
  std::pmr::vector<Visit> pending(&scratch);
  for(const auto root:roots)pending.push_back({root,false});
  while(!pending.empty()) {
    const auto [index,leave]=pending.back();pending.pop_back();
    const auto loop=flow.iteration_closes[index].loop;
    if(leave){active[loop.value].reset();continue;}
    Need(!active[loop.value]);active[loop.value]=index;
    for(auto query=first_query[index];query;query=next_query[*query]) {
      const auto& close=*original.view.closes[*query];
      const auto syntax=original.statements[close.protocol.value];
      if (!active[syntax.value]) {
        const bool outward = std::ranges::binary_search(original.enclosing_transfers, ControlId{*query},
            [&](auto a, auto b) { return a < b; }, &OriginalEnclosingTransfer::close);
        Need(!bind_emitted_actions && !outward &&
            original.view.loops[close.protocol.value].lowering != ForOfLowering::kArkInlineClose);
      }
      bound[*query]=active[syntax.value];
    }
    pending.push_back({index,true});
    for(auto child=first_child[index];child;child=siblings[*child]) {
      pending.push_back({*child,false});
    }
  }
}

// An exception from a completed close can enter any enclosing handler whose
// iterator is already closed. Only that activation's effect-free guard arm
// can forward the same throw. Share suffixes between outcomes and roots.
class ClosedThrowTargets {
  using Key = std::tuple<std::uint32_t, IteratorProtocolId, FlowPoint>;
  struct Less {
    bool operator()(const Key& a, const Key& b) const { return a < b; }
  };
 public:
  ClosedThrowTargets(const RecoveryFlow& flow, const CompletionPorts& ports,
      std::span<const StmtId> loops, std::span<const std::optional<std::uint32_t>> entries,
      std::pmr::memory_resource& scratch)
      : flow_(flow), ports_(ports), entries_(entries), depth_(std::bit_width(loops.size())),
        owners_(flow.iterations.size(), {}, &scratch),
        suffixes_(Less{}, &scratch), path_(&scratch) {
    for (std::uint32_t i = 0; i < loops.size(); ++i) {
      Need(loops[i].value < owners_.size() && !owners_[loops[i].value]);
      owners_[loops[i].value] = IteratorProtocolId{i};
    }
  }
  FlowPoint Resolve(FlowPoint point, std::uint32_t closed, IteratorProtocolId completed) {
    path_.clear();
    for (;;) {
      Need(point.value < entries_.size());
      const auto index = entries_[point.value];
      if (!index) break;
      const Key key{closed, completed, point};
      if (const auto cached = suffixes_.find(key); cached != suffixes_.end()) {
        point = cached->second;
        break;
      }
      const auto& close = flow_.iteration_closes[*index];
      Need(close.loop.value < owners_.size() && owners_[close.loop.value]);
      const auto protocol = *owners_[close.loop.value];
      if (close.pending != PendingCompletionKind::kThrow || !close.guard_bypass ||
          (protocol != completed && !Contains(closed, protocol))) {
        suffixes_.emplace(key, point);
        break;
      }
      Need(path_.size() < flow_.iteration_closes.size());
      path_.push_back(point);
      point = close.target;
    }
    for (const auto entry : path_) {
      suffixes_.emplace(Key{closed, completed, entry}, point);
    }
    return point;
  }
 private:
  bool Contains(std::uint32_t node, IteratorProtocolId protocol) {
    for (auto bit = depth_; bit && node; --bit) {
      Need(node < ports_.closed.size());
      const auto& branch = ports_.closed[node];
      node = (protocol.value >> (bit - 1)) & 1U ? branch.right : branch.left;
    }
    return node != 0;
  }
  const RecoveryFlow& flow_;
  const CompletionPorts& ports_;
  std::span<const std::optional<std::uint32_t>> entries_;
  std::size_t depth_;
  std::pmr::vector<std::optional<IteratorProtocolId>> owners_;
  std::pmr::map<Key, FlowPoint, Less> suffixes_;
  std::pmr::vector<FlowPoint> path_;
};
}
void VerifyForOfRecovery(const FunctionTree& tree,RecoveryFlow& f,FlowDominanceCache& topology,
    std::span<const std::optional<FlowStatementAction>> statement_actions,
    std::span<std::optional<FlowPoint>> relay_targets, std::vector<FlowCloseFailureArrival>* close_arrivals,
    std::span<const FlowPoint> repeat_targets, std::span<std::optional<FlowPoint>> enumeration_continuations,
    std::span<std::optional<FlowPoint>> forwarding_targets){
  if(!f.original||!f.original->iterations)return;
  const auto& raw=*f.original;const auto& native=*raw.iterations;
  Need(native.view.close_blocks.size()==raw.blocks.size()&&raw.phases.size()==raw.blocks.size()&&native.operations.size()==raw.operations.size()&&native.values.size()==raw.values.size()&&native.loops.size()==native.statements.size()&&native.view.loops.size()==native.loops.size());
  Need(raw.CanonicalValues().size()==raw.values.size()&&native.bindings.size()==native.loops.size()&&native.binding_values.size()==raw.values.size());
  VerifySinglePassRecovery(raw,native,f);
  VerifyIteratorContinuationRecoveryFacts(raw,native);
  if (native.view.continuations) {
    // Every original completion port is still checked below against actual
    // native actions. The added proof only pins the exhausted normal edge.
    for (const auto& c : native.view.continuations->continuations) {
      Need(c.protocol.value < native.view.loops.size());
      const auto& placement = native.view.loops[c.protocol.value];
      Need(placement.loop == c.loop && placement.exhausted == c.edge);
    }
  }
  auto& scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<std::optional<std::uint32_t>> events(raw.operations.size(),{},&scratch),exits(raw.operations.size(),{},&scratch);
  std::pmr::vector<std::optional<IteratorProtocolId>> handlers(raw.blocks.size(),{},&scratch);
  std::size_t raw_nodes=0;
  for(const auto& phase:raw.phases){raw_nodes=std::max(raw_nodes,std::size_t{phase.input.value}+1);}
  Need(raw_nodes <= native.raw_close_members.size());
  std::pmr::vector<std::optional<WorkBlockId>> raw_blocks(raw_nodes,{},&scratch);
  for(std::uint32_t b=0;b<raw.phases.size();++b){const auto n=raw.phases[b].input.value;Need(!raw_blocks[n]);raw_blocks[n]=WorkBlockId{b};}
  const auto* certificate=native.view.completion_ports.get();
  std::pmr::vector<std::optional<StmtId>> enclosing(tree.statements.size(),{},&scratch);
  if(native.view.NeedsEnclosure()) {
    struct Task {StmtId id;std::optional<StmtId> loop;};
    std::pmr::vector<Task> tasks(&scratch);tasks.push_back({tree.body,{}});
    std::pmr::vector<std::uint8_t> seen(tree.statements.size(),0,&scratch);
    for(std::size_t i=0;i<tasks.size();++i) {
      const auto [id,parent]=tasks[i];Need(id.value<seen.size()&&!seen[id.value]);seen[id.value]=1;
      enclosing[id.value]=parent;
      const auto add=[&](StmtId child,std::optional<StmtId> loop){tasks.push_back({child,loop});};
      std::visit([&](const auto& node){using T=std::decay_t<decltype(node)>;
        if constexpr(std::is_same_v<T,BlockStmt>)for(std::uint32_t n=0;n<node.child_count;++n){add(tree.children[node.first_child+n],parent);}
        else if constexpr(std::is_same_v<T,IfStmt>){add(node.consequent,parent);if(node.alternate)add(*node.alternate,parent);}
        else if constexpr(std::is_same_v<T,TryStmt>){add(node.body,parent);if(node.handler)add(node.handler->body,parent);if(node.finalizer)add(*node.finalizer,parent);}
        else if constexpr(std::is_same_v<T,ForOfStmt>)add(node.body,id);
        else if constexpr(std::is_same_v<T,LoopStmt>||std::is_same_v<T,ForInStmt>||std::is_same_v<T,SwitchStmt>||std::is_same_v<T,SwitchCaseStmt>)add(node.body,parent);
      },tree.statements[id.value].statement);
    }
  }
  std::pmr::vector<std::uint8_t> claimed(tree.statements.size(),0,&scratch);
  std::pmr::vector<std::pair<StmtId, FlowPoint>> break_targets(&scratch);
  break_targets.reserve(native.loops.size() + native.break_scopes.size());
  const auto scope_exit = [&](StmtId scope) {
    Need(scope.value < f.statement_semantics.size() && f.statement_semantics[scope.value] &&
        f.statement_semantics[scope.value]->normal_exit);
    return *f.statement_semantics[scope.value]->normal_exit;
  };
  const auto enclosing_break_exit = [&](StmtId scope) {
    const auto continuation = scope_exit(scope);
    if (scope.value >= f.loops.size() || !f.loops[scope.value]) return continuation;
    const auto exit = f.loops[scope.value]->exit;
    if (exit == continuation) return exit;
    // A native for declaration adds a lexical departure before the ordinary
    // continuation. The original break must close the inner iterator before
    // leaving that exact activation, just like the ordinary loop exit.
    Need(exit.value < f.events.size());
    const auto& event = f.events[exit.value];
    Need(event.kind == FlowEventKind::kLeaveLoopEnvironment && event.loop_environment == scope &&
        event.effect == ExpressionEvaluation::kInert && !event.effects && !event.expression && !event.definition);
    Need(event.outgoing && *event.outgoing < f.edges.size());
    const auto& successor = f.edges[*event.outgoing];
    Need(successor.present && !successor.outgoing && successor.from == exit && successor.to == continuation &&
        successor.completion == FlowCompletion::kNormal);
    return exit;
  };
  std::pmr::vector<LiveBinding> writes(&scratch);writes.reserve(native.loops.size());
  std::pmr::vector<std::optional<std::uint32_t>> close_entries(f.events.size(),{},&scratch);
  for(std::uint32_t c=0;c<f.iteration_closes.size();++c){const auto point=f.iteration_closes[c].entry;Need(point.value<close_entries.size()&&!close_entries[point.value]);close_entries[point.value]=c;}
  for(std::uint32_t e=0;e<raw.exceptional_exits.size();++e){const auto op=raw.exceptional_exits[e].op;Need(op.value<exits.size()&&!exits[op.value]);exits[op.value]=e;}
  for(std::uint32_t e=0;e<native.events.events.size();++e){const auto& event=native.events.events[e];Need(event.operation.value<events.size()&&!events[event.operation.value]);events[event.operation.value]=e;}
  for(std::uint32_t l=0;l<native.loops.size();++l){
    const auto& loop=native.loops[l];const auto statement=native.statements[l];
    Need(statement.value<tree.statements.size()&&statement.value<f.iterations.size()&&f.iterations[statement.value]);
    Need(!claimed[statement.value]);claimed[statement.value]=1;
    const auto* syntax=std::get_if<ForOfStmt>(&tree.statements[statement.value].statement);Need(syntax&&syntax->binding==ForOfBinding::kAssignment);
    Need(syntax->lowering == native.view.loops[l].lowering);
    Need(syntax->mode == (loop.await ? IteratorMode::kAsync : IteratorMode::kSync));
    const auto& binding=native.bindings[l];Need(syntax->target==binding.target&&syntax->iterable==binding.iterable&&syntax->body==binding.body&&tree.statements[statement.value].origin==binding.origin);
    auto& port=*f.iterations[statement.value];
    const auto& copies = native.view.exit_copies;
    const auto first = copies.First(l), end = copies.First(l + 1);
    if (const auto outer = binding.exhaustion_scope) {
      auto scope = *outer;
      const auto beyond = scope_exit(scope);
      Need(beyond != port.exit);
      break_targets.emplace_back(statement, beyond);
      for (auto r = end; r > first;) {
        Need(--r < native.break_scopes.size());
        const auto child = native.break_scopes[r];
        const auto* block = std::get_if<BlockStmt>(&tree.statements[scope.value].statement);
        Need(block && block->child_count > 1 && tree.children[block->first_child] == child);
        const auto next = tree.children[block->first_child + 1];
        const auto target = scope_exit(child);
        Need(f.statements[next.value] == target);
        break_targets.emplace_back(statement, target);
        scope = child;
      }
      const auto* block = std::get_if<BlockStmt>(&tree.statements[scope.value].statement);
      Need(block && block->child_count > 1 && tree.children[block->first_child] == statement &&
          f.statements[tree.children[block->first_child + 1].value] == port.exit);
    } else {
      Need(first == end);
      break_targets.emplace_back(statement, port.exit);
    }
    if(native.view.NeedsEnclosure()) {
      const auto expected=native.view.loops[l].enclosing;
      Need(!expected || expected->value<native.statements.size());
      const auto parent=expected?std::optional{native.statements[expected->value]}:std::nullopt;
      Need(port.enclosing==parent && port.enclosing==enclosing[statement.value]);
    }
    Need(port.statement==statement);Need(!port.finalizer);Need(port.rhs==f.expressions[syntax->iterable.value]);
    Need(f.normal_exits[syntax->iterable.value]==port.events[0].before);
    Need(port.throw_close<f.iteration_closes.size());const auto& close=f.iteration_closes[port.throw_close];
    Need(close.loop==statement&&close.pending==PendingCompletionKind::kThrow&&close.target==port.thrown&&close.thrown==port.thrown);Close(f,close);
    Need(f.statement_semantics[statement.value]&&f.statement_semantics[statement.value]->repeat_point==port.events[2].before);
    const auto verify_event = [&](ForOfEventKind kind, OpId op, const FlowIterationEvent& p) {
      Need(p.kind==kind&&p.thrown==port.thrown);
      for(const auto point:{p.before,p.commit,p.thrown})Need(point.value<f.events.size());
      Need(op.value<events.size()&&events[op.value]);const auto& event=native.events.events[*events[op.value]];
      Need(event.protocol==loop.protocol&&event.kind==p.kind&&event.before==raw.operations[op.value].block&&event.result==raw.operations[op.value].result&&event.exception_exit==exits[op.value]);
      Need(event.before.value<raw.phases.size()&&event.commit.value<raw.phases.size());
      Need(raw.phases[event.before.value].phase==ExceptionPhase::kBefore&&raw.phases[event.before.value].operation==op&&raw.phases[event.commit.value].phase==ExceptionPhase::kCommit&&raw.phases[event.commit.value].operation==op);
      Need(raw.phases[event.before.value].input==event.original_before&&raw.phases[event.commit.value].input==event.original_commit);
      if(event.result){const auto* result=std::get_if<OpResult>(&raw.values[event.result->value].origin);Need(result&&result->op==op&&result->commit==event.commit);}
      bool normal=false,raised=false;const auto& block=raw.blocks[event.before.value];
      for(std::uint32_t n=0;n<block.edge_count;++n){const auto& edge=raw.edges[block.first_edge.value+n];Need(edge.source==event.before);
        if(edge.kind==FlowEdgeKind::kException){Need(!raised&&event.exception_exit&&raw.exceptional_exits[*event.exception_exit].handler&&raw.exceptional_exits[*event.exception_exit].handler->entry==edge.target);raised=true;}
        else {Need(!normal&&edge.kind==FlowEdgeKind::kFallthrough&&edge.target==event.commit);normal=true;}}
      Need(normal&&raised==(event.exception_exit&&raw.exceptional_exits[*event.exception_exit].handler.has_value()));
      if (kind == ForOfEventKind::kNextAwait) VerifyIteratorAwait(f, {p.before, p.commit, p.thrown});
      else {
        Arc(f,p.before,p.commit,FlowCompletion::kNormal);
        if(kind!=ForOfEventKind::kDoneDecision){Need(!f.events[p.before.value].expression&&f.events[p.before.value].effects&&f.events[p.before.value].effects->exceptional==ExceptionalCompletion::kMayThrow);Arc(f,p.before,p.thrown,FlowCompletion::kThrow);}
      }
      f.original_actions[op.value]=FlowOriginalAction{p.before,p.commit,{p.thrown,{}}};
      f.original_phases[event.before.value]=p.before;f.original_phases[event.commit.value]=p.commit;
      if(event.exception_exit){const auto id=*event.exception_exit;Need(id<f.original_exceptions.size());const auto& exit=raw.exceptional_exits[id];Need(exit.op==op&&exit.origin==event.origin);f.original_exceptions[id]=FlowIterationException{loop.protocol,id,p.before,p.thrown};}
    };
    const std::array step_operations{loop.acquisition, loop.next, loop.advance, loop.check, loop.done, loop.decision, loop.value};
    for (std::uint32_t i = 0; i < step_operations.size(); ++i)
      verify_event(static_cast<ForOfEventKind>(i), step_operations[i], port.events[i]);
    Need(port.await.has_value() == loop.await.has_value());
    if (port.await) {
      const auto& await = *port.await;
      verify_event(ForOfEventKind::kNextAwait, *loop.await,
          {ForOfEventKind::kNextAwait, await.before, await.resumed, await.rejected});
    }
    for(std::uint32_t i=0;i<static_cast<std::uint32_t>(ForOfEventKind::kDoneDecision);++i) {
      auto source = port.events[i].commit;
      if (port.events[i].kind == ForOfEventKind::kNextCall && port.await) {
        Arc(f, source, port.await->before, FlowCompletion::kNormal);
        source = port.await->resumed;
      }
      Arc(f, source, port.events[i+1].before, FlowCompletion::kNormal);
    }
    Need(port.done==port.events[5].commit);Arc(f,port.done,port.exit,FlowCompletion::kTaken);Arc(f,port.done,port.events[6].before,FlowCompletion::kNotTaken);
    Arc(f,port.events[6].commit,port.write,FlowCompletion::kNormal);Arc(f,port.write,port.commit,FlowCompletion::kNormal);Arc(f,port.commit,port.body,FlowCompletion::kNormal);Arc(f,port.write,close.entry,FlowCompletion::kThrow);
    Need(f.events[port.commit.value].definition.has_value());const auto& definition=f.definitions[f.events[port.commit.value].definition->value];Need(definition.iteration==statement&&definition.binding==syntax->target&&!definition.value&&!definition.original&&!definition.input);
    writes.push_back({port.write,syntax->target});
    // Dynamic reference identity: cached next/receiver remain original values,
    // never source-variable reads that can be rebound by a body callback.
    const auto& call=raw.operations[loop.advance.value];bool callee=false,receiver=false;
    for(std::uint32_t u=call.first_use.value;u<call.first_use.value+call.use_count;++u){const auto& use=raw.uses[u];Need(use.life==ValueLife::kLive&&std::get_if<OpId>(&use.owner)&&std::get<OpId>(use.owner)==loop.advance);const auto* value=std::get_if<ValueId>(&use.operand);Need(value);
      if(use.role==OperandRole::kCallee){Need(!callee&&(loop.advance_callee ? *value==*loop.advance_callee :
          raw.CanonicalValues()[value->value]==raw.CanonicalValues()[loop.cached_next.value]));callee=true;}
      else if(use.role==OperandRole::kReceiver){Need(!receiver&&raw.CanonicalValues()[value->value]==raw.CanonicalValues()[loop.iterator.value]);receiver=true;}}
    Need(callee&&receiver);
  }
  for(std::uint32_t s=0;s<f.iterations.size();++s){Need(!f.iterations[s]||claimed[s]);}
  Need(native.events.ports==native.view.ports);
  struct CloseTail {FlowPoint target;StmtId loop;std::uint32_t close;};
  std::pmr::vector<std::optional<CloseTail>> tails(f.iteration_closes.size(),{},&scratch);
  std::pmr::vector<std::uint8_t> tail_state(tails.size(),0,&scratch);
  std::pmr::vector<std::uint32_t> tail_path(&scratch);
  if(certificate || !native.enclosing_transfers.empty())for(std::uint32_t start=0;start<tails.size();++start) {
    if(tails[start])continue;auto current=start;tail_path.clear();
    for(;;) {
      Need(current<tails.size() && tail_state[current]!=1);
      if(tails[current])break;
      tail_state[current]=1;tail_path.push_back(current);const auto& close=f.iteration_closes[current];
      const auto next=close.target.value<close_entries.size()?close_entries[close.target.value]:std::nullopt;
      if(!next){tails[current]=CloseTail{close.target,close.loop,current};break;}
      Need(f.iteration_closes[*next].pending==close.pending);current=*next;
    }
    for(auto i=tail_path.size();i!=0;--i) {
      const auto at=tail_path[i-1];if(!tails[at]) {
        const auto next=close_entries[f.iteration_closes[at].target.value];Need(next && tails[*next]);tails[at]=tails[*next];
      }
      tail_state[at]=2;
    }
  }
  // Bind each enclosing jump to its original action and exact lexical
  // target. Reuse close tails so separate jump arms or nested
  // iterators never repeat a walk of the same closing chain.
  const bool has_ark_close = std::ranges::any_of(native.view.loops, [&](const auto& loop) {
    return loop.lowering == ForOfLowering::kArkInlineClose;
  });
  const auto frame_returns = tree.close_frame_selection ? std::span{tree.close_frame_selection->returns}
      : std::span<const StmtId>{};
  std::pmr::vector<std::optional<std::uint32_t>> bound_closes(&scratch);
  BreakRelays relays(scratch);
  if (has_ark_close || !native.enclosing_transfers.empty() || !native.yield_returns.empty() ||
      native.view.retained_close_count || !frame_returns.empty()) {
    bound_closes.resize(native.view.closes.size());
    if (has_ark_close || !native.enclosing_transfers.empty() || !frame_returns.empty())
      BindCloseActions(relays,tree,native,f,close_entries,bound_closes,scratch,certificate && has_ark_close,frame_returns);
  }
  if (!frame_returns.empty()) {
    std::pmr::vector<std::uint8_t> matched(frame_returns.size(), 0, &scratch);
    bool verified = true;
    for (std::uint32_t unit = 0; unit < bound_closes.size(); ++unit) {
      const auto& close = native.view.closes[unit];
      if (!close || unit >= native.closes.size()) continue;
      const auto marker = FrameReturn(*close, native.closes[unit], frame_returns);
      if (!marker) continue;
      matched[*marker] = true;
      verified &= bound_closes[unit].has_value();
    }
    f.frame_returns_verified = verified && std::ranges::find(matched, 0) == matched.end();
  }
  const auto yield_close = [&](ExprId expression, OpId yield, IteratorProtocolId protocol, bool inline_close) {
    Need(expression.value < f.actions.size() && f.actions[expression.value] &&
        yield.value < raw.operations.size() && raw.operations[yield.value].expression == expression &&
        protocol.value < native.statements.size());
    const auto before = f.actions[expression.value]->before;
    Need(f.events[before.value].kind == FlowEventKind::kSuspend);
    const auto entry = ArcTarget(f, before, FlowCompletion::kResumeReturn);
    Need(entry.value < close_entries.size() && close_entries[entry.value]);
    const auto close = *close_entries[entry.value];
    const auto& action = f.iteration_closes[close];
    Need(action.loop == native.statements[protocol.value] &&
        action.pending == PendingCompletionKind::kReturn && action.guard_bypass.has_value() == inline_close);
    Close(f, action);
    return close;
  };
  const auto nested_yield_close = [&](std::size_t unit) {
    return native.view.closes[unit] && native.view.closes[unit]->yield && bound_closes[unit] &&
        f.iteration_closes[*bound_closes[unit]].target != f.terminal;
  };
  bool has_nested_yield_close = false;
  for (const auto& resume : native.yield_returns) {
    const auto& route = resume.route;
    Need(route.close.value < bound_closes.size() && !bound_closes[route.close.value] &&
        native.view.closes[route.close.value] && native.view.closes[route.close.value]->yield == route.yield);
    Need(route.protocol.value < native.view.loops.size());
    const auto close = yield_close(resume.expression, route.yield, route.protocol,
        native.view.loops[route.protocol.value].lowering == ForOfLowering::kArkInlineClose);
    bound_closes[route.close.value] = close;
    if (nested_yield_close(route.close.value)) {
      Need(certificate && tails[close] && tails[close]->target == f.terminal);
      has_nested_yield_close = true;
    }
  }
  for (const auto& resume : native.delegate_returns) {
    const auto& route = resume.route;
    const auto close = yield_close(resume.expression, route.yield, route.protocol, false);
    const auto& action = f.iteration_closes[close];
    // The raw close forwards failures to the generator's terminal handler.
    Need(action.await.has_value() == (tree.callable == CallableKind::kAsyncGenerator) &&
        action.target == f.terminal && action.thrown == f.terminal);
  }
  std::pmr::vector<std::uint8_t> enclosing_jumps(&scratch);
  if (!native.enclosing_transfers.empty()) {
    enclosing_jumps.resize(f.iteration_closes.size());
  }
  for (const auto& original : native.enclosing_transfers) {
    Need(original.close.value<native.view.closes.size() && native.view.closes[original.close.value] &&
        original.close.value<native.closes.size() && native.closes[original.close.value]==original.action &&
        original.action.value<tree.statements.size());
    const auto& close=*native.view.closes[original.close.value];
    Need(original.target.value < tree.statements.size());
    const auto& target = tree.statements[original.target.value];
    const bool label = std::holds_alternative<BlockStmt>(target.statement) &&
        std::holds_alternative<RegionOrigin>(tree.origins[target.origin.value]);
    const bool continues = original.kind == LoopTransferKind::kContinue;
    const auto pending = continues ? PendingCompletionKind::kContinue : PendingCompletionKind::kBreak;
    Need(((close.enclosing_transfer && close.enclosing_transfer->kind == original.kind) || (label && !continues)) &&
        close.transfer && EmittedPending(native.view, close) == pending && close.protocol.value < native.statements.size());
    const auto& node=tree.statements[original.action.value];
    Need(node.origin==original.origin &&
        f.statement_semantics[original.action.value] && f.statement_semantics[original.action.value]->abrupt);
    Need(bound_closes[original.close.value]);
    const auto bound = *bound_closes[original.close.value];
    FlowPoint target_point;
    if (continues) {
      const auto* jump = std::get_if<ContinueStmt>(&node.statement);
      Need(jump && jump->target == original.target && original.target.value < repeat_targets.size());
      target_point = repeat_targets[original.target.value];
    } else {
      const auto* jump = std::get_if<BreakStmt>(&node.statement);
      Need(jump && jump->target == original.target);
      target_point = enclosing_break_exit(original.target);
      if (label && close.label_resume && close.label_resume->iterator_exit &&
          relays.Relays(target_point, f.iteration_closes[bound].entry)) {
        const auto abrupt = *f.statement_semantics[original.action.value]->abrupt;
        Need(ArcTarget(f, abrupt, FlowCompletion::kJump) == target_point);
        target_point = f.iterations[native.statements[close.protocol.value].value]->exit;
      }
    }
    const auto& tail=tails[bound];
    Need(tail && tail->target == target_point && f.iteration_closes[tail->close].pending == pending);
    enclosing_jumps[tail->close] = 1;
    if (continues && original.target.value < f.enumerations.size() && f.enumerations[original.target.value]) {
      Need(f.enumerations[original.target.value]->next_before == target_point);
      if (!enumeration_continuations.empty()) {
        Need(original.action.value < enumeration_continuations.size());
        auto& continuation = enumeration_continuations[original.action.value];
        Need(!continuation || continuation == target_point);
        continuation = target_point;
      }
    }
  }
  std::pmr::vector<std::uint8_t> retained_returns(&scratch);
  if (native.view.retained_close_count && native.retained_returns.empty() && !f.original->notifications.empty()) {
    retained_returns.resize(f.iteration_closes.size());
    std::pmr::vector<std::optional<FlowPoint>> targets(tree.statements.size(), {}, &scratch);
    for (const auto& port : f.original->notifications) {
      Need(port.statement.value < targets.size() && port.notification.value < f.original_actions.size() &&
          f.original_actions[port.notification.value]);
      targets[port.statement.value] = f.original_actions[port.notification.value]->before;
    }
    for (std::size_t i = 0; i < native.view.closes.size(); ++i) {
      const auto* close = native.view.closes[i];
      if (!close || !close->requires_finalizer) continue;
      Need(i < native.closes.size() && native.closes[i] && native.closes[i]->value < targets.size());
      const auto statement = *native.closes[i];
      const auto& semantics = f.statement_semantics[statement.value];
      Need(semantics && semantics->abrupt && targets[statement.value]);
      const auto entry = ArcTarget(f, *semantics->abrupt, FlowCompletion::kJump);
      Need(entry.value < close_entries.size() && close_entries[entry.value]);
      const auto selected = *close_entries[entry.value];
      const auto& actual = f.iteration_closes[selected];
      Need(!retained_returns[selected] && actual.pending == PendingCompletionKind::kBreak &&
          actual.loop == native.statements[close->protocol.value] && actual.target == *targets[statement.value] &&
          (!bound_closes[i] || bound_closes[i] == selected));
      bound_closes[i] = selected;
      retained_returns[selected] = 1;
    }
  }
  if (!native.retained_returns.empty()) {
    retained_returns.resize(f.iteration_closes.size());
    for (const auto& returned : native.retained_returns) {
      const auto unit = returned.close.value;
      Need(unit < native.view.closes.size() && native.view.closes[unit] &&
          native.view.closes[unit]->requires_finalizer && unit < bound_closes.size());
      Need(unit < native.closes.size() && native.closes[unit] == returned.statement &&
          returned.statement.value < statement_actions.size() && returned.guard.value < f.statements.size() &&
          returned.cleanup.value < f.statement_semantics.size());
      const auto& action = statement_actions[returned.statement.value];
      Need(action && action->kind == OriginalStatementKind::kReturn && action->action.normal == f.terminal);
      // The source return represents the original close followed by a
      // retained return corridor. Its projected abrupt edge is a jump to the
      // iterator's break-close entry, even for a native single-pass iterator.
      const auto entry = ArcTarget(f, action->action.before, FlowCompletion::kJump);
      Need(entry.value < close_entries.size() && close_entries[entry.value]);
      const auto selected = *close_entries[entry.value];
      const auto& actual = f.iteration_closes[selected];
      const auto& cleanup = f.statement_semantics[returned.cleanup.value];
      const auto protocol = native.view.closes[unit]->protocol;
      Need(protocol.value < native.statements.size());
      Need(!retained_returns[selected] && actual.pending == PendingCompletionKind::kBreak &&
          actual.loop == native.statements[protocol.value] &&
          actual.target == f.statements[returned.guard.value] && cleanup && cleanup->normal_exit == f.terminal &&
          (!bound_closes[unit] || bound_closes[unit] == selected));
      bound_closes[unit] = selected;
      retained_returns[selected] = 1;
    }
  }
  const auto target_less = [&](const auto& a, const auto& b) { return a < b; };
  std::sort(break_targets.begin(), break_targets.end(), target_less);
  // A forward label can enter a close instead of following one. Two jumps
  // can carry the same original edge, only one of which leaves the iterator.
  // Index these uncommon exits once, by the actual abrupt arc and its
  // verified lexical continuation, without granting other breaks that target.
  bool indexed_entries = false;
  const auto enters_close = [&](std::uint32_t index) {
    if (indexed_entries) return enclosing_jumps[index] != 0;
    indexed_entries = true;
    enclosing_jumps.resize(f.iteration_closes.size());
    for (std::size_t i = 0; i < tree.statements.size(); ++i) {
      const auto& statement = tree.statements[i];
      const auto* jump = std::get_if<BreakStmt>(&statement.statement);
      if (!jump || jump->target.value >= tree.statements.size()) continue;
      const auto& block = tree.statements[jump->target.value];
      if (!std::holds_alternative<BlockStmt>(block.statement)) continue;
      Need(statement.origin.value < tree.origins.size() && block.origin.value < tree.origins.size());
      const auto* region = std::get_if<RegionOrigin>(&tree.origins[block.origin.value]);
      if (!region || !region->target || region->target->value >= native.view.closes.size()) continue;
      const auto* unit = native.view.closes[region->target->value];
      const auto* source = std::get_if<EdgeOrigin>(&tree.origins[statement.origin.value]);
      if (!unit || !source || source->edge != unit->edge || unit->pending.kind != PendingCompletionKind::kBreak ||
          unit->requires_finalizer || unit->transfer) continue;
      Need(unit->protocol.value < native.statements.size() && i < f.statement_semantics.size());
      const auto& action = f.statement_semantics[i];
      if (!action || !action->abrupt) continue;
      const auto entry = UniqueArcTarget(f, *action->abrupt, FlowCompletion::kJump);
      if (!entry || entry->value >= close_entries.size() || !close_entries[entry->value]) continue;
      const auto selected = *close_entries[entry->value];
      const auto& actual = f.iteration_closes[selected];
      if (actual.loop == native.statements[unit->protocol.value] && actual.target == scope_exit(jump->target) &&
          actual.pending == unit->pending.kind) enclosing_jumps[selected] = 1;
    }
    return enclosing_jumps[index] != 0;
  };
  for(std::uint32_t index=0; index<f.iteration_closes.size(); ++index){
    const auto& close=f.iteration_closes[index];
    Need(close.loop.value<f.iterations.size()&&f.iterations[close.loop.value]&&claimed[close.loop.value]);const auto& ports=*f.iterations[close.loop.value];
    const auto& syntax=std::get<ForOfStmt>(tree.statements[close.loop.value].statement);
    Need(close.await.has_value() == (syntax.mode == IteratorMode::kAsync));
    Need(close.guard_bypass.has_value()==(syntax.lowering==ForOfLowering::kArkInlineClose));
    if(!close.guard_bypass || close.pending==PendingCompletionKind::kThrow)Need(close.thrown==ports.thrown);
    if(certificate && close.pending!=PendingCompletionKind::kThrow && close.target.value<close_entries.size() && close_entries[close.target.value]) {
      const auto& next=f.iteration_closes[*close_entries[close.target.value]];
      Need(ports.enclosing && next.loop==*ports.enclosing && next.pending==close.pending);
    } else switch(close.pending){
      case PendingCompletionKind::kThrow:Need(close.target==ports.thrown);break;
      case PendingCompletionKind::kReturn:Need(close.target==f.terminal);break;
      case PendingCompletionKind::kBreak:
        Need((!enclosing_jumps.empty() && enclosing_jumps[index]) ||
            (!retained_returns.empty() && retained_returns[index]) || std::binary_search(break_targets.begin(), break_targets.end(),
            std::pair{close.loop, close.target}, target_less) || enters_close(index));
        break;
      case PendingCompletionKind::kContinue:
        Need((!enclosing_jumps.empty() && enclosing_jumps[index]) ||
            (certificate && ports.enclosing && f.iterations[ports.enclosing->value] &&
                close.target == f.iterations[ports.enclosing->value]->events[2].before));
        break;
      case PendingCompletionKind::kNormal:Need(false);break;
    }
    Close(f,close);
  }
  // Resolve original completion cuts backwards through the acyclic port
  // graph. A proved guard bypass performs zero native close events. The
  // independently replayed original edge qualifies that Throw transport.
  std::pmr::vector<std::optional<FlowPoint>> routes(&scratch);
  bool has_closed_dispatch = false;
  const auto terminal_target=[&](const CompletionTarget& destination)->FlowPoint {
    if(std::holds_alternative<CompletionCaller>(destination))return f.terminal;
    const auto target=std::get<ExceptionNodeId>(destination);
    Need(target.value<raw_blocks.size() && raw_blocks[target.value]);
    const auto block=*raw_blocks[target.value];Need(!native.view.close_blocks[block.value]);
    const auto mapped=FindOriginalPhase(f,block,ExceptionPhase::kCatch);Need(mapped);return *mapped;
  };
  const auto terminal=[&](const PendingCompletion& pending)->FlowPoint {
    Need(pending.kind==PendingCompletionKind::kThrow);
    return terminal_target(pending.target);
  };
  if(certificate) {
    routes.resize(certificate->qualified.size());
    Need(certificate->first_exit.size()==certificate->entries.size()+1 && certificate->order.size()==routes.size());
    const auto& forwarding=native.view.forwarding.blocks;
    Need(forwarding.empty() || forwarding.size()==raw.phases.size());
    for(auto it=certificate->order.rbegin();it!=certificate->order.rend();++it) {
      const auto id=*it;Need(id<routes.size());const auto& route=certificate->qualified[id];
      const auto* entry_index=std::get_if<CompletionEntryIndex>(&route.position);
      const CompletionPortEntry* entry=nullptr;
      if(entry_index) {
        Need(entry_index->value<certificate->entries.size());entry=&certificate->entries[entry_index->value];
        if(entry->original.pending.kind!=PendingCompletionKind::kThrow)continue;
        has_closed_dispatch |= entry->disposition == CompletionPortDisposition::kClosedThrow;
        if(route.executes) {
          Need(entry->protocol.value<native.statements.size());const auto statement=native.statements[entry->protocol.value];
          Need(f.iterations[statement.value]);const auto close=f.iterations[statement.value]->throw_close;
          Need(close<f.iteration_closes.size());routes[id]=f.iteration_closes[close].entry;continue;
        }
      } else {
        const auto block=std::get<WorkBlockId>(route.position);
        Need(!route.executes && block.value<raw.phases.size());
        if (forwarding.empty() || !forwarding[block.value]) {
          // Inert transport alone proves the VM's closed state. Only the
          // source ownership proof may erase a Catch; a retained handler is
          // the first real source destination even when it rethrows.
          if(raw.phases[block.value].phase==ExceptionPhase::kCatch)
            routes[id]=FindOriginalPhase(f,block,ExceptionPhase::kCatch);
          continue;
        }
      }
      std::optional<FlowPoint> destination;
      Need(route.count && route.first<=certificate->transitions.size() && route.count<=certificate->transitions.size()-route.first);
      for(auto p=route.first;p<route.first+route.count;++p) {
        const auto& transition=certificate->transitions[p];
        std::optional<FlowPoint> target;
        if (entry) {
          const auto index=transition.CloseExit();Need(index && *index<certificate->exits.size());
          const auto& exit=certificate->exits[*index];Need(exit.entry==entry_index->value);
          Need(exit.original.outcome.BypassesGuard() && exit.original.pending==entry->original.pending);
          if(!transition.next)target=terminal(exit.original.pending);
        } else if (!transition.next) {
          const auto block=std::get<WorkBlockId>(route.position);
          if (const auto* edge=std::get_if<CompletionEdge>(&transition.origin)) {
            Need(raw.phases[block.value].input==edge->source);
            const auto& original=raw.blocks[block.value];
            for(std::uint32_t i=0;i<original.edge_count;++i) {
              const auto& arc=raw.edges[original.first_edge.value+i];
              if(arc.successor!=edge->successor)continue;
              Need(arc.kind==FlowEdgeKind::kException && !target);
              target=terminal_target(raw.phases[arc.target.value].input);
            }
          } else {
            const auto* caller=std::get_if<CompletionCallerExit>(&transition.origin);
            Need(caller && raw.phases[block.value].input==caller->source);target=f.terminal;
          }
        }
        if(transition.next){Need(*transition.next<routes.size());target=routes[*transition.next];}
        Need(target);
        Need(!destination || destination==target);destination=target;
      }
      routes[id]=destination;
    }
    if (!relay_targets.empty()) {
      Need(relay_targets.size() == certificate->relay_gates.size());
      for (std::size_t i = 0; i < relay_targets.size(); ++i) {
        const auto root = certificate->relay_gates[i].root;
        Need(root < routes.size() && !certificate->qualified[root].executes);
        relay_targets[i] = routes[root];
      }
    }
    if (!forwarding_targets.empty()) {
      Need(forwarding_targets.size() == raw.exceptional_exits.size());
      for (const auto& item : certificate->forward_entries) {
        Need(item.original.source.value < raw_blocks.size() && raw_blocks[item.original.source.value]);
        const auto source = *raw_blocks[item.original.source.value];
        const auto& block = raw.blocks[source.value];
        for (std::size_t i = block.first_edge.value; i < std::size_t(block.first_edge.value) + block.edge_count; ++i) {
          const auto& arc = raw.edges[i];
          if (arc.successor != item.original.successor) continue;
          // A fresh throw can select several closed guards through one
          // transparent catch. Retain its fully qualified destination even
          // when none of the payload copies required a snapshot stage.
          const bool relay = !certificate->relay_gates.empty() && !forwarding.empty() &&
              !forwarding[source.value] && forwarding[arc.target.value] && !native.view.close_blocks[source.value];
          if (!relay && !native.view.exit_copies.ReplacesStage(EdgeId{static_cast<std::uint32_t>(i)})) continue;
          const auto op = raw.phases[source.value].operation;
          Need(arc.kind == FlowEdgeKind::kException && op && exits[op->value] && item.root < routes.size() &&
              routes[item.root] && !forwarding_targets[*exits[op->value]]);
          forwarding_targets[*exits[op->value]] = routes[item.root];
        }
      }
    }
  }
  // B's immutable entry-qualified ports must agree with the standard native
  // completion priority. A close-error identity is not the pending payload.
  std::pmr::vector<std::uint8_t> ark_claimed(&scratch);
  if(has_ark_close)ark_claimed.resize(f.iteration_closes.size());
  if (certificate && (has_ark_close || has_nested_yield_close)) {
    // A chain starts at an emitted action or the RETURN edge of a yield.
    // Bind subsequent closes to their original qualified entries through
    // each preserving outcome. Shared tails are checked once per state.
    struct Action {
      std::uint32_t close;
      PendingCompletionKind original;
      bool operator==(const Action&) const = default;
    };
    std::pmr::vector<std::optional<Action>> actions(routes.size(), {}, &scratch);
    ClosedThrowTargets closed_targets(f, *certificate, native.statements, close_entries, scratch);
    const auto bind = [&](std::uint32_t state, std::uint32_t close, PendingCompletionKind original) {
      Need(state < actions.size() && close < f.iteration_closes.size());
      Need(!actions[state] || *actions[state] == Action{close, original});
      actions[state] = Action{close, original};
    };
    for (std::size_t unit = 0; unit < native.view.closes.size(); ++unit) {
      const auto& local = native.view.closes[unit];
      if (!local || local->pending.kind == PendingCompletionKind::kThrow || !bound_closes[unit] ||
          (!has_ark_close && !nested_yield_close(unit))) continue;
      const auto entry = std::lower_bound(certificate->entries.begin(), certificate->entries.end(), local->entry,
          [&](const auto& item, CompletionEdge edge) { return item.original.edge < edge; });
      Need(entry != certificate->entries.end() && entry->original.edge == local->entry &&
          entry->protocol == local->protocol && entry->original.pending == local->pending);
      const auto root = certificate->roots[entry - certificate->entries.begin()];
      Need(root);
      Need(f.iteration_closes[*bound_closes[unit]].pending == EmittedPending(native.view, *local));
      bind(*root, *bound_closes[unit], local->pending.kind);
    }
    for (const auto id : certificate->order) {
      if (!actions[id]) continue;
      const auto& state = certificate->qualified[id];
      const auto* index = std::get_if<CompletionEntryIndex>(&state.position);
      Need(index && index->value < certificate->entries.size() && state.executes);
      const auto& entry = certificate->entries[index->value];
      const auto close_id = actions[id]->close;
      const auto& close = f.iteration_closes[close_id];
      Need(entry.protocol.value < native.statements.size() && close.loop == native.statements[entry.protocol.value] &&
          actions[id]->original == entry.original.pending.kind && close.pending != PendingCompletionKind::kThrow);
      if (close.guard_bypass) ark_claimed[close_id] = 1;
      for (auto e = state.first; e < state.first + state.count; ++e) {
        const auto& transition = certificate->transitions[e];
        const auto exit = transition.CloseExit();
        Need(exit && *exit < certificate->exits.size() && certificate->exits[*exit].entry == index->value);
        const auto& original = certificate->exits[*exit].original;
        const auto outcome = std::ranges::find(close.outcomes, original.outcome.kind, &FlowCloseOutcome::outcome);
        const auto expected = original.pending.kind == actions[id]->original ? close.pending : original.pending.kind;
        Need(outcome != close.outcomes.end() && outcome->completion == expected);
        Need(!ClosePriorityMismatch(entry.original.pending, original, close.guard_bypass
            ? CloseActivationProof::kArkInline : CloseActivationProof::kStandalone));
        Need(!transition.next || *transition.next < routes.size());
        if (original.pending.kind == PendingCompletionKind::kThrow) {
          const auto target = transition.next ? routes[*transition.next] : std::optional{terminal(original.pending)};
          Need(target && closed_targets.Resolve(outcome->target, state.closed, entry.protocol) == *target);
        } else {
          Need(outcome->target.value < close_entries.size());
          const auto next = close_entries[outcome->target.value];
          Need(next.has_value() == transition.next.has_value());
          if (next) {
            Need(f.iteration_closes[*next].pending == close.pending);
            bind(*transition.next, *next, actions[id]->original);
          }
        }
      }
    }
  }
  Need(native.view.throw_routes.empty() || native.view.throw_routes.size() == native.events.ports.size());
  const auto record_close_failure = [&](const ForOfClosePort& port, const FlowIterationClose* close) {
    if (port.outcome.pending.kind != PendingCompletionKind::kThrow) return;
    const auto* edge = std::get_if<CompletionEdge>(&port.outcome.exit);
    if (!edge || edge->source.value >= raw_blocks.size() || !raw_blocks[edge->source.value]) return;
    const auto block = *raw_blocks[edge->source.value];
    const auto* member = raw.CloseMemberAt(block);
    const auto operation = raw.phases[block.value].operation;
    if (!member || member->protocol != port.protocol ||
        !operation || operation->value >= exits.size() || !exits[operation->value]) return;
    const auto outcome_kind = port.outcome.outcome.kind;
    const bool rethrow = member->role == CloseMemberRole::kCompletion;
    if (!rethrow &&
        !(member->role == CloseMemberRole::kReturnRead && outcome_kind == CloseOutcomeKind::kGetterThrow) &&
        !(member->role == CloseMemberRole::kReturnCall && outcome_kind == CloseOutcomeKind::kCallThrow) &&
        !(member->role == CloseMemberRole::kResultCheck && outcome_kind == CloseOutcomeKind::kPrimitiveResult) &&
        !(member->role == CloseMemberRole::kReturnAwait && outcome_kind == CloseOutcomeKind::kAwaitReject)) return;
    const auto id = *exits[operation->value];
    const auto& original = raw.exceptional_exits[id];
    if (!original.handler) return;
    const auto target = FindOriginalPhase(f, original.handler->entry, ExceptionPhase::kCatch);
    if (!target) return;
    const auto& source = raw.blocks[block.value];
    for (std::uint32_t i = 0; i < source.edge_count; ++i) {
      const auto& arc = raw.edges[source.first_edge.value + i];
      if (arc.successor != edge->successor || arc.kind != FlowEdgeKind::kException ||
          arc.target != original.handler->entry) continue;
      // The checked close events cannot write a private source slot. Its
      // snapshot can use the close entry's reaching values.
      // For a pending throw the original payload wins. Otherwise the checked
      // native failure must deliver the replacement exception to this handler.
      const auto before = close && port.pending.kind == PendingCompletionKind::kThrow &&
          close->target == *target ? std::optional{close->entry} : std::nullopt;
      auto arrival = before;
      if (close && port.pending.kind != PendingCompletionKind::kThrow) {
        const auto outcome = std::ranges::find(close->outcomes, port.outcome.outcome.kind, &FlowCloseOutcome::outcome);
        if (outcome != close->outcomes.end() && outcome->completion == PendingCompletionKind::kThrow &&
            outcome->target == *target)
          arrival = close->entry;
        else if (close->await && close->await->outcome.outcome == port.outcome.outcome.kind &&
            close->await->outcome.target == *target)
          arrival = close->entry;
      }
      if (close_arrivals && close_arrivals->empty()) {
        close_arrivals->reserve(native.events.ports.size());
      }
      // An unresolved arrival must also be retained. The snapshot verifier
      // needs coverage across all arrivals, including through another close.
      if (close_arrivals) close_arrivals->push_back({id, arrival});
      if (!rethrow) return;
      auto& route = f.original_exceptions[id];
      if (!route)
        route = FlowIterationException{port.protocol, id, before, *target, FlowIterationFailureKind::kPrivate};
      else if (auto* known = std::get_if<FlowIterationException>(&*route);
          known && known->kind == FlowIterationFailureKind::kPrivate && known->before != before)
        known->before.reset();
      return;
    }
  };
  for (std::size_t i = 0; i < native.events.ports.size(); ++i) {
    const auto& port = native.events.ports[i];
    Need(port.protocol.value<native.loops.size()&&port.unit.value<native.view.closes.size()&&native.view.closes[port.unit.value]);
    const auto& original=*native.view.closes[port.unit.value];Need(original.protocol==port.protocol&&original.entry==port.entry&&original.pending==port.pending);
    const auto& loop=*f.iterations[native.statements[port.protocol.value].value];
    if (original.closed_return) {
      Need(certificate && port.pending.kind == PendingCompletionKind::kReturn &&
          port.outcome.outcome.BypassesGuard() && port.outcome.pending == original.pending &&
          std::holds_alternative<CompletionCaller>(original.pending.target));
      const auto entry = std::lower_bound(certificate->entries.begin(), certificate->entries.end(), original.entry,
          [&](const auto& item, CompletionEdge edge) { return item.original.edge < edge; });
      Need(entry != certificate->entries.end() && entry->original.edge == original.entry &&
          entry->disposition == CompletionPortDisposition::kClosedReturn && entry->closed_guard &&
          entry->protocol == port.protocol && entry->original.pending == original.pending);
      const auto index = static_cast<std::uint32_t>(entry - certificate->entries.begin());
      Need(index < certificate->roots.size() && certificate->roots[index] &&
          *certificate->roots[index] < certificate->qualified.size());
      const auto& route = certificate->qualified[*certificate->roots[index]];
      Need(route.position == CompletionPosition{CompletionEntryIndex{index}} && !route.executes &&
          route.first <= certificate->transitions.size() &&
          route.count <= certificate->transitions.size() - route.first);
      const auto first = certificate->transitions.begin() + route.first;
      const auto last = first + route.count;
      const auto found = std::lower_bound(first, last, port.outcome,
          [&](const auto& transition, const CloseOutcomeLeaving& outcome) {
            const auto exit = transition.CloseExit();
            Need(exit && *exit < certificate->exits.size() && certificate->exits[*exit].entry == index);
            return certificate->exits[*exit].original < outcome;
          });
      Need(found != last && !found->next);
      const auto exit = found->CloseExit();
      Need(exit && *exit < certificate->exits.size() && certificate->exits[*exit].entry == index &&
          certificate->exits[*exit].original == port.outcome);
      // An ordinary source Return outside native iterator bodies cannot
      // initiate another close. A Return still inside one needs its own
      // representation for the raw activation and any further live close.
      Need(port.unit.value < native.closes.size() && native.closes[port.unit.value]);
      const auto statement = *native.closes[port.unit.value];
      Need(statement.value < enclosing.size() && !enclosing[statement.value] &&
          statement.value < statement_actions.size());
      const auto& action = statement_actions[statement.value];
      Need(action && action->kind == OriginalStatementKind::kReturn && action->action.normal == f.terminal &&
          !action->action.exceptions.finalizer);
      Arc(f, action->action.before, f.terminal, FlowCompletion::kReturn);
      continue;
    }
    const FlowIterationClose* ark=nullptr;
    if(native.view.loops[port.protocol.value].lowering == ForOfLowering::kArkInlineClose) {
      Need(bound_closes[port.unit.value]);
      const auto index=*bound_closes[port.unit.value];
      ark=&f.iteration_closes[index];ark_claimed[index]=1;
      Need(ark->guard_bypass && ark->loop==loop.statement && ark->pending==EmittedPending(native.view, original));
    }
    const auto& out=port.outcome;
    Need(!ClosePriorityMismatch(port.pending,out,ark?CloseActivationProof::kArkInline:CloseActivationProof::kStandalone));
    if(ark && out.outcome.BypassesGuard()) {
      Need(out.pending==port.pending);
      if(port.pending.kind==PendingCompletionKind::kThrow) {
        Need(terminal(out.pending)==ark->target);
        record_close_failure(port, ark);
      }
      continue;
    }
    const bool verified_chain = certificate && (has_ark_close || has_nested_yield_close) &&
        bound_closes[port.unit.value] && (has_ark_close || nested_yield_close(port.unit.value)) &&
        port.pending.kind != PendingCompletionKind::kThrow;
    if(out.pending.kind==PendingCompletionKind::kThrow && !verified_chain) {
      const auto handler=ark?ark->thrown:loop.thrown;
      if(certificate) {
        const auto e=std::lower_bound(certificate->entries.begin(),certificate->entries.end(),original.entry,
            [&](const auto& entry,auto edge){return entry.original.edge<edge;});
        Need(e!=certificate->entries.end() && e->original.edge==original.entry && e->protocol==port.protocol && e->original.pending==port.pending);
        const auto index=static_cast<std::uint32_t>(e-certificate->entries.begin());
        const auto first=certificate->first_exit[index],last=certificate->first_exit[index+1];
        const auto p=std::lower_bound(certificate->exits.begin()+first,certificate->exits.begin()+last,out,
            [&](const auto& exit,const auto& value){return exit.original<value;});
        Need(p!=certificate->exits.begin()+last && p->original==out);
        Need(index<certificate->roots.size() && certificate->roots[index]);
        const auto root=*certificate->roots[index];Need(root<certificate->qualified.size());
        const auto& route=certificate->qualified[root];Need(route.position==CompletionPosition{CompletionEntryIndex{index}} && route.executes);
        const auto exit_id=static_cast<std::uint32_t>(p-certificate->exits.begin());
        const auto first_transition=certificate->transitions.begin()+route.first;
        const auto last_transition=first_transition+route.count;
        const auto transition=std::lower_bound(first_transition,last_transition,exit_id,
            [&](const auto& item,auto value){const auto close=item.CloseExit();Need(close);return *close<value;});
        if(transition==last_transition || transition->CloseExit()!=exit_id) {
          Need(out.outcome.BypassesGuard());
          record_close_failure(port, nullptr);
          continue; // The already-closed arm has no read/call/check event.
        }
        const auto target=transition->next?routes[*transition->next]:std::optional{terminal(out.pending)};
        Need(target && *target==handler);
      } else if (native.view.throw_routes.empty()) {
        Need(terminal(out.pending) == handler);
      } else {
        const auto& route = native.view.throw_routes[i]; Need(route);
        if (const auto block = route->handler) {
          Need(block->value < raw.phases.size() && raw.phases[block->value].phase == ExceptionPhase::kCatch);
          const auto mapped = FindOriginalPhase(f, *block, ExceptionPhase::kCatch);
          Need(mapped && *mapped == handler);
        } else Need(handler == f.terminal);
      }
    }
    if(port.pending.kind==PendingCompletionKind::kThrow){
      Need(out.pending==port.pending);
      const auto statement=native.statements[port.protocol.value];const auto& c=f.iteration_closes[f.iterations[statement.value]->throw_close];
      for(const auto& outcome:c.outcomes){Need(outcome.completion==PendingCompletionKind::kThrow&&outcome.payload==FlowClosePayload{FlowPendingPayload{c.entry}});}
      record_close_failure(port, ark ? ark : &c);
    } else {
      switch(out.outcome.kind){
      case CloseOutcomeKind::kSuccessObject:case CloseOutcomeKind::kMissingOrNullish:Need(out.pending==port.pending);break;
      case CloseOutcomeKind::kGetterThrow:case CloseOutcomeKind::kCallThrow:Need(out.outcome.exception&&out.pending.kind==PendingCompletionKind::kThrow&&out.pending.payload==*out.outcome.exception);break;
      case CloseOutcomeKind::kAwaitReject:
        Need(native.loops[port.protocol.value].await && out.outcome.exception &&
            out.pending.kind==PendingCompletionKind::kThrow && out.pending.payload==*out.outcome.exception);break;
      case CloseOutcomeKind::kPrimitiveResult:Need(out.pending.kind==PendingCompletionKind::kThrow);break;
      case CloseOutcomeKind::kGuardBypass:case CloseOutcomeKind::kUncheckedReturn:
      case CloseOutcomeKind::kUnproved:Need(false);
      }
      record_close_failure(port, ark);
    }
  }
  if (close_arrivals) {
    std::ranges::sort(*close_arrivals, [&](const auto& a, const auto& b) { return a < b; });
    const auto duplicates = std::ranges::unique(*close_arrivals, [&](const auto& a, const auto& b) {
      return a == b;
    });
    close_arrivals->erase(duplicates.begin(), duplicates.end());
  }
  for(std::uint32_t i=0;i<ark_claimed.size();++i) {
    const auto& close=f.iteration_closes[i];
    if (!close.guard_bypass || close.pending == PendingCompletionKind::kThrow || ark_claimed[i]) continue;
    // An enclosing control port may survive syntax layout after all of its
    // source arrivals were moved to verified native close actions. Count only
    // closes reachable even with every conservative completion enabled.
    Need(!topology.For(f).Dominates(f.entry, close.entry));
  }
  std::pmr::vector<std::uint8_t> commits(raw.operations.size(),0,&scratch),roots(native.loops.size(),0,&scratch);
  std::pmr::vector<std::optional<IteratorProtocolId>> binding_values(raw.values.size(),{},&scratch);
  for(const auto& commit:native.events.commits){
    const auto& d=commit.definition;Need(d.protocol.value<native.loops.size()&&d.operation.value<raw.operations.size()&&d.value.value<raw.values.size()&&d.value.value<native.input_values.size());
    Need(!commits[d.operation.value]);commits[d.operation.value]=1;
    Need(!binding_values[d.value.value] || binding_values[d.value.value]==d.protocol);
    binding_values[d.value.value]=d.protocol;
    const auto& loop=native.loops[d.protocol.value];const auto& op=raw.operations[d.operation.value];
    const auto* result=std::get_if<OpResult>(&raw.values[d.value.value].origin);
    Need(op.result==d.value&&result&&result->op==d.operation&&result->commit==commit.commit&&commit.commit.value<raw.phases.size());
    Need(native.input_values[d.value.value].value==d.original.value&&raw.phases[commit.commit.value].input==commit.original_commit);
    Need(raw.CanonicalValues()[d.value.value]==raw.CanonicalValues()[loop.key.value]);
    const auto& view=native.view.loops[d.protocol.value];const auto& success=raw.edges[view.success.value];const auto& exhausted=raw.edges[view.exhausted.value];
    Need(commit.success==CompletionEdge{raw.phases[success.source.value].input,success.successor}&&commit.exhausted==CompletionEdge{raw.phases[exhausted.source.value].input,exhausted.successor});
    Need(success.source==exhausted.source&&view.success!=view.exhausted);
    if(d.operation==loop.value)roots[d.protocol.value]=1;
    f.original_phases[commit.commit.value]=FlowIterationPhase{d.protocol,commit.commit,FlowIterationPhaseKind::kBindingCommit};
  }
  for(const auto root:roots){Need(root);}
  for(std::size_t v=0;v<binding_values.size();++v){Need(binding_values[v]==native.binding_values[v]);}
  for(const auto& phi:native.phis){Need(phi.protocol.value<native.loops.size()&&phi.phi.value<raw.values.size()&&phi.input.value<raw.uses.size()&&phi.edge.value<raw.edges.size());
    const auto& use = raw.uses[phi.input.value];
    const auto* edge = std::get_if<EdgeId>(use.Incoming());
    Need(use.life == ValueLife::kLive && std::get_if<ValueId>(&use.owner) &&
         std::get<ValueId>(use.owner) == phi.phi && std::get_if<ValueId>(&use.operand) &&
         std::get<ValueId>(use.operand) == phi.value && edge && *edge == phi.edge);
  }
  // Retain close phases as typed protocol correspondence. No interior Catch
  // or VM result lends a fabricated source point or expression to a consumer.
  for(std::uint32_t b=0;b<raw.phases.size();++b){if(!native.view.close_blocks[b])continue;
    const auto* close = raw.CloseMemberAt({b});
    Need(close && close->protocol.value < native.loops.size());
    const auto owner = close->protocol;
    handlers[b]=owner;f.original_phases[b]=FlowIterationPhase{owner,WorkBlockId{b}};
  }
  for(std::uint32_t e=0;e<raw.exceptional_exits.size();++e){const auto& exit=raw.exceptional_exits[e];if(!exit.handler)continue;
    if (f.original_exceptions[e] && std::holds_alternative<FlowExcludedYieldReturnTestFailure>(*f.original_exceptions[e])) continue;
    // A transparent rethrow still selects a close port on its own edge.
    // Share that destination with forwarding, which owns the payload proof.
    const bool rethrow = !native.view.forwarding.operations.empty() && native.view.forwarding.operations[exit.op.value];
    if (rethrow && (forwarding_targets.empty() || !handlers[exit.handler->entry.value])) continue;
    const auto member=native.operations[exit.op.value];
    const auto block=raw.operations[exit.op.value].block;
    auto owner=handlers[exit.handler->entry.value];
    const bool relay=certificate && !native.view.forwarding.exits.empty() && native.view.forwarding.exits[e];
    const auto* close = member && (owner || relay) ? raw.CloseMemberAt(block) : nullptr;
    // An inner iterator step may already have a verified source action
    // when the outer iterator's closed guard forwards its failure. Validate
    // that destination against the same qualified route as ordinary actions.
    const auto closed_target = [&]() -> std::optional<FlowPoint> {
      if (!owner || !has_closed_dispatch) return {};
      std::optional<FlowPoint> bypass;
      const auto& source = raw.blocks[block.value];
      for (std::uint32_t i = 0; i < source.edge_count; ++i) {
        const auto& edge = raw.edges[source.first_edge.value + i];
        if (edge.kind != FlowEdgeKind::kException || edge.target != exit.handler->entry) continue;
        const CompletionEdge key{raw.phases[block.value].input, edge.successor};
        const auto entry = std::lower_bound(certificate->entries.begin(), certificate->entries.end(), key,
            [&](const auto& item, CompletionEdge value) { return item.original.edge < value; });
        if (entry == certificate->entries.end() || entry->original.edge != key ||
            entry->disposition != CompletionPortDisposition::kClosedThrow) continue;
        const auto index = static_cast<std::size_t>(entry - certificate->entries.begin());
        Need(!bypass && entry->protocol == *owner && index < certificate->roots.size());
        const auto root = certificate->roots[index];
        Need(root && *root < routes.size() && routes[*root] && !certificate->qualified[*root].executes);
        bypass = routes[*root];
      }
      return bypass;
    };
    if (!rethrow && member && (owner || (relay && close))) {
      if (f.original_exceptions[e]) {
        if (const auto bypass = closed_target()) {
          const auto* step = std::get_if<FlowIterationException>(&*f.original_exceptions[e]);
          Need(step && step->kind == FlowIterationFailureKind::kStep && step->protocol == member->protocol &&
              step->original_exit == e && step->before && step->thrown == *bypass);
        }
        continue;
      }
      Need(close);
      const auto source_owner = close->protocol;
      if(!certificate)Need(source_owner==owner);
      Need(source_owner.value<native.statements.size());const auto source_statement=native.statements[source_owner.value];
      const auto& source_port=*f.iterations[source_statement.value];const auto& source_close=f.iteration_closes[source_port.throw_close];
      std::optional<FlowPoint> before;auto thrown=source_close.thrown;auto kind=FlowIterationFailureKind::kPrivate;
      switch(close->role){
        case CloseMemberRole::kReturnRead:before=source_close.read;thrown=source_close.getter_error;kind=FlowIterationFailureKind::kCloseRead;break;
        case CloseMemberRole::kReturnCall:before=source_close.call;thrown=source_close.call_error;kind=FlowIterationFailureKind::kCloseCall;break;
        case CloseMemberRole::kResultCheck:before=source_close.check;thrown=source_close.primitive;kind=FlowIterationFailureKind::kCloseCheck;break;
        case CloseMemberRole::kReturnAwait:
          Need(source_close.await);
          before=source_close.await->port.before;thrown=source_close.await->port.rejected;kind=FlowIterationFailureKind::kCloseAwait;break;
        case CloseMemberRole::kLexicalScopeExit:case CloseMemberRole::kUnproved:Need(false);break;
        case CloseMemberRole::kScalar:case CloseMemberRole::kCatch:case CloseMemberRole::kCompletion:case CloseMemberRole::kComparison:case CloseMemberRole::kInfeasible:break;
      }
      f.original_exceptions[e]=FlowIterationException{source_owner,e,before,thrown,kind};
    } else if(owner) {
      const auto statement=native.statements[owner->value];
      const auto& p=*f.iterations[statement.value];const auto& close=f.iteration_closes[p.throw_close];
      const auto bypass = closed_target();
      const auto thrown = bypass.value_or(close.entry);
      if (rethrow) {
        Need(!forwarding_targets[e]);
        forwarding_targets[e] = thrown;
        continue;
      }
      if (!RecoverForwardedExclusion(f, e, thrown)) {
        auto action=f.original_actions[exit.op.value];
        if(FindOriginalActionRegion(raw,exit.op)) {
          const auto id=*raw.action_region_members[exit.op.value];
          Need(id.value<f.original_regions.size() && f.original_regions[id.value]);
          const auto& native=*f.original_regions[id.value];
          action=FlowOriginalAction{native.before,native.normal,native.exceptions};
        }
        if (!action) action=FindClassMemberExceptionAction(f,exit.op);
        Need(action && action->exceptions.thrown==thrown && !action->exceptions.finalizer);
        if (bypass) f.original_exceptions[e] = FlowOriginalException{action->before, thrown};
        else f.original_exceptions[e] = FlowIterationException{*owner, e, action->before, thrown};
        f.original_exception_evaluations[e]=action->before;
      }
    }
  }
  for(const auto& exit:native.exits){
    Need(exit.loop<native.statements.size()&&exit.statement.value<tree.statements.size());
    const auto statement=native.statements[exit.loop];const auto& p=*f.iterations[statement.value];const auto& node=tree.statements[exit.statement.value];Need(node.origin==exit.origin);
    Need(f.statement_semantics[exit.statement.value]&&f.statement_semantics[exit.statement.value]->completion==FlowStatementCompletion::kJump);
    const bool continues=exit.kind==LoopTransferKind::kContinue;
    const auto from=f.statements[exit.statement.value];
    const auto parent=enclosing[exit.statement.value];
    auto target=p.events[2].before;
    if(continues) {
      const auto* jump=std::get_if<ContinueStmt>(&node.statement);Need(jump&&jump->target==statement);
      if(!certificate || parent==statement) {
        Arc(f,from,target,FlowCompletion::kJump);
        continue;
      }
    } else {
      const auto* jump=std::get_if<BreakStmt>(&node.statement);
      Need(jump);
      target=jump->target==statement?p.exit:scope_exit(jump->target);
    }
    const auto entry=ArcTarget(f,from,FlowCompletion::kJump);
    Need(entry.value<close_entries.size()&&close_entries[entry.value]);
    const auto close=*close_entries[entry.value];const auto& c=f.iteration_closes[close];
    const auto pending=continues?PendingCompletionKind::kContinue:PendingCompletionKind::kBreak;
    Need(c.pending==pending);
    if(!certificate) {
      Need(c.loop==statement && c.target==target && (c.guard_bypass || c.thrown==p.thrown));
      continue;
    }
    // The common chain closes each exited iterator in order. A continue to
    // an outer loop stops before that loop; a break closes its own target.
    Need(parent && c.loop==*parent);
    const auto& tail=tails[close];Need(tail && tail->target==target);
    if(continues)Need(f.iterations[tail->loop.value]->enclosing==statement);
    else Need(tail->loop==statement);
  }
  // The binding is available before PutValue, not merely after a successful
  // assignment. Proven initialization also closes the possible TDZ failure.
  {
    auto result = AnalyzeFlowInitializations(f, writes);
    if (const auto* error = std::get_if<TreeStructureError>(&result)) throw *error;
    const auto& initialized = std::get<FlowInitializations>(result);
    for (const auto w : writes) {
      Need(initialized.Completed(w.binding, w.point));
      auto& event = f.events[w.point.value];
      Need(event.kind == FlowEventKind::kEnumerationBind && event.effects &&
          event.effects->normal == LanguageEffect::kLexicalWrite && event.effects->before_throw == LanguageEffect::kNone);
      // Keep the write observable. Its exact initialized mutable binding
      // cannot throw, independently of the iterator's callbacks and close.
      event.effects->exceptional = WritableRecoveryBinding(tree, w.binding)
          ? ExceptionalCompletion::kImpossible : ExceptionalCompletion::kMayThrow;
    }
    for (const auto& input : native.inputs) {
      Need(input.protocol.value < native.statements.size() && input.use.value < raw.uses.size() &&
          input.expression.value < f.actions.size());
      const auto statement = native.statements[input.protocol.value];
      const auto& syntax = std::get<ForOfStmt>(tree.statements[statement.value].statement);
      const auto& ports = *f.iterations[statement.value];
      const auto& action = f.actions[input.expression.value];
      Need(action && f.events[action->before.value].kind == FlowEventKind::kRead &&
          f.events[action->before.value].read == syntax.target);
      if (initialized.order.Tree().nodes[action->before.value].begin)
        Need(initialized.order.Dominates(ports.commit, action->before));
    }
  }
  // The initialization proof establishes this protocol's accesses only.
  // Subsequent forwarding and staging checks must receive its released bytes.
}
} // namespace abcd::source

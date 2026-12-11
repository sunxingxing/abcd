// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_rest_plan.h"
#include "effect_order.h"
#include "../analysis/value_edits.h"
#include <algorithm>
#include <bit>
#include <array>
#include <limits>
#include <tuple>
namespace abcd::source {
namespace {
using namespace analysis;
constexpr auto kProof=TreeStructureError::kUnsupportedSyntax;
constexpr std::uint8_t kNonNullish = 3;
ValueOperand Canonical(const EvaluationPlan& p,ValueOperand v){if(auto* id=std::get_if<ValueId>(&v);id&&!p.aliases.empty())*id=p.aliases[id->value];return v;}
ValueOperand Input(const ValueProgram& g,const EvaluationPlan& p,OpId op,std::uint32_t n){const auto& o=g.ops[op.value];RequireTree(n<o.use_count,kProof);return Canonical(p,g.uses[o.first_use.value+n].operand);}
bool Same(ValueOperand a,ValueOperand b){if(a.index()!=b.index())return false;return std::visit([&](const auto& v){using T=std::decay_t<decltype(v)>;if constexpr(std::is_same_v<T,SpecialValue>)return v==std::get<T>(b);else return v.value==std::get<T>(b).value;},a);}
std::optional<abc::PoolIndex> String(const ValueProgram& g,ValueOperand v){if(const auto* id=std::get_if<ValueId>(&v))if(const auto* r=std::get_if<OpResult>(&g.values[id->value].origin))if(const auto* text=std::get_if<ValueString>(&g.ops[r->op.value].operation))if(text->kind==PoolTextKind::kString)return text->string;return {};}
using RestKey = std::variant<abc::PoolIndex, ValueId>;
std::optional<RestKey> ExclusionKey(const ValueProgram& graph, ValueOperand operand) {
  if (const auto name = String(graph, operand)) return RestKey{*name};
  if (const auto* value = std::get_if<ValueId>(&operand)) return RestKey{*value};
  return {};
}
std::optional<RestKey> RestReadKey(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  const auto& op = graph.ops[id.value];
  if (!op.result || op.life != ValueLife::kLive) return {};
  if (const auto* named = std::get_if<ValueNamedRead>(&op.operation)) {
    if (named->lookup == PropertyLookup::kObject) return RestKey{named->name};
  } else if (const auto* computed = std::get_if<ValuePropertyRead>(&op.operation)) {
    if (computed->lookup != PropertyLookup::kObject) return {};
    const auto key = Input(graph, plan, id, 1);
    const auto* value = std::get_if<ValueId>(&key);
    if (value && graph.values[value->value].domain.IsString()) return ExclusionKey(graph, key);
  }
  return {};
}
std::optional<SpecialValue> Special(const ValueProgram& g,const EvaluationPlan& p,ValueOperand v){
  if(const auto* s=std::get_if<SpecialValue>(&v))return *s;
  if(const auto* id=std::get_if<ValueId>(&v))if(const auto* r=std::get_if<OpResult>(&g.values[id->value].origin)) {
    const auto& o=g.ops[r->op.value];if(std::holds_alternative<ValueCopy>(o.operation)&&o.use_count==1)if(const auto* s=std::get_if<SpecialValue>(&g.uses[o.first_use.value].operand))return *s;
  }
  return {};
}
struct Fact {ValueId source;std::uint8_t mask=0;};
// A guard edge contributes its fact to the target's subtree only when
// every path into that subtree crosses the edge. Exceptional arcs remain.
std::vector<std::uint8_t> NonNull(const ValueProgram& g, const EvaluationPlan& p,
    const DominatorTree& dom, TreeCheckBudget& b) {
  const auto n=g.blocks.size(), e=g.edges.size();
  const auto require = [](DominatorError error) {
    throw error == DominatorError::kWorkLimit ? TreeStructureError::kWorkLimit :
        error == DominatorError::kResourceLimit ? TreeStructureError::kResourceLimit : kProof;
  };
  auto indexed=BuildValueEdgeDominance(g, dom, {}, {b.Remaining().bytes,b.Remaining().work});
  if(const auto* error=std::get_if<DominatorError>(&indexed)) require(*error);
  const auto& edge_order=std::get<EdgeDominance>(indexed);
  b.Admit(edge_order.allocated_bytes,1);b.Step(edge_order.work);
  std::vector<Fact> facts; b.Array(facts,e);
  for(std::uint32_t i=0;i<e;++i){b.Step();const auto& edge=g.edges[i];const auto& block=g.blocks[edge.source.value];if((g.phases.empty()&&!block.op_count)||(edge.kind!=FlowEdgeKind::kTaken&&edge.kind!=FlowEdgeKind::kFallthrough))continue;
    OpId id{};
    if(!g.phases.empty()) {
      const auto& phase=g.phases[edge.source.value];
      if(phase.phase!=ExceptionPhase::kCommit||!phase.operation)continue;
      id=*phase.operation;
    } else id={block.first_op.value+block.op_count-1};
    const auto* branch=std::get_if<ValueBranch>(&g.ops[id.value].operation);if(!branch)continue;
    bool positive=edge.kind==FlowEdgeKind::kTaken;
    switch(branch->predicate){case UnaryOperator::kToBoolean:case UnaryOperator::kTrueOrNonzeroNumber:break;case UnaryOperator::kLogicalNot:case UnaryOperator::kFalseOrZero:positive=!positive;break;default:continue;}
    auto value=Input(g,p,id,0);const auto* v=std::get_if<ValueId>(&value);if(!v)continue;const auto* result=std::get_if<OpResult>(&g.values[v->value].origin);if(!result)continue;
    const auto& test=g.ops[result->op.value];const auto* equal=std::get_if<ValueBinary>(&test.operation);if(!equal)continue;
    bool strict=false;switch(equal->op){case BinaryOperator::kStrictEqual:strict=true;break;case BinaryOperator::kEqual:break;case BinaryOperator::kStrictNotEqual:strict=true;positive=!positive;break;case BinaryOperator::kNotEqual:positive=!positive;break;default:continue;}
    if(positive)continue;auto left=Input(g,p,result->op,0),right=Input(g,p,result->op,1);auto constant=Special(g,p,right);if(!constant){std::swap(left,right);constant=Special(g,p,right);}if(!constant)continue;
    const auto* source=std::get_if<ValueId>(&left);if(!source)continue;std::uint8_t mask=0;if(*constant==SpecialValue::kNull)mask=strict?1:3;if(*constant==SpecialValue::kUndefined)mask=strict?2:3;if(mask)facts[i]={*source,mask};
  }
  // Sort entry/leave events by dominator interval; rollback facts on leaving.
  struct Event{std::uint32_t at;bool leave;Fact fact;};std::vector<Event> events;b.Array(events,2*e);std::size_t count=0;
  for(std::uint32_t i=0;i<e;++i) if(facts[i].mask) {
    b.Step();
    const auto& edge=g.edges[i];
    const BlockId target{edge.target.value};
    const DominatorEdge identity{{edge.source.value}, i-g.blocks[edge.source.value].first_edge.value};
    if(!edge_order.Dominates(dom,identity,target,target)) continue;
    const auto& node=dom.nodes[target.value];
    events[count++]={node.begin,false,facts[i]};events[count++]={node.end,true,facts[i]};
  }
  events.resize(count);
  std::sort(events.begin(),events.end(),[&](const Event& a,const Event& c){b.Step();if(a.at!=c.at)return a.at<c.at;return a.leave>c.leave;});
  std::vector<std::array<std::uint32_t,2>> active;b.Array(active,g.values.size());std::vector<std::uint32_t> ordered;b.Array(ordered,n);for(std::uint32_t i=0;i<n;++i)ordered[i]=i;std::sort(ordered.begin(),ordered.end(),[&](auto a,auto c){b.Step();return dom.nodes[a].begin<dom.nodes[c].begin;});
  std::vector<std::uint8_t> result;b.Array(result,g.ops.size());std::size_t at=0;
  for(const auto block:ordered){b.Step();const auto entry=dom.nodes[block].begin;while(at<events.size()&&events[at].at<=entry){b.Step();const auto& event=events[at++];for(unsigned bit=0;bit<2;++bit)if(event.fact.mask&(1U<<bit)){auto& x=active[event.fact.source.value][bit];if(event.leave){RequireTree(x>0,kProof);--x;}else ++x;}}
    const auto& body=g.blocks[block];for(std::uint32_t i=0;i<body.op_count;++i){b.Step();OpId op{body.first_op.value+i};const auto& operation=g.ops[op.value];if(operation.life!=ValueLife::kLive||(!std::holds_alternative<ValueObjectRest>(operation.operation)&&!std::holds_alternative<ValueNamedRead>(operation.operation)&&!std::holds_alternative<ValuePropertyRead>(operation.operation)))continue;auto input=Input(g,p,op,0);if(const auto* source=std::get_if<ValueId>(&input)){const auto domain=g.values[source->value].domain;const auto intrinsic=(domain.IsString()||domain.IsNumber()||domain.IsBoolean())?3:domain.IsDefined()?2:0;result[op.value]=intrinsic|(active[source->value][0]?1:0)|(active[source->value][1]?2:0);}}
  }
  return result;
}

bool BeforeUse(const ValueProgram& graph, const EffectOrder& order, OpId operation,
    const OperandUse& use) {
  if (const auto* consumer = std::get_if<OpId>(&use.owner)) {
    const auto& at = graph.ops[consumer->value];
    return order.Before(graph, operation, at.block, at.order);
  }
  const auto* incoming = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
  if (!incoming) return false;
  const auto& edge = graph.edges[incoming->value];
  return edge.kind != FlowEdgeKind::kException &&
      order.Before(graph, operation, edge.source, std::numeric_limits<std::uint32_t>::max());
}

// A delayed write may be crossed by the native pattern only while the cell
// is private. The family provides direct accesses and descendant demands.
// Endpoints in the existing dominator order cover the complete observer set.
class RestCellObservers {
 public:
  RestCellObservers(const ValueProgram& graph, const EvaluationPlan& plan,
      const EffectOrder& order, TreeCheckBudget& budget)
      : graph_(graph), plan_(plan), order_(order), budget_(budget) {}

  bool MayDelay(OpId store, OpId copy) {
    const auto& op = graph_.ops[store.value];
    const auto effects = LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead;
    if (!plan_.cells || plan_.cell_coverage != EvaluationPlan::CellCoverage::kFamily ||
        !std::holds_alternative<ValueLexicalStore>(op.operation) || op.normal != effects ||
        op.before_throw != LanguageEffect::kNone || op.exceptional != ExceptionalCompletion::kImpossible)
      return false;
    const auto& cells = plan_.cells->cells;
    const auto cell = cells.operations[store.value];
    if (!cell || !std::holds_alternative<AllocatedCell>(cells.cells[cell->value].storage)) return false;
    if (observers_.empty()) Index(cells);
    const auto& sites = observers_[cell->value];
    // A captured closure from an earlier execution may still hold this cell.
    // Cyclic graphs need a per-activation capture proof before delaying.
    if (sites.captured && order_->Dominators().entry_reaches_cycle) return false;
    const auto follows_copy = [&](OpId observer) {
      const auto& use = graph_.ops[observer.value];
      return order_.Before(graph_, copy, use.block, use.order);
    };
    return !sites.first || (follows_copy(*sites.first) && follows_copy(*sites.last));
  }

 private:
  struct Observers { std::optional<OpId> first, last; bool captured = false; };

  void Index(const CellPlan& cells) {
    budget_.Array(observers_, cells.cells.size());
    const auto position = [&](OpId id) {
      const auto& op = graph_.ops[id.value];
      return std::pair{order_->Dominators().nodes[op.block.value].begin, op.order};
    };
    const auto observe = [&](CellId cell, OpId id, bool captured) {
      budget_.Step();
      auto& sites = observers_[cell.value];
      if (!sites.first || position(id) < position(*sites.first)) sites.first = id;
      if (!sites.last || position(*sites.last) < position(id)) sites.last = id;
      sites.captured |= captured;
    };
    for (std::uint32_t i = 0; i < cells.cells.size(); ++i) {
      budget_.Step();
      const auto& cell = cells.cells[i];
      for (const auto& access : std::span(cells.accesses).subspan(cell.first, cell.count)) {
        budget_.Step();
        if (access.kind == CellAccessKind::kLoad) observe({i}, access.operation, false);
      }
    }
    for (const auto& function : plan_.functions) {
      budget_.Step();
      for (const auto cell : function.captures) observe(cell, function.creation, true);
    }
    for (const auto& demand : cells.demands) {
      budget_.Step(std::numeric_limits<std::uint32_t>::digits + std::bit_width(cells.cells.size()));
      const auto cell = FindDemandCell(graph_, *plan_.cells->environments, cells, demand);
      RequireTree(cell.has_value(), kProof);
      observe(*cell, demand.creation, true);
    }
  }

  const ValueProgram& graph_;
  const EvaluationPlan& plan_;
  const EffectOrder& order_;
  TreeCheckBudget& budget_;
  std::vector<Observers> observers_;
};
}
namespace {
void RetainObjectRestOperands(const ValueProgram& graph, const EvaluationPlan& plan,
    const EffectOrder& order, ObjectRestPlan& rest, TreeCheckBudget& budget) {
  const auto retain = [&](OpId id) {
    auto& placement = rest.placements[id.value];
    if (placement == ObjectRestPlacement::kOrdinary) placement = ObjectRestPlacement::kSnapshot;
  };
  std::size_t unresolved_count = 0;
  for (const auto& entry : rest.entries) {
    budget.Step();
    rest.placements[entry.copy.value] = ObjectRestPlacement::kTarget;
    // Exclusion operands were evaluated before the copy. Preserve their
    // producers even when the empty-pattern sentinel ignores the list.
    const auto& copy = graph.ops[entry.copy.value];
    for (std::uint32_t key = 1; key < copy.use_count; ++key) {
      budget.Step();
      const auto operand = Input(graph, plan, entry.copy, key);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value) continue;
      if (const auto* producer = std::get_if<OpResult>(&graph.values[value->value].origin))
        retain(producer->op);
    }
    if (entry.NeedsFieldSelection()) unresolved_count += entry.fields.size();
  }
  if (!unresolved_count) return;
  // The tree proof identifies the exact Gets for defaulted fields. Preserve
  // only reads that could satisfy its existing source, key and non-null
  // checks and have completed before a matching copy. In dominator order
  // the first later copy for that key suffices to test the read's subtree.
  using SourceKey = std::pair<ValueId, RestKey>;
  using Position = std::pair<std::uint32_t, std::optional<std::uint32_t>>;
  struct DeferredCopy {
    SourceKey key;
    Position position;
    OpId copy;
  };
  const auto& dominance = order->Dominators().nodes;
  std::vector<DeferredCopy> unresolved;
  budget.Array(unresolved, unresolved_count);
  std::size_t next = 0;
  for (const auto& entry : rest.entries) {
    budget.Step();
    if (!entry.NeedsFieldSelection()) continue;
    const auto& copy = graph.ops[entry.copy.value];
    const Position position{dominance[copy.block.value].begin, copy.order};
    for (const auto& field : entry.fields) {
      budget.Step();
      if (const auto key = ExclusionKey(graph, field.key))
        unresolved[next++] = {{entry.source, *key}, position, entry.copy};
    }
  }
  unresolved.resize(next);
  const auto less = [&](const DeferredCopy& left, const DeferredCopy& right) {
    budget.Step();
    return std::tie(left.key, left.position) < std::tie(right.key, right.position);
  };
  std::ranges::sort(unresolved, less);
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step();
    if (rest.nonnull[i] != kNonNullish) continue;
    const auto key = RestReadKey(graph, plan, {i});
    if (!key) continue;
    const auto operand = Input(graph, plan, {i}, 0);
    const auto* source = std::get_if<ValueId>(&operand);
    if (!source) continue;
    const auto& read = graph.ops[i];
    const auto completed = order->completions.empty() ? std::optional{read.block} : order->completions[i];
    if (!completed) continue;
    const SourceKey read_key{*source, *key};
    const Position position{dominance[completed->value].begin,
        *completed == read.block ? std::optional{read.order} : std::nullopt};
    const auto at = std::ranges::upper_bound(unresolved, DeferredCopy{read_key, position, {}}, less);
    if (at == unresolved.end() || at->key != read_key) continue;
    const auto& copy = graph.ops[at->copy.value];
    if (order.Before(graph, {i}, copy.block, copy.order)) retain({i});
  }
  const auto bytes = unresolved.capacity() * sizeof(DeferredCopy);
  std::vector<DeferredCopy>{}.swap(unresolved);
  budget.Release(bytes);
}
}  // namespace
void PinObjectRests(const EvaluationPlan& plan, std::span<std::uint8_t> pinned,
    TreeCheckBudget& budget) {
  if (!plan.object_rest) return;
  const auto& placements = plan.object_rest->placements;
  for (std::size_t i = 0; i < placements.size(); ++i) {
    budget.Step();
    pinned[i] |= placements[i] != ObjectRestPlacement::kOrdinary;
  }
}
bool MatchesObjectRestRead(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId operation, ValueOperand source, ValueOperand key) {
  const auto exclusion = ExclusionKey(graph, key);
  const auto read = RestReadKey(graph, plan, operation);
  return exclusion && read == exclusion && Same(Input(graph, plan, operation, 0), source);
}
ObjectRestPlan BuildObjectRests(const ValueProgram& g,const EvaluationPlan& p,TreeCheckBudget& b){
  ObjectRestPlan result;std::size_t count=0;for(const auto& op:g.ops){b.Step();count+=op.life==ValueLife::kLive&&std::holds_alternative<ValueObjectRest>(op.operation);}if(!count)return result;
  b.Array(result.entries, count);
  auto built = BuildEffectOrder(g, b.Remaining());
  if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
    if (*error == ValueAvailabilityError::kWorkLimit) throw TreeStructureError::kWorkLimit;
    if (*error == ValueAvailabilityError::kResourceLimit) throw TreeStructureError::kResourceLimit;
    throw kProof;
  }
  const auto order = std::get<EffectOrder>(std::move(built));
  b.Admit(order.allocated_bytes, 1);
  b.Step(order.work);
  b.Release(order.allocated_bytes - order.RetainedBytes());
  auto nonnull = NonNull(g, p, order->Dominators(), b);
  RestCellObservers cell_observers(g, p, order, b);
  std::vector<ObjectRestPlacement> owned;b.Array(owned,g.ops.size());std::size_t next=0;
  std::vector<std::optional<UseId>> heads,links;b.Array(heads,g.values.size());b.Array(links,g.uses.size());
  for(std::uint32_t u=0;u<g.uses.size();++u){b.Step();const auto& use=g.uses[u];if(use.life!=ValueLife::kLive)continue;const auto input=Canonical(p,use.operand);const auto* value=std::get_if<ValueId>(&input);if(!value)continue;if(const auto* owner=std::get_if<OpId>(&use.owner);owner&&(p.operations[owner->value].kind==EvaluationKind::kAlias||p.operations[owner->value].kind==EvaluationKind::kElidedPure))continue;links[u]=heads[value->value];heads[value->value]=UseId{u};}

  std::vector<std::optional<ValueHandler>> handlers;b.Array(handlers,g.ops.size());
  std::vector<std::uint8_t> exits;b.Array(exits,g.ops.size());
  for(const auto& exit:g.exceptional_exits){b.Step();RequireTree(exit.op.value<exits.size()&&!exits[exit.op.value]++,kProof);handlers[exit.op.value]=exit.handler;}

  bool deferred = false;
  for(std::uint32_t i=0;i<g.ops.size();++i){b.Step();const auto& op=g.ops[i];const auto* rest=std::get_if<ValueObjectRest>(&op.operation);if(!rest||op.life!=ValueLife::kLive)continue;RequireTree(nonnull[i]==3&&exits[i],kProof);auto source=Input(g,p,{i},0);const auto* id=std::get_if<ValueId>(&source);RequireTree(id,kProof);auto& entry=result.entries[next++];entry.copy={i};entry.source=*id;
    const bool empty=rest->keys&&Special(g,p,Input(g,p,{i},1))==SpecialValue::kUndefined;b.Array(entry.fields,empty?0:rest->keys);OpId cursor{i};
    bool contiguous = true;
    for(std::size_t k=entry.fields.size();k>0;--k){
      auto previous=std::get_if<OpId>(&order->before[cursor.value]);
      while (previous && !handlers[i] && order->after[previous->value] == cursor &&
          cell_observers.MayDelay(*previous, entry.copy)) {
        b.Step();
        entry.at_first_read = true;
        cursor = *previous;
        previous = std::get_if<OpId>(&order->before[cursor.value]);
      }
      b.Step();
      if (!previous && std::holds_alternative<EffectJoin>(order->before[cursor.value])) {
        // Let the independently verified selection show where the Gets occur.
        // Discard the tentative backwards walk. All fields must be proved
        // together by the same checked source sequence before printing.
        // The tentative stores and early reads belong to the source-level
        // field sequence now. Recheck their actual destinations and order
        // there instead of carrying a placement from the incomplete walk.
        entry.at_first_read = false;
        for (std::uint32_t field = 0; field < entry.fields.size(); ++field) {
          b.Step();
          if (const auto read = entry.fields[field].read) owned[read->value] = ObjectRestPlacement::kOrdinary;
          entry.fields[field] = {std::nullopt, Input(g, p, entry.copy, field + 1)};
        }
        deferred = true;
        break;
      }
      RequireTree(previous && owned[previous->value] == ObjectRestPlacement::kOrdinary, kProof);
      contiguous &= order->after[previous->value] == cursor;
      cursor = *previous;
      const auto& read = g.ops[cursor.value];
      const auto key = Input(g, p, entry.copy, static_cast<std::uint32_t>(k));
      RequireTree(nonnull[cursor.value] == 3 && MatchesObjectRestRead(g, p, cursor, source, key), kProof);
      RequireTree(order->after[cursor.value].has_value()&&exits[cursor.value]&&handlers[cursor.value]==handlers[i],kProof);
      for (auto use = heads[std::get<ValueId>(Canonical(p, *read.result)).value]; use; use = links[use->value]) {
        b.Step();
        const auto& occurrence = g.uses[use->value];
        if (BeforeUse(g, order, {i}, occurrence)) continue;
        RequireTree(BeforeUse(g, order, cursor, occurrence), kProof);
        entry.at_first_read = true;
      }
      entry.fields[k-1]={cursor,key};owned[cursor.value]=ObjectRestPlacement::kTarget;
    }
    if (entry.at_first_read) {
      // The pattern can precede pure computations and private stores only
      // when every normal route reaches the same next operation and no
      // handler can observe an earlier throw. Computed keys must already exist.
      RequireTree(!handlers[i] && contiguous, kProof);
      const auto& anchor = g.ops[entry.fields.front().read->value];
      for (std::size_t k = 0; k < entry.fields.size(); ++k) {
        b.Step();
        const auto& field = entry.fields[k];
        if (std::holds_alternative<ValuePropertyRead>(g.ops[field.read->value].operation)) {
          const auto* key = std::get_if<ValueId>(&field.key);
          RequireTree(key && ValueAvailableAt(g, order->Dominators(), *key, anchor.block, anchor.order), kProof);
        }
      }
    }
  }
  result.placements = std::move(owned);
  if (deferred) result.nonnull = std::move(nonnull);
  RetainObjectRestOperands(g, p, order, result, b);
  result.allocated_bytes = result.placements.capacity() * sizeof(ObjectRestPlacement) +
      result.nonnull.capacity() + result.entries.capacity() * sizeof(ObjectRestEntry);
  for (const auto& entry : result.entries) {
    b.Step();
    result.allocated_bytes += entry.fields.capacity() * sizeof(ObjectRestField);
  }
  return result;
}
bool VerifyObjectRests(const ValueProgram& graph, const EvaluationPlan& evaluation,
                       const ObjectRestPlan& proposed, TreeCheckBudget& budget) {
  const auto actual = BuildObjectRests(graph, evaluation, budget);
  budget.Step(actual.placements.size() + actual.nonnull.size());
  if (actual.entries.size() != proposed.entries.size() ||
      actual.placements != proposed.placements || actual.nonnull != proposed.nonnull)
    return false;
  for (std::size_t i = 0; i < actual.entries.size(); ++i) {
    budget.Step();
    const auto& expected = actual.entries[i];
    const auto& entry = proposed.entries[i];
    if (expected.copy != entry.copy || expected.source != entry.source ||
        expected.at_first_read != entry.at_first_read ||
        expected.fields.size() != entry.fields.size())
      return false;
    for (std::size_t k = 0; k < expected.fields.size(); ++k) {
      budget.Step();
      const auto& field = expected.fields[k];
      const auto& candidate = entry.fields[k];
      if (field.read != candidate.read || !Same(field.key, candidate.key))
        return false;
    }
  }
  return true;
}
}

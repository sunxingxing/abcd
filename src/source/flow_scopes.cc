// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_scopes.h"
#include "recovery_flow.h"
#include "recovery_scratch.h"
#include <limits>
namespace abcd::source {
namespace {
bool Contains(const FlowScopeRegion& region, ScopePosition position) {
  return region.first <= position && position < region.last;
}
}
FlowUnitPresence FlowScopes::Presence(ScopeId unit,FlowPoint point,FlowScopePhase phase) const {
  if(point.value>=events.size())return FlowUnitPresence::kUnmodeled;
  const auto& context=phase==FlowScopePhase::kBefore?events[point.value].before:events[point.value].after;
  return std::visit([&](const auto& scope) {
    using T=std::decay_t<decltype(scope)>;
    if constexpr(std::is_same_v<T,CompletionOnlyScope>)return FlowUnitPresence::kCompletionOnly;
    else if constexpr(std::is_same_v<T,IncomingScope>)return FlowUnitPresence::kInactive;
    else if constexpr(std::is_same_v<T,UnmodeledScope>)return FlowUnitPresence::kUnmodeled;
    else {
      static_assert(std::is_same_v<T,ScopeId>||std::is_same_v<T,EnclosingScope>);
      const auto active=[&]{if constexpr(std::is_same_v<T,ScopeId>)return scope;else return scope.scope;}();
      const auto regions=Regions();
      if(unit.value>=regions.size()||active.value>=regions.size())return FlowUnitPresence::kUnmodeled;
      const auto& region=regions[unit.value];const auto& nested=regions[active.value];
      if(Contains(region, nested.first))return FlowUnitPresence::kActive;
      if constexpr(std::is_same_v<T,EnclosingScope>)return FlowUnitPresence::kUnmodeled;
      else return FlowUnitPresence::kInactive;
    }
  },context);
}
FlowUnitTransfer FlowScopes::Transfer(ScopeId unit,FlowPoint from,FlowPoint to) const {
  // Straight-line edges usually stay in one concrete lexical context.
  // Check the scope interval once. Equal contexts do not by themselves
  // establish that the queried unit is active.
  if (from.value < events.size() && to.value < events.size()) {
    const auto* after = std::get_if<ScopeId>(&events[from.value].after);
    const auto* before = std::get_if<ScopeId>(&events[to.value].before);
    if (after && before && *after == *before) {
      const auto regions = Regions();
      if (unit.value >= regions.size() || after->value >= regions.size())
        return FlowUnitTransfer::kUnmodeled;
      return Contains(regions[unit.value], regions[after->value].first)
          ? FlowUnitTransfer::kPreserved : FlowUnitTransfer::kEnded;
    }
  }
  const auto prior=Presence(unit,from,FlowScopePhase::kAfter),next=Presence(unit,to,FlowScopePhase::kBefore);
  if(prior==FlowUnitPresence::kInactive||next==FlowUnitPresence::kInactive)return FlowUnitTransfer::kEnded;
  if(prior==FlowUnitPresence::kActive&&next==FlowUnitPresence::kActive)return FlowUnitTransfer::kPreserved;
  if(prior==FlowUnitPresence::kCompletionOnly&&next==FlowUnitPresence::kCompletionOnly)return FlowUnitTransfer::kPreserved;
  return FlowUnitTransfer::kUnmodeled;
}
namespace {
template<class Id,class Parent,class Present>
void IndexRegions(std::size_t size,const Parent& parent,const Present& present,
    std::vector<FlowScopeRegion>& regions,std::vector<FlowScopePath>& paths) {
  regions.resize(size);PhaseArena memory;
  std::pmr::vector<std::optional<Id>> heads(&memory),next(&memory);
  std::pmr::vector<std::uint8_t> seen(&memory);
  struct Cursor {Id scope;std::optional<Id> child;};
  std::pmr::vector<Cursor> pending(&memory);
  heads.resize(size);next.resize(size);seen.resize(size);
  RequireTree(size<=std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
  std::size_t members=0;
  for(std::size_t i=0;i<size;++i) {
    if(!present(i))continue;++members;
    if(const auto enclosing=parent(i)) {
      RequireTree(enclosing->value<size&&present(enclosing->value),TreeStructureError::kScope);
      const Id child{static_cast<std::uint32_t>(i)};next[i]=heads[enclosing->value];heads[enclosing->value]=child;
    }
  }
  std::size_t position=0;
  const auto enter=[&](Id scope) {
    RequireTree(!seen[scope.value],TreeStructureError::kScope);seen[scope.value]=1;
    regions[scope.value].first={position++};pending.push_back({scope,heads[scope.value]});
  };
  for(std::size_t i=0;i<size;++i) {
    if(!present(i)||parent(i))continue;enter({static_cast<std::uint32_t>(i)});
    while(!pending.empty()) {
      auto& cursor=pending.back();
      if(const auto child=cursor.child){cursor.child=next[child->value];enter(*child);}
      else {regions[cursor.scope.value].last={position};pending.pop_back();}
    }
  }
  RequireTree(position==members,TreeStructureError::kScope);
  // Largest-subtree heavy child leaves at most half the remaining nodes on
  // each light hop. A second iterative preorder preserves Euler containment.
  std::pmr::vector<std::optional<Id>> heavy(&memory);
  std::pmr::vector<std::size_t> widths(&memory);heavy.resize(size);widths.resize(size);
  for(std::size_t i=0;i<size;++i){widths[i]=regions[i].last.value-regions[i].first.value;}
  for(std::size_t i=0;i<size;++i)for(auto child=heads[i];child;child=next[child->value]) {
    if(!heavy[i]||widths[child->value]>widths[heavy[i]->value])heavy[i]=child;
  }
  struct PathEntry {Id unit;std::optional<ScopePosition> parent,head;std::uint32_t depth;};
  std::pmr::vector<PathEntry> entries(&memory);paths.resize(members);position=0;
  for(std::size_t i=0;i<size;++i) {
    if(!present(i)||parent(i))continue;entries.push_back({Id{static_cast<std::uint32_t>(i)},{},{},0});
    while(!entries.empty()) {
      const auto at=entries.back();entries.pop_back();const ScopePosition index{position++};
      const auto head=at.head.value_or(index);paths[index.value]={at.parent,head,at.depth};
      regions[at.unit.value]={index,{index.value+widths[at.unit.value]}};
      for(auto child=heads[at.unit.value];child;child=next[child->value]) {
        if(child!=heavy[at.unit.value])entries.push_back({*child,index,{},at.depth+1});
      }
      if(const auto child=heavy[at.unit.value])entries.push_back({*child,index,head,at.depth+1});
    }
  }
  RequireTree(position==members,TreeStructureError::kScope);
}
FlowUnitTransfer UnitTransfer(FlowUnitPresence prior,FlowUnitPresence next) {
  if(prior==FlowUnitPresence::kInactive||next==FlowUnitPresence::kInactive)return FlowUnitTransfer::kEnded;
  if(prior==FlowUnitPresence::kActive&&next==FlowUnitPresence::kActive)return FlowUnitTransfer::kPreserved;
  return FlowUnitTransfer::kUnmodeled;
}
}
FlowUnitPresence FlowScopes::LoopPresence(StmtId unit,FlowPoint point,FlowScopePhase phase) const {
  const auto* outer = LoopRegion(unit);
  if (!outer || point.value >= loop_events.size()) return FlowUnitPresence::kUnmodeled;
  const auto& context=phase==FlowScopePhase::kBefore?loop_events[point.value].before:loop_events[point.value].after;
  return std::visit([&](const auto& scope) {
    using T=std::decay_t<decltype(scope)>;
    if constexpr(std::is_same_v<T,IncomingScope>)return FlowUnitPresence::kInactive;
    else if constexpr(std::is_same_v<T,UnmodeledScope>)return FlowUnitPresence::kUnmodeled;
    else {
      static_assert(std::is_same_v<T,StmtId>||std::is_same_v<T,ExitedLoopScope>);
      const auto id=[&]{if constexpr(std::is_same_v<T,StmtId>)return scope;else return scope.loop;}();
      const auto* active = id == unit ? outer : LoopRegion(id);
      if (!active) return FlowUnitPresence::kUnmodeled;
      const auto& region = *outer;
      const auto& nested = *active;
      if constexpr(std::is_same_v<T,ExitedLoopScope>) {
        if(nested.first<=region.first&&region.first<nested.last)return FlowUnitPresence::kInactive;
      }
      if(region.first<=nested.first&&nested.first<region.last)return FlowUnitPresence::kActive;
      return FlowUnitPresence::kUnmodeled;
    }
  },context);
}
FlowUnitTransfer FlowScopes::LoopTransfer(StmtId unit,FlowPoint from,FlowPoint to) const {
  const auto prior = LoopPresence(unit, from, FlowScopePhase::kAfter);
  if (from.value < loop_events.size() && to.value < loop_events.size() &&
      loop_events[from.value].after == loop_events[to.value].before)
    return UnitTransfer(prior, prior);
  return UnitTransfer(prior, LoopPresence(unit, to, FlowScopePhase::kBefore));
}
std::shared_ptr<const LexicalFlowIndex> BuildLexicalFlowIndex(const FunctionTree& tree) {
  auto index=std::make_shared<LexicalFlowIndex>();
  IndexRegions<ScopeId>(tree.scopes.size(),[&](std::size_t i){return tree.scopes[i].parent;},
      [](std::size_t){return true;},index->regions,index->paths);
  return index;
}
SharedLoopIndex BuildLoopFlowIndex(std::span<const FlowLoopMember> members, SharedLoopIndex* cache) {
  if (members.empty()) return {};
  if (cache && *cache && (*cache)->Matches(members)) return *cache;
  RequireTree(members.size() <= std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
  auto index = std::make_shared<LoopFlowIndex>();
  if (members.size() == 1) {
    RequireTree(!members.front().parent, TreeStructureError::kScope);
    index->data = members.front().loop;
    if (cache && !*cache) *cache = index;
    return index;
  }
  auto& forest = index->data.emplace<LoopFlowIndex::Forest>();
  forest.members.assign(members.begin(), members.end());
  auto& ids = forest.ids;
  ids.reserve(members.size());
  for (const auto& member : members) ids.push_back(member.loop);
  // Preserve the dense builder's statement order, including heavy-child ties.
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  PhaseArena memory;
  std::pmr::vector<std::optional<StmtId>> parents(&memory);
  parents.resize(ids.size());
  const auto slot = [&](StmtId id) {
    const auto it = std::lower_bound(ids.begin(), ids.end(), id);
    RequireTree(it != ids.end() && *it == id, TreeStructureError::kScope);
    return static_cast<std::uint32_t>(it - ids.begin());
  };
  // Like the statement-indexed builder, resolve the final parent of each
  // emitted statement before checking the forest and translating IDs.
  for (const auto& member : members) parents[slot(member.loop)] = member.parent;
  for (auto& parent : parents) if (parent) parent = StmtId{slot(*parent)};
  IndexRegions<StmtId>(ids.size(), [&](std::size_t i) { return parents[i]; },
      [](std::size_t) { return true; }, forest.regions, forest.paths);
  // Publish only a validated forest. A different trial cannot replace the
  // method's immutable base or carry any of its activation facts forward.
  if (cache && !*cache) *cache = index;
  return index;
}
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_BINDING_PATHS_H_
#define ABCD_SOURCE_BINDING_PATHS_H_
#include "flow_dominance.h"
#include <bit>
#include "binding_actions.h"
#include <algorithm>

namespace abcd::source {
// Pointer-free path data can move with a projection. Callback boundaries
// belong only to the conservative solve and are never consulted by liveness.
struct BindingPathIndex {
  // Internal links name branch rows. At a singleton interval the link
  // itself names a point, so no leaf allocation or leaf load is needed.
  struct MapNode {FlowLink left,right;};
  std::vector<MapNode> maps;
  struct State {FlowLink map;FlowPoint root;FlowOptionalId<FlowPoint> callback;std::uint32_t rank=0;};
  std::vector<State> states;
  void Retire(BindingPathIndex& spare) && {
    if (maps.capacity() > spare.maps.capacity()) spare.maps.swap(maps);
    if (states.capacity() > spare.states.capacity()) spare.states.swap(states);
    spare.maps.clear();
    spare.states.clear();
  }
  // The caller established that user code cannot change this binding.
  // Reuse the same binding transfer as the incoming-edge walk, but test
  // the predecessor's own edge separately for resets and abrupt exits.
  LiveBinding ForwardClosed(const RecoveryFlow& flow, LiveBinding fact, const auto& transfer) const {
    if (states[fact.point.value].root == fact.point) return fact;
    const auto edge = flow.events[fact.point.value].incoming;
    if (!edge || flow.edges[*edge].incoming ||
        transfer(flow.edges[*edge]) != FlowUnitTransfer::kPreserved)
      return fact;
    return Lookup(flow, fact, false);
  }
  // Caller has verified point, binding and reachability in this projection.
  LiveBinding Lookup(const RecoveryFlow& flow, LiveBinding fact, bool callbacks) const {
    const auto& state=states[fact.point.value];
    if(state.root==fact.point)return fact;
    auto point=state.root;auto node=state.map;
    std::size_t first=0,last=flow.bindings.size();
    while(node) {
      if(last-first==1){point=FlowPoint{*node};break;}
      const auto middle=first+(last-first)/2;
      if(fact.binding.value<middle){node=maps[*node].left;last=middle;}
      else {node=maps[*node].right;first=middle;}
    }
    if(callbacks&&state.callback&&flow.bindings[fact.binding.value].MayBeChangedByUserCode()&&
        states[point.value].rank<states[state.callback->value].rank)point=*state.callback;
    return LiveBinding{point,fact.binding};
  }
};
class BindingPaths : private BindingPathIndex {
 public:
  BindingPaths(const RecoveryFlow& flow, const BindingActions& actions, std::span<const std::uint8_t> reachable = {},
      std::span<const SoleFlowEdge> supplied_parents = {}, BindingPathIndex* spare = nullptr,
      const FlowReachability::PhysicalHeads* direct = nullptr)
      : flow(flow),reachable(reachable) {
    if (spare) {
      maps.swap(spare->maps);
      states.swap(spare->states);
      maps.clear();
      states.clear();  // Even an unreachable root must lose its callback and rank.
    }
    using Error=TreeStructureError;
    const auto count=flow.events.size();
    RequireTree(count<=UINT32_MAX,Error::kResourceLimit);
    // Callback and write destinations are ancestors of the same query.
    // A parent-before-child rank orders them exactly as depth did. Until a
    // point is popped, its rank slot links the pending stack instead.
    std::uint32_t pending = UINT32_MAX;
    const auto push = [&](FlowPoint point) {
      states[point.value].rank = pending;
      pending = point.value;
    };
    std::size_t expected = count;
    // Single-predecessor regions form a forest even when a node branches.
    // This is sparse evaluation graph construction, never a recovery admission:
    // every other edge is retained at an explicit join/unit boundary.
    const auto boundary=[&](FlowPoint point) {
      const auto& event=flow.events[point.value];
      return event.ResetsScopeUnit()||event.ResetsLoopUnit();
    };
    const auto same_context=[&](const FlowEdge& edge) {
      if(boundary(edge.from)||boundary(edge.to))return false;
      if(!flow.scopes)return true;
      const auto& scopes=*flow.scopes;
      const auto unchanged=[&](const auto& contexts) {
        // An absent context table stays absent; TransferBinding still rejects
        // units requiring it. Partial tables cannot certify interval equality.
        if(contexts.empty())return true;
        if(contexts.size()!=count)return false;
        const auto& from=contexts[edge.from.value];const auto& to=contexts[edge.to.value];
        return from.before==from.after&&from.after==to.before&&to.before==to.after;
      };
      return unchanged(scopes.events)&&unchanged(scopes.loop_events);
    };
    const bool supplied=!supplied_parents.empty();
    RequireTree((!supplied || supplied_parents.size()==count) && (reachable.empty() || reachable.size()==count) &&
                (!direct || (!supplied && reachable.size() == count && direct->Matches(flow))), Error::kOwnership);
    states.resize(count);
    for(std::size_t i=0;i<count;++i) {
      // Rootless cycles are possible in all-point liveness. Leave
      // identity in place until a rooted traversal proves a shortcut.
      states[i].root = FlowPoint{static_cast<std::uint32_t>(i)};
      if (!reachable.empty() && !reachable[i]) {
        --expected;
        if (flow.events[i].incoming || flow.events[i].outgoing) complete_ = false;
        continue;
      }
      FlowLink parent;
      if (direct) parent = direct->Only(i);
      else if (supplied) parent = supplied_parents[i].Only();
      else {
        SoleFlowEdge local;
        for (auto edge = flow.events[i].incoming; edge; edge = flow.edges[*edge].incoming) {
          RequireTree(flow.edges[*edge].from.value<count,Error::kTarget);
          if (reachable.empty() || reachable[flow.edges[*edge].from.value]) local.Add(*edge);
        }
        parent = local.Only();
      }
      if (states[i].root == flow.entry || !parent || !same_context(flow.edges[*parent])) {
        push(states[i].root);
      } else {
        // Until reached from a root, the map slot holds the sole accepted
        // edge. Never edit the shared census to encode a local boundary.
        states[i].map = parent;
      }
    }
    // ActionsAt is sorted and unique. Clone each affected internal node
    // once per route, sharing untouched subtrees with the parent. Hold the
    // row by value across recursive calls that may relocate the vector.
    using Updates = std::span<const std::uint32_t>;
    const auto update = [&](auto&& self, FlowLink prior, std::size_t first, std::size_t last,
                            Updates writes, FlowPoint value) -> FlowLink {
      if (last - first == 1) return FlowLink{value.value};
      auto row = prior ? maps[*prior] : MapNode{};
      const auto middle = first + (last - first) / 2;
      if (writes.back() < middle) {
        row.left = self(self, row.left, first, middle, writes, value);
      } else if (writes.front() >= middle) {
        row.right = self(self, row.right, middle, last, writes, value);
      } else {
        const auto split = std::lower_bound(writes.begin(), writes.end(), middle);
        const auto n = static_cast<std::size_t>(split - writes.begin());
        row.left = self(self, row.left, first, middle, writes.first(n), value);
        row.right = self(self, row.right, middle, last, writes.subspan(n), value);
      }
      const FlowLink id{maps.size()};
      maps.push_back(row);
      return id;
    };
    std::size_t visited = 0;
    while (pending != UINT32_MAX) {
      const FlowPoint point{pending};
      auto& rank = states[point.value].rank;
      pending = rank;
      rank = static_cast<std::uint32_t>(visited++);
      // Install the child state while visiting the edge. Its sole parent
      // is final, and sibling paths keep independent action destinations.
      for(auto edge=flow.events[point.value].outgoing;edge;edge=flow.edges[*edge].outgoing) {
        const auto& route = flow.edges[*edge];
        const auto target = route.to;
        RequireTree(target.value<count,Error::kTarget);
        auto& state = states[target.value];
        if (state.root != target || state.map != edge) continue;
        const auto writes = actions.ActionsAt(route.from);
        const auto width = flow.bindings.size();
        // The final binding is the maximum in this sorted, unique row.
        RequireTree(writes.empty() || writes.back() < width, Error::kBinding);
        if (!writes.empty() && writes.size() == width) {
          // Every source resolves to this point, including after a callback.
          // Start a new identity map instead of building an entire tree.
          state = {};
          state.root = target;
        } else {
          state = states[route.from.value];
          if (!writes.empty()) {
            if (maps.empty()) {
              const auto depth = std::bit_width(width - 1);
              const auto sites = std::min(expected, actions.Size());
              if (sites <= maps.max_size() / depth) maps.reserve(sites * depth);
            }
            state.map = update(update, state.map, 0, width, writes, target);
          }
        }
        if (flow.events[route.from.value].MayInvokeUserCode(route.completion)) state.callback = target;
        push(target);
      }
    }
    if (visited != expected) {
      RequireTree(reachable.empty(), Error::kOwnership);
      // Unrooted cycles keep identity. Discard their temporary edge IDs
      // before handing the index to clients or the next candidate.
      for (std::size_t i = 0; i < count; ++i)
        if (states[i].root.value == i) states[i].map.reset();
    }
  }
  using BindingPathIndex::ForwardClosed;
  bool Complete() const { return complete_; }
  BindingPathIndex ReleaseReachable() && {
    return std::move(static_cast<BindingPathIndex&>(*this));
  }
  std::optional<BindingPathIndex> ReleaseComplete() && {
    if (!complete_) return {};
    return std::move(static_cast<BindingPathIndex&>(*this));
  }
  LiveBinding Source(LiveBinding fact, bool callbacks) const {
    using Error=TreeStructureError;
    const auto count=states.size();
    RequireTree(!callbacks || !structural_only_, Error::kOwnership);
    RequireTree(fact.point.value<count&&fact.binding.value<flow.bindings.size(),Error::kOwnership);
    if(!reachable.empty()&&!reachable[fact.point.value])return fact;
    return Lookup(flow, fact, callbacks);
  }
 private:
  friend struct RecoveryProjection;
  BindingPaths(const RecoveryFlow& owner, BindingPathIndex&& data)
      : BindingPathIndex(std::move(data)), flow(owner), structural_only_(true) {}
  const RecoveryFlow& flow;
  std::span<const std::uint8_t> reachable;
  bool complete_ = true;
  bool structural_only_ = false;
};
std::variant<FlowLiveness,TreeStructureError> AnalyzeInitializerLiveness(
    const RecoveryFlow&, const BindingActions* = nullptr);
std::variant<FlowDemand,TreeStructureError> AnalyzeInitializerDemand(
    const RecoveryFlow&, const BindingActions*);
}
#endif

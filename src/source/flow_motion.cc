// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "flow_motion.h"
#include "tree_checks.h"
#include <stdexcept>
#include <limits>
namespace abcd::source {
namespace { enum class Direction { kForward,kBackward };
enum class Observations { kAll, kBoundaries };
std::variant<FlowMotion,TreeStructureError> SolveMotion(
    const RecoveryFlow& flow,std::span<const std::uint8_t> invocation,
    std::span<const FlowPoint> boundaries = {}, Observations observations = Observations::kAll) {
  try {
    FlowMotion result;
    const auto size=flow.events.size();
    RequireTree(size<std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
    std::vector<std::size_t> remaining;
    std::vector<std::optional<FlowPoint>> first;
    std::vector<std::uint8_t> anchors,ready,joined,reachable;
    std::vector<FlowPoint> queue;
    std::vector<std::uint8_t> requested;
    if(observations==Observations::kBoundaries) {
      requested.resize(size);
      for(const auto point:boundaries) {
        RequireTree(point.value<size,TreeStructureError::kTarget);requested[point.value]=1;
      }
    }
    remaining.resize(size);first.resize(size);anchors.resize(size);
    ready.resize(size);joined.resize(size);queue.resize(size);
    if(invocation.empty())reachable.resize(size);
    std::size_t count=0;
    if(size&&invocation.empty()) {
      RequireTree(flow.entry.value<size,TreeStructureError::kTarget);
      queue[count++]=flow.entry;reachable[flow.entry.value]=1;
    }
    for(std::size_t at=0;at<count;++at) {
      for(auto edge=flow.events[queue[at].value].outgoing;edge;edge=flow.edges[*edge].outgoing) {
        const auto target=flow.edges[*edge].to;
        if(!reachable[target.value]){reachable[target.value]=1;queue[count++]=target;}
      }
    }
    if(!invocation.empty())RequireTree(invocation.size()==size,TreeStructureError::kOwnership);
    const auto reached=invocation.empty()?std::span<const std::uint8_t>{reachable}:invocation;
    const auto solve=[&](Direction direction,std::vector<std::optional<FlowPoint>>& output) {
      const bool forward=direction==Direction::kForward;
      const bool reachable_only=!forward || observations==Observations::kBoundaries;
      const auto head=[&](std::size_t point,bool along){return along==forward?flow.events[point].outgoing:flow.events[point].incoming;};
      const auto next=[&](std::size_t edge,bool along){return along==forward?flow.edges[edge].outgoing:flow.edges[edge].incoming;};
      const auto target=[&](std::size_t edge,bool along){return along==forward?flow.edges[edge].to:flow.edges[edge].from;};
      const auto admitted=[&](FlowPoint point){return !reachable_only || reached[point.value];};
      count=0;
      for(std::size_t i=0;i<size;++i) {
        remaining[i]=0;first[i].reset();anchors[i]=ready[i]=joined[i]=0;
        if(reachable_only && !reached[i])continue;
        const auto& event=flow.events[i];
        for(auto edge=head(i,true);edge;edge=next(*edge,true)){if(admitted(target(*edge,true)))++remaining[i];}
        // Backward invocation history stops at entry. Unreachable structural
        // exits must not create fictitious earlier activations of a real read.
        // Retention does not imply an externally observable ordering effect.
        // Consume the common intrinsic facts; keep read/write identities and
        // opaque completion events as independent observations.
        const auto ordered=event.effects?event.effects->Ordering():event.effect;
        const bool observation=observations==Observations::kAll ?
            event.read || event.definition || ordered==ExpressionEvaluation::kRequired : requested[i]!=0;
        anchors[i]=observation ||
            !remaining[i] || (!forward && i==flow.entry.value);
        if(anchors[i]){first[i]=FlowPoint{static_cast<std::uint32_t>(i)};ready[i]=1;queue[count++]=*first[i];}
      }
      for(std::size_t at=0;at<count;++at) {
        const auto point=queue[at];
        for(auto edge=head(point.value,false);edge;edge=next(*edge,false)) {
          const auto from=target(*edge,false);
          if(!admitted(from) || anchors[from.value])continue;
          if(!joined[from.value]){first[from.value]=first[point.value];joined[from.value]=1;}
          else if(first[from.value]!=first[point.value])first[from.value].reset();
          RequireTree(remaining[from.value]!=0,TreeStructureError::kOwnership);
          if(--remaining[from.value]==0) {
            ready[from.value]=1;RequireTree(count<queue.size(),TreeStructureError::kOwnership);queue[count++]=from;
          }
        }
      }
      output.resize(size);
      for(std::size_t i=0;i<size;++i) {
        if(reachable_only && !reached[i])continue;
        bool seen=false,agrees=true;
        for(auto edge=head(i,true);edge;edge=next(*edge,true)) {
          const auto to=target(*edge,true);if(!admitted(to))continue;
          if(!ready[to.value] || !first[to.value])agrees=false;
          if(!seen){output[i]=first[to.value];seen=true;}
          else if(output[i]!=first[to.value])agrees=false;
        }
        if(!agrees)output[i].reset();
      }
    };
    solve(Direction::kForward,result.next);solve(Direction::kBackward,result.previous);
    if(observations==Observations::kBoundaries)result.reachable=std::move(reachable);
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
} // namespace
std::variant<FlowMotion,TreeStructureError> AnalyzeFlowMotion(
    const RecoveryFlow& flow) {
  return SolveMotion(flow,{});
}
std::variant<FlowMotion,TreeStructureError> AnalyzeFlowMotion(
    const RecoveryFlow& flow,const FlowLiveness& live) {
  if(live.reachable.size()!=flow.events.size())return TreeStructureError::kOwnership;
  return SolveMotion(flow,live.reachable);
}
std::variant<FlowMotion,TreeStructureError> AnalyzeFlowBoundaryMotion(
    const RecoveryFlow& flow,std::span<const FlowPoint> boundaries) {
  return SolveMotion(flow,{},boundaries,Observations::kBoundaries);
}

bool ProveSnapshotOperandOrder(const RecoveryFlow& flow,
    std::span<const FlowSnapshotOperand> operands, std::span<std::uint8_t> visits,
    std::span<std::optional<FlowPoint>> writes) {
  if (operands.empty() || flow.normal_exits.empty()) return false;
  RequireTree(visits.size() == flow.events.size() &&
      operands.front().initializer.value < flow.statements.size(), TreeStructureError::kOwnership);
  auto point = flow.statements[operands.front().initializer.value];
  const auto stamp = point;
  RequireTree(writes.size() == flow.bindings.size(), TreeStructureError::kOwnership);
  const auto exceptions = operands.front().exceptions;
  const auto advance = [&](bool in_initializer = false) {
    if (visits[point.value]) return false;
    visits[point.value] = 1;
    if (const auto id = flow.events[point.value].definition) {
      RequireTree(id->value < flow.definitions.size(), TreeStructureError::kOwnership);
      const auto binding = flow.definitions[id->value].binding;
      RequireTree(binding.value < writes.size(), TreeStructureError::kBinding);
      writes[binding.value] = stamp;
    }
    std::optional<FlowPoint> next;
    for (auto edge = flow.events[point.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
      const auto& transition = flow.edges[*edge];
      if (in_initializer && transition.completion == FlowCompletion::kThrow &&
          transition.to == exceptions.thrown) continue;
      if (transition.completion != FlowCompletion::kNormal || next) return false;
      next = transition.to;
    }
    if (!next) return false;
    const auto incoming = flow.events[next->value].incoming;
    // A bypass, another activation or a completion merge could reach the
    // destination without running exactly this sequence.
    if (!incoming || flow.edges[*incoming].incoming || flow.edges[*incoming].from != point) return false;
    point = *next;
    return true;
  };
  const auto walk = [&](FlowPoint target, std::optional<StmtId> initializer = {}) {
    while (point != target) {
      const auto& event = flow.events[point.value];
      if (event.ResetsScopeUnit() || event.ResetsLoopUnit() || event.kind == FlowEventKind::kSuspend)
        return false;
      const auto ordering = event.effects ? event.effects->Ordering() : event.effect;
      // A closed, initialized cell read can precede the moved operands
      // only when none of their evaluations changed that cell. Visits give
      // each group a unique stamp without clearing a binding table per group.
      const bool fixed_read = event.read && event.read->value < writes.size() &&
          writes[event.read->value] != stamp &&
          !flow.bindings[event.read->value].MayBeChangedByUserCode() &&
          event.read_completion == FlowReadCompletion::kInitialized &&
          event.effect == ExpressionEvaluation::kInert;
      if (((event.read && !fixed_read) || event.definition || ordering == ExpressionEvaluation::kRequired) &&
          (!initializer || event.owner != *initializer)) return false;
      if (!advance(initializer.has_value())) return false;
    }
    return true;
  };
  for (const auto& operand : operands) {
    RequireTree(operand.initializer.value < flow.statements.size() &&
        operand.value.value < flow.expressions.size() && operand.value.value < flow.normal_exits.size() &&
        operand.commit.value < flow.events.size() && operand.read.value < flow.events.size(),
        TreeStructureError::kOwnership);
    const auto exit = flow.normal_exits[operand.value.value];
    if (!exit || operand.exceptions != exceptions ||
        !walk(flow.statements[operand.initializer.value]) ||
        !walk(flow.expressions[operand.value.value]) || !walk(*exit, operand.initializer) ||
        !walk(operand.commit) || !advance()) return false;
  }
  // Once the RHSs move, their execution order is the order of the original
  // reads. No intervening observation is allowed between these reads.
  for (const auto& operand : operands) {
    if (!walk(operand.read)) return false;
    const auto& read = flow.events[point.value];
    if (!read.read || read.read_completion != FlowReadCompletion::kInitialized ||
        read.effect != ExpressionEvaluation::kInert || !advance()) return false;
  }
  return true;
}
}

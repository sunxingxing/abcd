// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "control_skeleton.h"
#include "control_forwarding.h"
#include "switch_region.h"
#include "forward_control.h"
#include "method_performance.h"
#include "normal_plan_checks.h"

#include <array>
#include <limits>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
using Error = ControlError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct RegionCheck {
  ControlId first;
  std::optional<ControlId> stop;
  std::optional<LoopId> scope;
  bool retain_stop = false;
};
struct LoopRange { std::size_t begin = 0; std::size_t end = 0; };
struct LoopVisit { LoopId loop; bool leave; };
struct LoopEntries { std::uint32_t incoming = 0; bool conditional = false; };
using Targets = std::array<std::optional<ControlId>, analysis::kMaxNormalSuccessors>;

class ControlCheck {
 public:
  ControlCheck(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
      const ControlPlan& plan, ControlQuota& quota)
      : graph_(graph), entries_(entries), plan_(plan), quota_(quota) {}
  void Run() {
    Index();
    Require(!entries_.empty(), Error::kInvalidGraph);
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      const auto entry = entries_[i].node;
      Require(entry.value < graph_.NodeCount(), Error::kInvalidGraph);
      const auto loop = headers_[entry.value];
      const auto scope = entries_[i].scope;
      Require(!scope || scope->value < plan_.loops.size(), Error::kInvalidGraph);
      const auto root = loop && loop != scope ? plan_.loops[loop->value].wrapper : ControlId{entry.value};
      Require(i != 0 || plan_.entry == root, Error::kInvalidGraph);
      Push({root, {}, scope});
    }
    std::size_t covered = 0;
    while (pending_ != 0) {
      quota_.Work();
      const auto task = tasks_[--pending_];
      std::optional<ControlId> cursor = task.first;
      while (cursor) {
        quota_.Work();
        const auto id = *cursor;
        if (task.retain_stop && task.stop == id) break;
        Require(id.value < plan_.nodes.size() && !visited_[id.value] && task.stop != id, Error::kCrossEntry);
        visited_[id.value] = 1; scopes_[id.value] = task.scope; ++covered;
        const auto& node = plan_.nodes[id.value];
        if (node.next) Require(node.next->value < plan_.nodes.size(), Error::kInvalidGraph);
        const auto degree = Degree(id);
        if (const auto* wrapper = std::get_if<LoopControl>(&node.synthetic)) {
          const auto& loop = plan_.loops[wrapper->loop.value];
          Require(!entered_[wrapper->loop.value] && loop.parent == task.scope, Error::kCrossEntry);
          entered_[wrapper->loop.value] = 1;
          Push({loop.body, {}, wrapper->loop});
        } else if (const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic)) {
          Require(Encloses(transfer->loop, task.scope), Error::kCrossEntry);
        }
        if (degree == analysis::kMaxNormalSuccessors) {
          Require(node.arms.has_value(), Error::kInvalidGraph);
          const auto join = node.next ? node.next : task.stop;
          if (node.decision) {
            // No join (`exit` marker): both the shared arm and the final
            // fallback end the enclosing region themselves; the decision is an
            // if/else, and the region has no lexical continuation to reach.
            // The planner's exit marker lies past every node of the view it planned.
            const bool open = !join && node.decision->join.value >= graph_.NodeCount();
            Require((open || (join && node.decision->join == *join)) &&
                node.arms->taken.has_value() != node.arms->fallthrough.has_value(), Error::kInvalidGraph);
            const auto shared = node.arms->taken ? *node.arms->taken : *node.arms->fallthrough;
            Require(shared != join, Error::kCrossEntry);
            auto part = id;
            bool selected_taken = node.arms->taken.has_value();
            while (true) {
              quota_.Work(); const auto& condition = plan_.nodes[part.value];
              Require(part.value < graph_.NodeCount() && Degree(part) == analysis::kMaxNormalSuccessors &&
                  std::holds_alternative<std::monostate>(condition.synthetic) && condition.arms &&
                  (selected_taken ? condition.arms->taken : condition.arms->fallthrough) == shared &&
                  (part == id || !condition.next), Error::kInvalidGraph);
              const auto selected = selected_taken ? 0U : 1U;
              const auto fallback = selected_taken ? condition.arms->fallthrough : condition.arms->taken;
              Require(condition.decision || fallback || join, Error::kInvalidGraph);
              const auto evaluate = condition.decision ? condition.decision->evaluate : fallback.value_or(*join);
              Require(!condition.decision || (!fallback && condition.decision->join == node.decision->join), Error::kInvalidGraph);
              Arc(part, static_cast<std::uint8_t>(selected), shared, task.scope,
                  selected == 0 ? EdgePlacement::kTaken : EdgePlacement::kFallthrough);
              Arc(part, static_cast<std::uint8_t>(1 - selected), evaluate, task.scope,
                  selected == 0 ? EdgePlacement::kFallthrough : EdgePlacement::kTaken);
              if (!condition.decision) {
                if (fallback) {
                  Require(fallback != join, Error::kCrossEntry);
                  Push({*fallback, join, task.scope});
                }
                break;
              }
              Require(condition.decision->evaluate_on_taken == (selected != 0) &&
                  evaluate.value < plan_.nodes.size() && !visited_[evaluate.value], Error::kCrossEntry);
              if (evaluate.value < graph_.NodeCount()) {
                Require(indegree_[evaluate.value] == 1, Error::kCrossEntry);
              } else {
                const auto* loop = std::get_if<LoopControl>(&plan_.nodes[evaluate.value].synthetic);
                Require(loop && condition.decision->prefix == DecisionPrefix::kRegion, Error::kCrossEntry);
                // Backedges enter the loop body by a verified transfer, not
                // through its wrapper. Count the actual wrapper entries below.
                loop_entries_[loop->loop.value].conditional = true;
              }
              auto next = evaluate;
              const auto predicate = condition.decision->predicate.value_or(evaluate);
              Require(predicate.value < graph_.NodeCount(), Error::kInvalidGraph);
              if (condition.decision->prefix == DecisionPrefix::kRegion) {
                Require(predicate != evaluate && condition.decision->predicate &&
                    !visited_[predicate.value], Error::kCrossEntry);
                Push({evaluate, predicate, task.scope, true}); next = predicate;
              } else {
                Require(condition.decision->prefix == DecisionPrefix::kLinear, Error::kInvalidGraph);
                while (next != predicate) {
                  quota_.Work();
                  Require(next.value < graph_.NodeCount() && !visited_[next.value] &&
                      indegree_[next.value] == 1, Error::kCrossEntry);
                  const auto& linear = plan_.nodes[next.value];
                  Require(IsLinearPrefix(graph_.Node({next.value}).prefix) && Degree(next) == 1 && !linear.arms && !linear.decision && linear.next &&
                      std::holds_alternative<std::monostate>(linear.synthetic), Error::kInvalidGraph);
                  Arc(next, 0, *linear.next, task.scope, EdgePlacement::kNext);
                  visited_[next.value] = 1; scopes_[next.value] = task.scope; ++covered;
                  next = *linear.next;
                }
                Require(!visited_[next.value] && indegree_[next.value] == 1, Error::kCrossEntry);
              }
              visited_[next.value] = 1; scopes_[next.value] = task.scope; ++covered;
              selected_taken = condition.decision->shared_on_taken;
              part = next;
            }
            Push({shared, join, task.scope}); cursor = node.next; continue;
          }
          for (std::uint8_t e = 0; e < degree; ++e) {
            quota_.Work();
            const auto child = e == 0 ? node.arms->taken : node.arms->fallthrough;
            if (child) {
              Require(child->value < plan_.nodes.size() && child != join, Error::kCrossEntry);
              Push({*child, join, task.scope});
            } else Require(join.has_value(), Error::kInvalidGraph);
            Arc(id, e, child ? *child : *join, task.scope,
                e == 0 ? EdgePlacement::kTaken : EdgePlacement::kFallthrough);
          }
        } else if (degree == 1) {
          Require(!node.arms && (node.next || task.stop), Error::kInvalidGraph);
          Arc(id, 0, node.next ? *node.next : *task.stop, task.scope,
              node.next ? EdgePlacement::kNext : EdgePlacement::kJoin);
        } else {
          Require(!node.arms && !node.next, Error::kInvalidGraph);
          // Zero outgoing arcs are not necessarily an abrupt completion. An
          // original normal/try-exit port ends this scoped entry; it cannot
          // fall through to a lexical continuation of an enclosing branch.
          // Synthetic loop wrappers/transfers retain their separate scope and
          // exit proof; do not invent termination for an unknown loop.
          if (id.value < graph_.NodeCount() && terminations_[id.value] == ControlTermination::kNormal)
            Require(!task.stop, Error::kCrossEntry);
        }
        cursor = node.next;
      }
    }
    Require(covered == plan_.nodes.size(), Error::kUncoveredBlock);
    for (std::size_t i = 0; i < targets_.size(); ++i) {
      quota_.Work();
      for (const auto target : targets_[i]) {
        quota_.Work();
        if (target) Require(scopes_[i] == scopes_[target->value], Error::kCrossEntry);
      }
    }
    for (std::size_t i = 0; i < plan_.loops.size(); ++i) {
      quota_.Work();
      Require(!loop_entries_[i].conditional || loop_entries_[i].incoming == 1, Error::kCrossEntry);
      Require(entered_[i] && continued_[i] && (exited_[i] != 0) == plan_.loops[i].exit.has_value(), Error::kInvalidGraph);
    }
  }
 private:
  void Index() {
    Require(plan_.revision == graph_.Revision() && plan_.cfg_revision == graph_.CfgRevision(), Error::kRevision);
    Require(plan_.view == graph_.Kind(), Error::kInvalidGraph);
    const auto blocks = graph_.NodeCount();
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    Require(blocks != 0 && blocks < kMaxId && graph_.ArcCount() < kMaxId &&
        graph_.ArcCount() <= std::numeric_limits<std::size_t>::max() - plan_.loops.size() &&
        plan_.nodes.size() < kMaxId &&
        plan_.nodes.size() >= blocks && plan_.loops.size() <= blocks &&
        plan_.loops.size() <= plan_.nodes.size() - blocks &&
        plan_.nodes.size() - blocks - plan_.loops.size() <= graph_.ArcCount() + plan_.loops.size() &&
        plan_.edges.size() == graph_.ArcCount() && plan_.entry.value < plan_.nodes.size(), Error::kInvalidGraph);
    quota_.Size(visited_, plan_.nodes.size());
    quota_.Size(scopes_, plan_.nodes.size());
    quota_.Size(targets_, plan_.nodes.size());
    quota_.Size(tasks_, plan_.nodes.size());
    quota_.Size(entered_, plan_.loops.size());
    quota_.Size(loop_entries_, plan_.loops.size());
    quota_.Size(continued_, plan_.loops.size());
    quota_.Size(exited_, plan_.loops.size());
    quota_.Size(headers_, blocks);
    quota_.Size(indegree_, blocks);
    quota_.Size(terminations_, blocks);
    std::size_t next_edge = 0;
    for (std::size_t b = 0; b < blocks; ++b) {
      quota_.Work();
      const auto& block = graph_.Node({static_cast<std::uint32_t>(b)});
      terminations_[b] = block.termination;
      if (graph_.Kind() == ControlViewKind::kNormal) {
        terminations_[b] = ControlTermination::kNormal;
        const auto ops = graph_.Operations({static_cast<std::uint32_t>(b)});
        for (auto i = ops.size(); i-- > 0;) {
          quota_.Work(); const auto& op = ops[i];
          if (op.life != analysis::ValueLife::kLive) continue;
          if (std::holds_alternative<analysis::ValueReturn>(op.operation) ||
              std::holds_alternative<analysis::ValueThrow>(op.operation))
            terminations_[b] = ControlTermination::kAbrupt;
          break;
        }
      }
      Require(!plan_.nodes[b].decision || block.arc_count == analysis::kMaxNormalSuccessors, Error::kInvalidGraph);
      Require(plan_.nodes[b].block.value == b && std::holds_alternative<std::monostate>(plan_.nodes[b].synthetic) &&
          block.first_arc.value == next_edge && block.arc_count <= analysis::kMaxNormalSuccessors &&
          block.arc_count <= graph_.ArcCount() - next_edge, Error::kInvalidGraph);
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        quota_.Work();
        const auto& edge = graph_.Arc({static_cast<std::uint32_t>(next_edge++)});
        Require(edge.source.value == b && edge.successor == e && edge.target.value < blocks &&
            (edge.kind == analysis::FlowEdgeKind::kTaken || edge.kind == analysis::FlowEdgeKind::kFallthrough), Error::kInvalidGraph);
        ++indegree_[edge.target.value];
        if (block.arc_count == analysis::kMaxNormalSuccessors)
          Require(edge.kind == (e == 0 ? analysis::FlowEdgeKind::kTaken : analysis::FlowEdgeKind::kFallthrough), Error::kInvalidGraph);
      }
    }
    Require(next_edge == graph_.ArcCount(), Error::kInvalidGraph);
    for (std::size_t i = 0; i < plan_.loops.size(); ++i) {
      quota_.Work();
      const auto& loop = plan_.loops[i];
      Require(loop.header.value < blocks && !headers_[loop.header.value] &&
          loop.body.value == loop.header.value && loop.wrapper.value == blocks + i &&
          (!loop.parent || (loop.parent->value < plan_.loops.size() && loop.parent->value > i)) &&
          (!loop.exit || (loop.exit->value < blocks && *loop.exit != loop.header)), Error::kInvalidGraph);
      headers_[loop.header.value] = LoopId{static_cast<std::uint32_t>(i)};
    }
    IndexLoopParents();
    for (std::size_t i = blocks; i < plan_.nodes.size(); ++i) {
      quota_.Work();
      const auto& node = plan_.nodes[i];
      Require(!node.decision, Error::kInvalidGraph);
      Require((i < blocks + plan_.loops.size()) ==
          std::holds_alternative<LoopControl>(node.synthetic), Error::kInvalidGraph);
      if (const auto* wrapper = std::get_if<LoopControl>(&node.synthetic)) {
        Require(wrapper->loop.value < plan_.loops.size(), Error::kInvalidGraph);
        const auto& loop = plan_.loops[wrapper->loop.value];
        Require(loop.wrapper.value == i && node.block == loop.header, Error::kInvalidGraph);
      } else {
        const auto* transfer = std::get_if<LoopTransfer>(&node.synthetic);
        Require(transfer && transfer->loop.value < plan_.loops.size(), Error::kInvalidGraph);
        if (const auto* edge = std::get_if<analysis::EdgeId>(&transfer->source))
          Require(edge->value < graph_.ArcCount() && node.block.value == graph_.Arc({edge->value}).source.value, Error::kInvalidGraph);
        else {
          const auto loop = std::get<LoopId>(transfer->source);
          Require(loop.value < plan_.loops.size() && node.block == plan_.loops[loop.value].header, Error::kInvalidGraph);
        }
      }
    }
  }
  void Push(RegionCheck task) {
    Require(pending_ < tasks_.size(), Error::kResourceLimit); tasks_[pending_++] = task;
  }
  void IndexLoopParents() {
    const auto count = plan_.loops.size();
    constexpr std::size_t kVisitEvents = 2; // Enter and leave each loop once.
    Require(count <= std::numeric_limits<std::size_t>::max() / kVisitEvents, Error::kResourceLimit);
    std::vector<std::optional<LoopId>> heads, siblings;
    std::vector<LoopVisit> pending;
    quota_.Size(heads, count + 1); quota_.Size(siblings, count);
    quota_.Size(loop_ranges_, count); quota_.Size(pending, count * kVisitEvents);
    for (std::size_t i = 0; i < count; ++i) {
      quota_.Work(); const auto parent = plan_.loops[i].parent;
      const auto at = parent ? parent->value : count;
      siblings[i] = heads[at]; heads[at] = LoopId{static_cast<std::uint32_t>(i)};
    }
    std::size_t size = 0, clock = 0;
    for (auto root = heads[count]; root; root = siblings[root->value]) pending[size++] = {*root, false};
    while (size) {
      quota_.Work(); const auto visit = pending[--size];
      auto& range = loop_ranges_[visit.loop.value];
      if (visit.leave) { range.end = clock; continue; }
      range.begin = clock++; pending[size++] = {visit.loop, true};
      for (auto child = heads[visit.loop.value]; child; child = siblings[child->value]) {
        quota_.Work(); Require(size < pending.size(), Error::kResourceLimit);
        pending[size++] = {*child, false};
      }
    }
  }
  bool Encloses(LoopId target, std::optional<LoopId> scope) const {
    if (!scope) return false;
    const auto range = loop_ranges_[target.value];
    const auto point = loop_ranges_[scope->value].begin;
    return range.begin <= point && point < range.end;
  }
  std::uint8_t Degree(ControlId id) const {
    if (id.value < graph_.NodeCount()) return graph_.Node({id.value}).arc_count;
    if (const auto* loop = std::get_if<LoopControl>(&plan_.nodes[id.value].synthetic))
      return plan_.loops[loop->loop.value].exit ? 1 : 0;
    return 0;
  }
  analysis::WorkBlockId ConcreteEntry(ControlId id) const {
    const auto& node = plan_.nodes[id.value];
    if (const auto* loop = std::get_if<LoopControl>(&node.synthetic)) return plan_.loops[loop->loop.value].header;
    Require(std::holds_alternative<std::monostate>(node.synthetic), Error::kInvalidGraph);
    return node.block;
  }
  analysis::WorkBlockId Destination(ControlId id, std::optional<LoopId> scope,
      const ControlTransferSource& source) {
    Require(id.value < plan_.nodes.size(), Error::kInvalidGraph);
    const auto* transfer = std::get_if<LoopTransfer>(&plan_.nodes[id.value].synthetic);
    if (!transfer) return ConcreteEntry(id);
    Require(Encloses(transfer->loop, scope) && transfer->source == source, Error::kCrossEntry);
    const auto& loop = plan_.loops[transfer->loop.value];
    switch (transfer->kind) {
      case LoopTransferKind::kContinue:
        continued_[transfer->loop.value] = 1; return loop.header;
      case LoopTransferKind::kBreak:
        Require(loop.exit.has_value(), Error::kInvalidGraph);
        exited_[transfer->loop.value] = 1; return *loop.exit;
    }
    throw Error::kInvalidGraph;
  }
  void Arc(ControlId source, std::uint8_t ordinal, ControlId target,
      std::optional<LoopId> scope, EdgePlacement placement) {
    Require(target.value < plan_.nodes.size(), Error::kInvalidGraph);
    targets_[source.value][ordinal] = target;
    if (source.value < graph_.NodeCount()) {
      const analysis::EdgeId id{graph_.Node({source.value}).first_arc.value + ordinal};
      const auto& edge = graph_.Arc({id.value});
      const auto& planned = plan_.edges[id.value];
      Require(planned.edge == id && planned.owner == source && planned.placement == placement &&
          Destination(target, scope, id).value == edge.target.value, Error::kInvalidGraph);
    } else {
      const auto* wrapper = std::get_if<LoopControl>(&plan_.nodes[source.value].synthetic);
      Require(wrapper && plan_.loops[wrapper->loop.value].exit, Error::kInvalidGraph);
      Require(Destination(target, scope, wrapper->loop) == *plan_.loops[wrapper->loop.value].exit, Error::kInvalidGraph);
    }
    if (const auto* loop = std::get_if<LoopControl>(&plan_.nodes[target.value].synthetic))
      ++loop_entries_[loop->loop.value].incoming;
  }
  ControlGraphView graph_;
  std::span<const ScopedControlEntry> entries_;
  const ControlPlan& plan_;
  std::vector<std::uint32_t> indegree_;
  std::vector<LoopEntries> loop_entries_;
  std::vector<ControlTermination> terminations_;
  ControlQuota& quota_;
  std::vector<std::uint8_t> visited_, entered_, continued_, exited_;
  std::vector<std::optional<LoopId>> scopes_, headers_;
  std::vector<Targets> targets_;
  std::vector<RegionCheck> tasks_;
  std::vector<LoopRange> loop_ranges_;
  std::size_t pending_ = 0;
};
}  // namespace

void VerifyControlRegions(ControlGraphView graph, std::span<const ControlNodeId> entries,
    const ControlPlan& plan, ControlQuota& quota) {
  std::vector<ScopedControlEntry> scoped;
  quota.Size(scoped, entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) scoped[i] = {entries[i], {}};
  VerifyControlRegions(graph, scoped, plan, quota);
}
void VerifyControlRegions(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    const ControlPlan& plan, ControlQuota& quota) {
  quota.Admit(1, sizeof(ControlCheck));
  ControlCheck(graph, entries, plan, quota).Run();
}

std::variant<std::uint64_t, ControlError> VerifyControlPlan(
    const analysis::ValueProgram& graph, const ControlPlan& plan, analysis::SemanticBudget budget) {
  if (ScopedNormalPlans::Matches(graph, plan)) {
    if (!budget.work) return Error::kWorkLimit;
    return std::uint64_t{1};
  }
  const MethodPerformanceScope performance(MethodPhase::kControlValidation);
  try {
    Require(graph.phases.empty() && plan.view == ControlViewKind::kNormal, Error::kInvalidGraph);
    ControlQuota quota(budget);
    constexpr ControlNodeId root{0};
    if (plan.forward_regions) {
      if(plan.loops.empty())VerifyForwardControl(graph, plan, quota);
      else VerifyLoopForwardControl(graph,plan,quota);
    }
    else if (plan.switches) VerifySwitchControl(graph, plan, quota);
    else if (plan.forwarding.empty())
      VerifyControlRegions(ControlGraphView{graph}, {&root, 1}, plan, quota);
    else VerifyForwardingControl(graph, plan, quota);
    return budget.work - quota.RemainingWork();
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

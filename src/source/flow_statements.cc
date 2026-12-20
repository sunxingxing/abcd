// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_statements.h"
#include "flow_liveness.h"
#include "tree_checks.h"
#include <stdexcept>
namespace abcd::source {
std::variant<FlowStatements,TreeStructureError> AnalyzeFlowStatements(
    const RecoveryFlow& flow, const FlowCycles& cycles,
    const FlowDemand* demand) {
  try {
    PhaseArena scratch;
    FlowStatements result;
    const auto size=flow.statement_semantics.size();
    RequireTree(size==flow.statements.size(),TreeStructureError::kOwnership);
    RequireTree(cycles.cyclic.empty()||cycles.cyclic.size()==flow.events.size(),TreeStructureError::kOwnership);
    const auto& original_demand = flow.original_evaluation_demand;
    RequireTree(original_demand.empty() || original_demand.size() == flow.expressions.size(),
        TreeStructureError::kOwnership);
    result.rows.resize(size);
    std::pmr::vector<std::uint8_t> seen{&scratch};seen.resize(size);
    // Validate and seed in semantic traversal order; numeric IDs/arena order
    // are irrelevant. Parent publication must precede its owned children.
    for(const auto id:flow.statement_order) {
      RequireTree(id.value<size&&!seen[id.value]&&flow.statement_semantics[id.value],TreeStructureError::kOwnership);
      const auto& statement=*flow.statement_semantics[id.value];
      if(statement.parent)RequireTree(statement.parent->value<size&&seen[statement.parent->value],TreeStructureError::kOwnership);
      if(statement.entry_value)RequireTree(statement.entry_value->value<flow.expressions.size(),TreeStructureError::kOwnership);
      seen[id.value]=1;auto& observation=result.rows[id.value].full;
      switch(statement.completion) {
        case FlowStatementCompletion::kNormal:case FlowStatementCompletion::kJump:break;
        case FlowStatementCompletion::kAbrupt:observation.abrupt=true;break;
        case FlowStatementCompletion::kCleanup:observation.cleanup=true;break;
      }
      switch(statement.progress) {
        case FlowStatementProgress::kFinite:break;
        case FlowStatementProgress::kMayRepeat:
          if(statement.repeat_point) {
            RequireTree(statement.repeat_point->value<flow.events.size()&&cycles.cyclic.size()==flow.events.size(),TreeStructureError::kOwnership);
            observation.repetition=cycles.cyclic[statement.repeat_point->value]!=0;
          }else observation.repetition=true;
          break;
      }
      result.rows[id.value].residual = observation;
    }
    for(std::size_t i=0;i<size;++i) {RequireTree(bool(flow.statement_semantics[i])==bool(seen[i]),TreeStructureError::kOwnership);}
    // Statement retention consumes the same observable roots as cleanup.
    // A caller can lend the demand product for this immutable flow. Standalone
    // callers compute it only when an expression region can consume it.
    std::optional<FlowDemand> owned_demand;
    if (!demand && !flow.discarded.empty()) {
      auto analyzed = AnalyzeFlowDemand(flow);
      if (const auto* error = std::get_if<TreeStructureError>(&analyzed)) return *error;
      owned_demand.emplace(std::get<FlowDemand>(std::move(analyzed)));
      demand = &*owned_demand;
    }
    if (demand) RequireTree(demand->owner == &flow && demand->retained.size() == flow.discarded.size(),
                            TreeStructureError::kOwnership);
    const auto merge=[](StatementObservations& to,const StatementObservations& from) {
      if(from.evaluation==ExpressionEvaluation::kRequired)to.evaluation=ExpressionEvaluation::kRequired;
      to.definitions|=from.definitions;to.abrupt|=from.abrupt;to.cleanup|=from.cleanup;
      to.repetition|=from.repetition;to.suspension|=from.suspension;to.demanded|=from.demanded;
    };
    for(const auto& event:flow.events) {
      if(!event.owner)continue;
      RequireTree(event.owner->value<size&&seen[event.owner->value],TreeStructureError::kOwnership);
      RequireTree(!event.entry_evaluation||flow.statement_semantics[event.owner->value]->entry_value.has_value(),TreeStructureError::kOwnership);
      auto& observation=result.rows[event.owner->value].full;
      if(event.effect==ExpressionEvaluation::kRequired)observation.evaluation=ExpressionEvaluation::kRequired;
      // A condition can own a required correspondence even when its value
      // is consumed by a branch instead of a discarded-expression region.
      if (event.expression) RequireTree(event.expression->value < flow.expressions.size(),
          TreeStructureError::kOwnership);
      if (event.discarded)
        RequireTree(demand && event.discarded->value < demand->retained.size(), TreeStructureError::kOwnership);
      const bool demanded = (event.discarded && demand->retained[event.discarded->value]) ||
          (!original_demand.empty() && event.expression && original_demand[event.expression->value]);
      observation.demanded|=demanded;
      observation.definitions|=event.definition.has_value();
      observation.suspension|=event.kind==FlowEventKind::kSuspend;
      if(!event.entry_evaluation) {
        StatementObservations local;local.evaluation=event.effect;local.definitions=event.definition.has_value();
        local.demanded=demanded;local.suspension=event.kind==FlowEventKind::kSuspend;merge(result.rows[event.owner->value].residual,local);
      }
    }
    // Resolve all local jump consumers through indexed semantic boundaries.
    // A forest activation stack gives the nearest owning normal exit in O(1)
    // per query; difference accumulation marks intervening regions, not the
    // consumer or its ancestors. No target set union or ancestor walk per jump.
    struct Jump {FlowPoint target;std::optional<std::size_t> next;};
    std::pmr::vector<Jump> jumps{&scratch};
    std::pmr::vector<std::optional<std::size_t>> queries{&scratch};
    std::pmr::vector<std::int64_t> delta{&scratch};
    for(const auto& edge:flow.edges) {
      if(!edge.active)continue;
      RequireTree(edge.from.value<flow.events.size()&&edge.to.value<flow.events.size(),TreeStructureError::kTarget);
      const auto owner=flow.events[edge.from.value].owner;if(!owner)continue;
      RequireTree(owner->value<size&&seen[owner->value],TreeStructureError::kOwnership);
      StatementObservations local;auto& observation=local;
      switch(edge.completion) {
        case FlowCompletion::kNormal:case FlowCompletion::kTaken:case FlowCompletion::kNotTaken:break;
        case FlowCompletion::kJump:
          if (queries.empty()) queries.resize(size);
          jumps.push_back({edge.to, queries[owner->value]});
          queries[owner->value] = jumps.size() - 1;
          break;
        case FlowCompletion::kThrow:case FlowCompletion::kReturn:observation.abrupt=true;break;
        case FlowCompletion::kResumeNext:observation.suspension=true;break;
        case FlowCompletion::kResumeThrow:case FlowCompletion::kResumeReturn:
          observation.suspension=true;observation.abrupt=true;break;
        case FlowCompletion::kConservativeCleanup:observation.cleanup=true;break;
      }
      merge(result.rows[owner->value].full,local);
      // A retained entry expression preserves its throw/suspend completions.
      // Cleanup and jumps remain conservative independent obligations.
      if(flow.events[edge.from.value].entry_evaluation) {
        switch(edge.completion) {
          case FlowCompletion::kThrow:case FlowCompletion::kResumeNext:case FlowCompletion::kResumeThrow:case FlowCompletion::kResumeReturn:
            local.abrupt=false;local.suspension=false;break;
          case FlowCompletion::kNormal:case FlowCompletion::kTaken:case FlowCompletion::kNotTaken:
          case FlowCompletion::kJump:case FlowCompletion::kReturn:case FlowCompletion::kConservativeCleanup:break;
        }
      }
      merge(result.rows[owner->value].residual,local);
    }
    if (!jumps.empty()) {
      delta.resize(size);
      std::pmr::vector<std::optional<StmtId>> children{&scratch}, siblings{&scratch}, exits{&scratch}, previous{&scratch};
      children.resize(size);siblings.resize(size);previous.resize(size);exits.resize(flow.events.size());
      for(const auto id:flow.statement_order) {
        const auto& statement=*flow.statement_semantics[id.value];
        if(statement.normal_exit)RequireTree(statement.normal_exit->value<exits.size(),TreeStructureError::kTarget);
        if(statement.parent){siblings[id.value]=children[statement.parent->value];children[statement.parent->value]=id;}
      }
      struct Frame {StmtId id;std::optional<StmtId> child;bool entered=false;};
      std::pmr::vector<Frame> stack{&scratch};stack.resize(size);
      for(const auto root:flow.statement_order) {
        if(flow.statement_semantics[root.value]->parent)continue;
        std::size_t depth=1;stack[0]={root,children[root.value]};
        while(depth) {
          auto& frame=stack[depth-1];const auto exit=flow.statement_semantics[frame.id.value]->normal_exit;
          if(!frame.entered) {
            frame.entered=true;
            if(exit){previous[frame.id.value]=exits[exit->value];exits[exit->value]=frame.id;}
            for(auto at=queries[frame.id.value];at;at=jumps[*at].next) {
              ++delta[frame.id.value];if(const auto consumer=exits[jumps[*at].target.value])--delta[consumer->value];
            }
          }
          if(frame.child){const auto child=*frame.child;frame.child=siblings[child.value];stack[depth++]={child,children[child.value]};continue;}
          if(exit)exits[exit->value]=previous[frame.id.value];--depth;
        }
      }
    }
    for(const auto id:flow.statement_order) {
      if(flow.statement_semantics[id.value]->completion==FlowStatementCompletion::kJump&&(queries.empty()||!queries[id.value]))
        result.rows[id.value].full.abrupt=result.rows[id.value].residual.abrupt=true; // Missing modeled route is not normal completion.
    }
    for(auto at=flow.statement_order.rbegin();at!=flow.statement_order.rend();++at) {
      const auto& statement=*flow.statement_semantics[at->value];if(!statement.parent)continue;
      const auto& child=result.rows[at->value].full;auto& parent=result.rows[statement.parent->value].full;
      merge(parent,child);merge(result.rows[statement.parent->value].residual,child);
      if (!delta.empty()) delta[statement.parent->value]+=delta[at->value];
    }
    if (!delta.empty()) for(const auto id:flow.statement_order){RequireTree(delta[id.value]>=0,TreeStructureError::kOwnership);result.rows[id.value].full.abrupt|=delta[id.value]>0;result.rows[id.value].residual.abrupt|=delta[id.value]>0;}
    return result;
  } catch(TreeStructureError error) {return error;
  } catch(const std::bad_alloc&) {return TreeStructureError::kResourceLimit;
  } catch(const std::length_error&) {return TreeStructureError::kResourceLimit;}
}
std::variant<FlowStatements,TreeStructureError> AnalyzeFlowStatements(
    const RecoveryFlow& flow) {
  try {
    bool needed=false;
    for(const auto& statement:flow.statement_semantics){needed|=statement&&statement->repeat_point.has_value();}
    FlowCycles cycles;
    if(needed) {
      auto analyzed=AnalyzeFlowCycles(flow);if(const auto* error=std::get_if<TreeStructureError>(&analyzed))return *error;
      cycles=std::get<FlowCycles>(std::move(analyzed));
    }
    auto analyzed=AnalyzeFlowStatements(flow,cycles);if(const auto* error=std::get_if<TreeStructureError>(&analyzed))return *error;
    auto result=std::get<FlowStatements>(std::move(analyzed));
    return result;
  }catch(TreeStructureError error){return error;
  }catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;
  }catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}

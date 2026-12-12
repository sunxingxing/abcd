// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "original_flow.h"
#include "concurrent_async.h"
#include "original_inputs.h"
#include "tree_flow.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <bit>
#include <type_traits>
namespace abcd::source {
void OriginalIteratorStorage::Emplace(TreeCheckBudget& budget) {
  RequireTree(!value_, TreeStructureError::kOwnership);
  budget.Step();
  budget.Admit(sizeof(OriginalIterations), 1);
  value_ = std::make_unique<OriginalIterations>();
}

namespace {
analysis::ValueKinds Kinds(const OriginalFlow& original,const analysis::ValueOperand& operand) {
  return std::visit([&](const auto& value) {
    using T=std::decay_t<decltype(value)>;using K=analysis::ValueKinds;
    if constexpr(std::is_same_v<T,analysis::ValueId>) {
      RequireTree(value.value<original.values.size(),TreeStructureError::kOwnership);
      return original.values[value.value].domain;
    } else if constexpr(std::is_same_v<T,analysis::IntegerLiteral>||std::is_same_v<T,analysis::Float64Bits>)return K::Number();
    else {
      static_assert(std::is_same_v<T,analysis::SpecialValue>);
      switch(value) {
        case analysis::SpecialValue::kUndefined:return K::Language();
        case analysis::SpecialValue::kNull:return K::ZeroOrOnePrimitive();
        case analysis::SpecialValue::kTrue:case analysis::SpecialValue::kFalse:return K::Boolean();
        case analysis::SpecialValue::kNaN:case analysis::SpecialValue::kInfinity:return K::Number();
      }
    }
  },operand);
}
}
std::shared_ptr<OriginalFlow> RetainOriginalFlow(const analysis::ValueProgram& graph,
    const FunctionTree& tree,TreeFlow& flow,TreeCheckBudget& budget) {
  auto result=std::allocate_shared<OriginalFlow>(RecoveryAllocator<OriginalFlow>{budget});
  result->guarded_catches=graph.guarded_catches;
  result->environment_renewal = graph.environment_renewal;
  result->identity=tree.identity;result->method=tree.method;
  result->value_revision=graph.revision;result->cfg_revision=graph.cfg_revision;
  result->requires_ark_generator = flow.requires_ark_generator;
  result->statements=tree.statements.size();result->bindings=tree.symbols.size();
  auto& scratch = *std::pmr::new_delete_resource();
  const auto copy=[&](auto& target,const auto& input) {
    budget.Array(target,input.size());std::copy(input.begin(),input.end(),target.begin());
  };
  copy(result->values,graph.values);copy(result->uses,graph.uses);
  copy(result->blocks,graph.blocks);copy(result->edges,graph.edges);
  result->edge_controls=std::move(flow.edge_controls);
  result->inactive_regions=std::move(flow.inactive_regions);
  result->exception_regions=std::move(flow.exception_regions);
  result->yield_throw_relays=std::move(flow.yield_throw_relays);
  copy(result->exceptional_exits,graph.exceptional_exits);copy(result->phases,graph.phases);copy(result->origins,graph.origins);
  bool causes=false;
  for(const auto& exit:graph.exceptional_exits) {
    budget.Step();RequireTree(exit.op.value<graph.ops.size(),TreeStructureError::kOwnership);
    if(graph.ops[exit.op.value].exception_cause!=analysis::ExceptionCause::kUnclassified){causes=true;break;}
  }
  if(causes) {
    budget.Array(result->exception_causes,graph.exceptional_exits.size());
    for(std::size_t i=0;i<graph.exceptional_exits.size();++i) {
      budget.Step();const auto op=graph.exceptional_exits[i].op;
      RequireTree(op.value<graph.ops.size(),TreeStructureError::kOwnership);
      result->exception_causes[i]=graph.ops[op.value].exception_cause;
    }
  }
  // Async notification correspondence has finished its flow validation.
  result->notifications=std::move(flow.notifications);
  result->concurrent_async = tree.concurrent && tree.concurrent->Async();
  if (tree.concurrent && !result->concurrent_async) {
    budget.Array(result->concurrent_operations,graph.ops.size());
    for(std::size_t i=0;i<graph.ops.size();++i){budget.Step();result->concurrent_operations[i]=graph.ops[i].operation;}
  }
  copy(result->enumerations,flow.enumerations);
  copy(result->forwarded_operations,flow.forwarded_operations);
  copy(result->forwarded_blocks,flow.forwarded_blocks);
  result->enumeration_steps.plan = std::move(flow.enumeration_steps);
  if(!result->enumerations.empty()) {
    budget.Step(tree.statements.size());
    std::pmr::vector<std::optional<std::uint32_t>> owners(tree.statements.size(), &scratch);
    for (std::uint32_t i = 0; i < result->enumerations.size(); ++i) {
      budget.Step(); const auto& loop = result->enumerations[i];
      owners[loop.statement.value] = i;
      if (loop.exhaustion_scope) owners[loop.exhaustion_scope->value] = i;
    }
    budget.Admit(flow.control_statements.size(),sizeof(OriginalEnumerationExit));
    result->enumeration_exits.reserve(flow.control_statements.size());
    budget.Admit(result->enumeration_exits.capacity()-flow.control_statements.size(),sizeof(OriginalEnumerationExit));
    for(std::size_t i=0;i<flow.control_statements.size();++i) {
      budget.Step(); if(!flow.forwarded_controls.empty()&&flow.forwarded_controls[i])continue;
      if(!flow.enumeration_controls.empty()&&flow.enumeration_controls[i])continue;
      const auto statement=flow.control_statements[i]; const auto& node=tree.statements[statement.value];
      if(const auto* jump=std::get_if<ContinueStmt>(&node.statement);jump&&owners[jump->target.value])
        result->enumeration_exits.push_back({statement,*owners[jump->target.value],LoopTransferKind::kContinue,node.origin});
      if(const auto* jump=std::get_if<BreakStmt>(&node.statement);jump&&owners[jump->target.value])
        result->enumeration_exits.push_back({statement,*owners[jump->target.value],LoopTransferKind::kBreak,node.origin});
    }
  }
  // Transfer the verified definitions; TreeFlow already charged this storage.
  result->definitions=std::move(flow.definitions);
  result->declarations=OriginalDefinitions<StmtId>(tree.statements.size());
  if(!flow.cell_bindings.empty()) {
    result->cells.emplace();result->cells->bindings=std::move(flow.cell_bindings);
    budget.Array(result->cells->references,graph.ops.size());
  }
  if(!flow.catch_parameters.empty()) {
    RequireTree(flow.catch_parameters.size()==graph.values.size(),TreeStructureError::kOwnership);
    budget.Array(result->catches,tree.symbols.size());
    budget.Step(tree.symbols.size());
    std::pmr::vector<std::optional<StmtId>> bodies(tree.symbols.size(), &scratch);
    for(const auto statement:flow.tries) {
      budget.Step();if(!statement)continue; // Fresh TreeFlow checked each forwarded route independently.
      const auto& clause=std::get<TryStmt>(tree.statements[statement->value].statement).handler;
      RequireTree(clause&&clause->parameter.value<bodies.size()&&!bodies[clause->parameter.value],TreeStructureError::kOwnership);
      bodies[clause->parameter.value]=clause->body;
    }
    for(std::size_t i=0;i<flow.catch_parameters.size();++i) {
      budget.Step();const auto binding=flow.catch_parameters[i];if(!binding)continue;
      const auto* caught=std::get_if<analysis::CatchDefinition>(&graph.values[i].origin);
      RequireTree(caught&&binding->value<bodies.size()&&bodies[binding->value]&&!result->catches[binding->value],TreeStructureError::kOwnership);
      result->catches[binding->value]=OriginalCatchBinding{analysis::ValueId{static_cast<std::uint32_t>(i)},caught->block,*bodies[binding->value]};
    }
  }
  budget.Array(result->operations,graph.ops.size());
  budget.Array(result->input_ranges,tree.expressions.size());
  RequireTree(flow.expressions.size()==graph.ops.size()&&flow.statements.size()==graph.ops.size(),TreeStructureError::kOwnership);
  for(std::size_t i=0;i<graph.ops.size();++i) {
    budget.Step();const auto& op=graph.ops[i];
    result->operations[i]={op.block,op.first_use,op.use_count,op.result,op.normal,
        op.before_throw,op.exceptional,op.life,op.origin,flow.expressions[i],flow.statements[i]};
    if (result->concurrent_async) result->operations[i].concurrent_async = ConcurrentAsyncKind(op.operation);
    if (const auto* enumeration=std::get_if<analysis::ValueEnumeration>(&op.operation)) result->operations[i].enumeration=enumeration->action;
    result->operations[i].forwarding_throw=(std::get_if<analysis::ValueThrow>(&op.operation) && std::get<analysis::ValueThrow>(op.operation).kind==analysis::ThrowKind::kValue);
    result->operations[i].scope_pop=std::holds_alternative<analysis::ValueEnvironmentPop>(op.operation);
    if(op.life==analysis::ValueLife::kLive&&flow.statements[i] &&
        (!flow.for_of || (!flow.for_of->view.close_blocks[op.block.value] && (flow.for_of->view.forwarding.operations.empty() || !flow.for_of->view.forwarding.operations[i]))) &&
        (result->forwarded_operations.empty() || !result->forwarded_operations[i])) {
      if(const auto* thrown=std::get_if<analysis::ValueThrow>(&op.operation);thrown&&thrown->kind==analysis::ThrowKind::kValue)result->operations[i].statement_kind=OriginalStatementKind::kThrow;
      else if(std::holds_alternative<analysis::ValueReturn>(op.operation))result->operations[i].statement_kind=OriginalStatementKind::kReturn;
      else if(std::holds_alternative<analysis::ValueDebugger>(op.operation))result->operations[i].statement_kind=OriginalStatementKind::kNormal;
    }
  }
  return result;
}
// Check retained original edges and operations for this immutable input.
// Dead flags alone cannot authorize omission of a handler.
void VerifyInactiveOriginalRegions(const OriginalFlow& original, TreeCheckBudget& budget) {
  using namespace analysis;
  if (original.inactive_regions.empty() && original.exception_regions.empty()) return;
  constexpr auto error = TreeStructureError::kOwnership;
  RequireTree(original.phases.size()==original.blocks.size()&&!original.blocks.empty(),error);
  std::vector<std::uint8_t> marks; std::vector<WorkBlockId> pending;
  budget.Array(marks,original.blocks.size()); budget.Array(pending,original.blocks.size());
  std::size_t end=1; pending[0]={0}; marks[0]=1;
  for(std::size_t head=0;head<end;++head) {
    budget.Step();const auto b=pending[head];const auto& block=original.blocks[b.value];
    RequireTree(block.first_edge.value<=original.edges.size()&&block.edge_count<=original.edges.size()-block.first_edge.value,error);
    for(std::size_t e=block.first_edge.value;e<block.first_edge.value+block.edge_count;++e) {
      budget.Step();const auto& edge=original.edges[e];RequireTree(edge.source==b&&edge.target.value<marks.size(),error);
      if(!marks[edge.target.value]){marks[edge.target.value]=1;pending[end++]=edge.target;}
    }
  }
  std::size_t count=0;
  for(const auto& phase:original.phases){budget.Step();count=std::max(count,std::size_t(phase.instruction.value)+1);}
  // A phase per instruction bounds allocation even for malformed indices.
  RequireTree(count<=original.phases.size(),error);
  std::vector<std::uint32_t> live,pure,throwing;
  budget.Array(live,count+1);budget.Array(pure,count+1);budget.Array(throwing,count+1);
  for(std::size_t b=0;b<original.phases.size();++b) {
    budget.Step();const auto& phase=original.phases[b];
    RequireTree(bool(marks[b])==(phase.reachability==PhaseReachability::kReachable),error);
    if(!marks[b])continue;
    const auto i=phase.instruction.value;live[i+1]=1;
    if(phase.phase!=ExceptionPhase::kBefore)continue;
    RequireTree(phase.operation&&phase.operation->value<original.operations.size(),error);
    const auto& op=original.operations[phase.operation->value];
    RequireTree(op.block==WorkBlockId{static_cast<std::uint32_t>(b)},error);
    if(op.exceptional==ExceptionalCompletion::kImpossible)pure[i+1]=1;else throwing[i+1]=1;
  }
  for(std::size_t i=1;i<=count;++i){budget.Step();live[i]+=live[i-1];pure[i]+=pure[i-1];throwing[i]+=throwing[i-1];}
  std::vector<std::uint32_t> entered;budget.Array(entered,original.exception_regions.size());
  for(const auto& exit:original.exceptional_exits) {
    budget.Step();if(!exit.handler)continue;
    const auto r=exit.handler->dispatch.region.value;
    RequireTree(r<entered.size(),error);++entered[r];
  }
  const bool has_shared = std::ranges::any_of(original.inactive_regions, [&](const auto& region) {
    budget.Step(); return region.shared_handler.has_value();
  });
  if (has_shared) {
    // The per-phase reachability marks are dead. Reuse their storage for a
    // saturated count of the distinct entered region IDs at each catch PC.
    budget.Step(count); std::fill_n(marks.begin(), count, 0);
    for (std::size_t r = 0; r < entered.size(); ++r) {
      budget.Step();
      if (!entered[r]) continue;
      const auto start = original.exception_regions[r].handler.begin.value;
      RequireTree(start < count, error);
      if (marks[start] < 2) ++marks[start];
    }
  }
  std::size_t inactive=0;
  for(std::uint32_t id=0;id<original.exception_regions.size();++id) {
    budget.Step();const auto& region=original.exception_regions[id];
    const auto a=region.body.begin.value,z=region.body.end.value,h=region.handler.begin.value,t=region.handler.end.value;
    // An empty catch at its join is [h, h), and a zero-length protected range
    // is admitted only as an inactive region (checked below).
    RequireTree(a<=z&&z<=h&&h<=t&&t<=count,error);
    const bool omitted = inactive < original.inactive_regions.size() &&
        original.inactive_regions[inactive].region == TryId{id};
    if (!omitted) {
      RequireTree(a < z && (entered[id] || live[t] != live[h]), error);
      continue;
    }
    const auto& r = original.inactive_regions[inactive++];
    RequireTree(!entered[id] && r.body == region.body && r.handler == region.handler &&
        r.nonthrowing == pure[z] - pure[a] && r.dispatched_elsewhere == throwing[z] - throwing[a] &&
        r.unreachable == z - a - r.nonthrowing - r.dispatched_elsewhere, error);
    if (live[t] == live[h]) {
      RequireTree(!r.shared_handler, error);
      continue;
    }
    RequireTree(r.shared_handler && h < count && marks[h] == 1 && r.shared_handler->value < entered.size() &&
        entered[r.shared_handler->value] &&
        original.exception_regions[r.shared_handler->value].handler.begin == region.handler.begin, error);
  }
  RequireTree(inactive==original.inactive_regions.size(),error);
}
void OriginalInputBuilder::Record(const analysis::ValueOperand& operand,
    const analysis::ValueOperand& resolved,ExprId expression,
    std::optional<analysis::UseId> occurrence) {
  budget_.Step();
  RequireTree(expression.value < flow_.input_ranges.size(), TreeStructureError::kOwnership);
  if(const auto* value=std::get_if<analysis::ValueId>(&resolved))
    RequireTree(value->value < flow_.values.size(), TreeStructureError::kOwnership);
  // Keep small methods compact. At most one KiB of row storage may use
  // geometric growth; larger method suffixes use segmented allocations.
  constexpr std::size_t kFlatInputBytes = 1024;
  constexpr auto kFlatInputRows = std::bit_floor(kFlatInputBytes / sizeof(OriginalInput));
  auto input = OriginalInput{expression, operand, resolved, occurrence};
  if (first_.size() < kFlatInputRows) {
    first_.push_back(std::move(input));
  } else {
    if (!following_) following_.emplace();
    following_->push_back(std::move(input));
  }
}
void OriginalInputBuilder::Finish() {
  const auto count = first_.size() + (following_ ? following_->size() : 0);
  if (!count) return;
  RequireTree(flow_.inputs.empty(), TreeStructureError::kOwnership);
  const auto count_input = [&](const OriginalInput& input) {
    budget_.Step();
    ++flow_.input_ranges[input.expression.value].count;
  };
  for (const auto& input : first_) count_input(input);
  if (following_) for (const auto& input : *following_) count_input(input);
  std::size_t next = 0;
  for (auto& range : flow_.input_ranges) {
    budget_.Step();
    range.first = next;
    next += range.count;
    range.count = 0;
  }
  budget_.Array(flow_.inputs, count);
  const auto move_input = [&](OriginalInput& input) {
    budget_.Step();
    auto& range = flow_.input_ranges[input.expression.value];
    flow_.inputs[range.first + range.count++] = std::move(input);
  };
  for (auto& input : first_) move_input(input);
  std::vector<OriginalInput>{}.swap(first_);
  if (following_) {
    for (auto& input : *following_) move_input(input);
    following_.reset();
  }
}
void CheckOriginalFlow(const FunctionTree& tree,const OriginalFlow& original) {
  RequireTree(original.identity==tree.identity&&original.method==tree.method&&
      original.value_revision==tree.value_revision&&original.cfg_revision==tree.cfg_revision&&
      original.input_ranges.size()==tree.expressions.size()&&
      (original.action_region_members.empty()||original.action_region_members.size()==original.operations.size())&&
      (original.definitions.empty()||original.definitions.size()==tree.expressions.size())&&
      (original.declarations.empty()||original.declarations.size()==tree.statements.size())&&
      (original.catches.empty()||original.catches.size()==tree.symbols.size())&&
      (original.exception_causes.empty()||original.exception_causes.size()==original.exceptional_exits.size())&&
      (!original.cells||original.cells->references.size()==original.operations.size())&&
      (!original.environments||(original.environments->revision==original.value_revision&&
        original.environments->cfg_revision==original.cfg_revision&&
        original.environments->flow.before.size()==original.operations.size()&&
        original.environments->normal_after.size()==original.operations.size()))&&
      (original.edge_controls.empty()||original.edge_controls.size()==original.edges.size())&&
      original.statements==tree.statements.size()&&original.bindings==tree.symbols.size(),TreeStructureError::kOwnership);
}
const OriginalActionRegion* FindOriginalActionRegion(const OriginalFlow& original,analysis::OpId operation) {
  if(operation.value>=original.action_region_members.size())return nullptr;
  const auto id=original.action_region_members[operation.value];
  if(!id||id->value>=original.action_regions.size())return nullptr;
  const auto& region=original.action_regions[id->value];
  for(const auto endpoint:{region.entry,region.exit,region.result})
    if(endpoint.value>=original.action_region_members.size()||
        original.action_region_members[endpoint.value]!=id||
        original.operations[endpoint.value].life!=analysis::ValueLife::kLive)return nullptr;
  if(!original.phases.empty()) {
    if(!region.commit||region.commit->value>=original.phases.size())return nullptr;
    const auto& completion=original.phases[region.commit->value];
    if(completion.operation!=region.exit||completion.phase!=analysis::ExceptionPhase::kCommit)return nullptr;
  }
  return &region;
}
std::optional<OriginalResult> FindOriginalResult(const OriginalFlow& original,analysis::OpId id) {
  RequireTree(id.value<original.operations.size(),TreeStructureError::kOwnership);
  const auto& operation=original.operations[id.value];
  if(operation.life!=analysis::ValueLife::kLive||!operation.result)return {};
  const auto* region=FindOriginalActionRegion(original,id);
  const auto expression=region&&region->result==id?std::optional{region->expression}:operation.result_expression;
  if(!expression)return {};
  RequireTree(operation.result->value<original.values.size(),TreeStructureError::kOwnership);
  const auto& value=original.values[operation.result->value];
  if(value.life!=analysis::ValueLife::kLive)return {};
  const auto* result=std::get_if<analysis::OpResult>(&value.origin);
  if(region&&!original.phases.empty()) {
    if(!region->commit)return {};
    return OriginalResult{*operation.result,*expression,value.domain,region->commit,region->exit};
  }
  return OriginalResult{*operation.result,*expression,value.domain,result?result->commit:std::nullopt,id};
}
analysis::ValueKinds OriginalDefinitionKinds(const OriginalFlow& original,const OriginalSourceDefinition& definition) {
  return std::visit([&](const auto& origin) {
    using T=std::decay_t<decltype(origin)>;
    if constexpr(std::is_same_v<T,OriginalSavedDefinition>)return Kinds(original,origin.operand);
    else if constexpr(std::is_same_v<T,OriginalResultDefinition>) {
      const auto result=FindOriginalResult(original,origin.operation);
      if(!result||result->value!=origin.value||result->expression!=definition.input)return analysis::ValueKinds{};
      return result->kinds;
    } else {
      static_assert(std::is_same_v<T,OriginalPhiDefinition>||std::is_same_v<T,OriginalCatchDefinition>);
      return Kinds(original,analysis::ValueOperand{origin.value});
    }
  },definition.origin);
}
analysis::ValueKinds OriginalOperandKinds(const OriginalFlow& original,const analysis::ValueOperand& value) {
  return Kinds(original,value);
}
}  // namespace abcd::source

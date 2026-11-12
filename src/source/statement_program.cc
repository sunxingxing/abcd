#include "statement_program.h"
#include <limits>
namespace abcd::source {
namespace {
struct Pending { StmtId statement; StatementSuccessor next; };
struct Visit { StatementProgramId node; bool finish; };
}
StatementProgram BuildStatementProgram(const FunctionTree& tree,TreeCheckBudget& budget) {
  StatementProgram result;const auto count=tree.statements.size();
  // Each original statement, at most one lexical exit per block, and the
  // analysis-only root. Arity/capacity follows AST ownership, not input size.
  constexpr std::size_t kNodesPerStatement=2;
  RequireTree(count<(std::numeric_limits<std::uint32_t>::max()-1)/kNodesPerStatement,TreeStructureError::kResourceLimit);
  budget.Array(result.nodes,kNodesPerStatement*count+1);
  std::vector<Pending> pending;std::vector<StatementProgramId> roots;
  std::vector<std::uint8_t> seen,bound;
  budget.Array(pending,count);budget.Array(roots,count);budget.Array(seen,count);budget.Array(bound,tree.scopes.size());
  for(const auto& symbol:tree.symbols){budget.Step();bound.at(symbol.scope.value)=1;}
  if(tree.capture_scope)bound.at(tree.capture_scope->value)=1;
  std::size_t used=count,root_count=0,size=0;
  for(std::size_t i=0;i<count;++i) {
    budget.Step();std::optional<StmtId> body;
    const auto& statement=tree.statements[i].statement;
    if(const auto* loop=std::get_if<LoopStmt>(&statement))body=loop->body;
    else if(const auto* loop=std::get_if<ForInStmt>(&statement))body=loop->body;
    else if(const auto* loop=std::get_if<ForOfStmt>(&statement))body=loop->body;
    if(body) {
      roots[root_count++]={body->value};
      pending[size++]={*body,StatementTransfer{StatementTransferKind::kContinue,StmtId{static_cast<std::uint32_t>(i)}}};
    }
  }
  const auto enqueue=[&](StmtId id,StatementSuccessor next) {
    RequireTree(size<pending.size(),TreeStructureError::kOwnership);pending[size++]={id,next};
  };
  while(size) {
    budget.Step();const auto task=pending[--size];const auto id=task.statement;
    RequireTree(id.value<count&&!seen[id.value],TreeStructureError::kOwnership);seen[id.value]=1;
    auto& node=result.nodes[id.value];node.statement=id;node.successors[0]=task.next;
    const auto& syntax=tree.statements[id.value].statement;
    if(const auto* block=std::get_if<BlockStmt>(&syntax)) {
      const bool boundary=block->label || bound.at(block->scope.value);
      node.kind=boundary ? StatementProgramKind::kBarrier : StatementProgramKind::kTransparent;
      auto next=task.next;
      if(boundary && std::holds_alternative<StatementProgramId>(next)) {
        RequireTree(used<result.nodes.size(),TreeStructureError::kOwnership);
        const StatementProgramId exit{static_cast<std::uint32_t>(used++)};
        result.nodes[exit.value].successors[0]=next;next=exit;
      }
      for(std::uint32_t j=block->child_count;j-->0;) {
        budget.Step();const auto child=tree.children.at(block->first_child+j);enqueue(child,next);next=StatementProgramId{child.value};
      }
      node.successors[0]=next;
    } else if(const auto* branch=std::get_if<IfStmt>(&syntax)) {
      node.kind=StatementProgramKind::kDecision;node.successors[0]=StatementProgramId{branch->consequent.value};
      node.successors[1]=branch->alternate ? StatementSuccessor{StatementProgramId{branch->alternate->value}} : task.next;
      enqueue(branch->consequent,task.next);if(branch->alternate)enqueue(*branch->alternate,task.next);
    } else if(std::holds_alternative<ExpressionStmt>(syntax))node.kind=StatementProgramKind::kExpression;
    else if(const auto* transfer=std::get_if<ContinueStmt>(&syntax)) {
      node.kind=StatementProgramKind::kTransfer;node.successors[0]=StatementTransfer{StatementTransferKind::kContinue,transfer->target};
    } else if(const auto* transfer=std::get_if<BreakStmt>(&syntax)) {
      node.kind=StatementProgramKind::kTransfer;node.successors[0]=StatementTransfer{StatementTransferKind::kBreak,transfer->target};
    }
    // Other statements retain their actual normal successor for dominance,
    // but no expression summary. Nested loops have separate program roots;
    // no handler/finalizer or iteration protocol is crossed by this adapter.
  }
  const StatementProgramId root{static_cast<std::uint32_t>(used++)};result.nodes.resize(used);
  std::vector<std::uint32_t> offsets;std::vector<analysis::BlockId> edges;
  budget.Array(offsets,used+1);budget.Array(edges,2*used+root_count);
  std::size_t edge_count=0;
  for(std::size_t i=0;i<used;++i) {
    budget.Step();offsets[i]=static_cast<std::uint32_t>(edge_count);
    if(i==root.value)for(std::size_t j=0;j<root_count;++j)edges[edge_count++]={roots[j].value};
    else for(const auto& next:result.nodes[i].successors)if(const auto* target=std::get_if<StatementProgramId>(&next))edges[edge_count++]={target->value};
  }
  offsets.back()=static_cast<std::uint32_t>(edge_count);edges.resize(edge_count);
  const auto remaining=budget.Remaining();auto analyzed=analysis::BuildDominators({offsets,edges},{root.value},{remaining.bytes,remaining.work});
  if(const auto* error=std::get_if<analysis::DominatorError>(&analyzed)) {
    switch(*error) {
      case analysis::DominatorError::kWorkLimit:throw TreeStructureError::kWorkLimit;
      case analysis::DominatorError::kResourceLimit:throw TreeStructureError::kResourceLimit;
      case analysis::DominatorError::kEmptyGraph:case analysis::DominatorError::kInvalidEntry:
      case analysis::DominatorError::kInvalidEdge:throw TreeStructureError::kOwnership;
    }
  }
  result.dominators=std::get<analysis::DominatorTree>(std::move(analyzed));
  budget.Admit(result.dominators.work.allocated_bytes,1);budget.Step(result.dominators.work.steps);
  std::vector<Visit> visits;std::vector<std::uint8_t> colors;
  budget.Array(visits,2*used);budget.Array(colors,used);budget.Array(result.postorder,used);
  size=0;std::size_t ordered=0;visits[size++]={root,false};
  while(size) {
    budget.Step();const auto visit=visits[--size];const auto id=visit.node.value;
    if(visit.finish){colors[id]=2;result.postorder[ordered++]=visit.node;continue;}
    if(colors[id]==2)continue;
    RequireTree(colors[id]==0,TreeStructureError::kOwnership);colors[id]=1;visits[size++]={visit.node,true};
    for(auto edge=offsets[id];edge<offsets[id+1];++edge) {
      budget.Step();RequireTree(size<visits.size(),TreeStructureError::kOwnership);visits[size++]={{edges[edge].value},false};
    }
  }
  result.postorder.resize(ordered);return result;
}
}

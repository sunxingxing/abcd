// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "statement_program.h"
#include <algorithm>
#include <limits>
#include "../analysis/dominator_builder.h"
namespace abcd::source {
namespace {
struct Pending { StmtId statement; StatementSuccessor next; ScopeId bound_scope; };
struct Visit { StatementProgramId node; bool finish; };

// The root supplies separate lexical entries. Other rows borrow the typed
// successors directly. Terminal transfers and stops have no graph successor.
struct StatementAdjacency {
  std::span<const StatementProgramNode> nodes;
  std::span<const StatementProgramId> roots;
  std::span<const std::uint32_t> incoming_offsets;
  std::span<const analysis::BlockId> incoming;

  std::size_t Size() const { return nodes.size(); }
  bool Valid(std::size_t) const { return true; }
  std::size_t Count(std::size_t node) const {
    if (node + 1 == Size()) return roots.size();
    const auto& next = nodes[node].successors;
    return std::holds_alternative<StatementProgramId>(next[0]) +
        std::holds_alternative<StatementProgramId>(next[1]);
  }
  analysis::BlockId Target(std::size_t node, std::size_t ordinal) const {
    if (node + 1 == Size()) return {roots[ordinal].value};
    const auto& next = nodes[node].successors;
    if (ordinal != 0 || !std::holds_alternative<StatementProgramId>(next[0]))
      return {std::get<StatementProgramId>(next[1]).value};
    return {std::get<StatementProgramId>(next[0]).value};
  }
  bool Exits(std::size_t node, std::size_t degree) const {
    return degree == 0 || (nodes[node].kind == StatementProgramKind::kDecision && degree < 2);
  }
  std::size_t PredecessorCount(std::uint32_t node) const {
    return incoming_offsets[node + 1] - incoming_offsets[node];
  }
  std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
    return incoming[incoming_offsets[node] + ordinal].value;
  }
};

template<class Adjacency>
analysis::DominatorTree IndexDominators(Adjacency graph, StatementProgramId root,
                                       TreeCheckBudget& budget) {
  const auto left = budget.Remaining();
  try {
    auto analyzed = analysis::detail::DominatorBuilder(graph, {root.value}, {left.bytes, left.work}).Build();
    if (const auto* error = std::get_if<analysis::DominatorError>(&analyzed)) throw *error;
    auto tree = std::get<analysis::DominatorTree>(std::move(analyzed));
    budget.Admit(tree.work.allocated_bytes, 1);
    budget.Step(tree.work.steps);
    return tree;
  } catch (analysis::DominatorError error) {
    switch (error) {
      case analysis::DominatorError::kWorkLimit: throw TreeStructureError::kWorkLimit;
      case analysis::DominatorError::kResourceLimit: throw TreeStructureError::kResourceLimit;
      case analysis::DominatorError::kEmptyGraph:
      case analysis::DominatorError::kInvalidEntry:
      case analysis::DominatorError::kInvalidEdge: throw TreeStructureError::kOwnership;
    }
    throw TreeStructureError::kOwnership;
  } catch (const std::bad_alloc&) {
    throw TreeStructureError::kResourceLimit;
  }
}

void IndexPredecessors(const StatementAdjacency& graph, bool postdominance, TreeCheckBudget& budget,
                       std::vector<std::uint32_t>& offsets, std::vector<analysis::BlockId>& incoming) {
  try {
    std::vector<std::uint32_t> cursor;
    analysis::detail::IndexDominatorPredecessors(graph, postdominance,
        [&](auto& vector, std::size_t size) { budget.Array(vector, size); },
        [&] { budget.Step(); }, offsets, incoming, cursor);
    budget.Release(cursor.capacity() * sizeof(std::uint32_t));
  } catch (analysis::DominatorError error) {
    if (error == analysis::DominatorError::kResourceLimit) throw TreeStructureError::kResourceLimit;
    throw TreeStructureError::kOwnership;
  }
}
}
StatementProgram BuildStatementProgram(const FunctionTree& tree, TreeCheckBudget& budget,
    StatementProgramMode mode) {
  const bool follow_labels = mode == StatementProgramMode::kForwardLabels;
  const bool function_transfers = mode == StatementProgramMode::kFunctionTransfers;
  StatementProgram result;const auto count=tree.statements.size();
  // Each original statement can contribute one more node: a block exit, a
  // terminal transfer, or a loop's implicit continuation. The root is extra.
  constexpr std::size_t kNodesPerStatement=2;
  RequireTree(count<(std::numeric_limits<std::uint32_t>::max()-1)/kNodesPerStatement,TreeStructureError::kResourceLimit);
  budget.Array(result.nodes,kNodesPerStatement*count+1);
  std::vector<Pending> pending;std::vector<StatementProgramId> roots;
  std::vector<std::uint8_t> seen,bound;
  budget.Array(pending,count);budget.Array(roots,count);budget.Array(seen,count);budget.Array(bound,tree.scopes.size());
  for(const auto& symbol:tree.symbols){budget.Step();bound.at(symbol.scope.value)=1;}
  if(tree.capture_scope)bound.at(tree.capture_scope->value)=1;
  std::size_t used=count,root_count=0,size=0;
  struct Exits {
    std::optional<StatementProgramId> breaking, continuing;
  };
  std::vector<Exits> destinations;
  const auto transfer_exit = [&](StatementTransfer transfer) -> StatementSuccessor {
    if (!follow_labels) return transfer;
    auto& exits = destinations.at(transfer.target.value);
    auto& exit = transfer.kind == StatementTransferKind::kBreak ? exits.breaking : exits.continuing;
    if (!exit) {
      // Join equal abrupt completions without following the transfer. The
      // exit is terminal, and dominance still sees every incoming route.
      RequireTree(used < result.nodes.size(), TreeStructureError::kOwnership);
      exit = StatementProgramId{static_cast<std::uint32_t>(used++)};
      result.nodes[exit->value].kind = StatementProgramKind::kTransfer;
      result.nodes[exit->value].successors[0] = transfer;
    }
    return *exit;
  };
  const auto root_body = [&](StmtId body, StatementSuccessor completion) {
    RequireTree(size < pending.size(), TreeStructureError::kOwnership);
    const auto scope = std::get<BlockStmt>(tree.statements[body.value].statement).scope;
    roots[root_count++] = {body.value};
    pending[size++] = {body, completion, scope};
  };
  if (follow_labels) {
    budget.Array(result.label_exits, result.nodes.size());
    budget.Array(result.bound_scopes, count);
    budget.Array(destinations, count);
  }
  if (follow_labels || function_transfers) root_body(tree.body, StatementStop{});
  for(std::size_t i=0;i<count;++i) {
    budget.Step();std::optional<StmtId> body;
    const auto& statement=tree.statements[i].statement;
    if(const auto* loop=std::get_if<LoopStmt>(&statement))body=loop->body;
    else if(const auto* loop=std::get_if<ForInStmt>(&statement))body=loop->body;
    else if(const auto* loop=std::get_if<ForOfStmt>(&statement))body=loop->body;
    if (body) {
      root_body(*body, transfer_exit({StatementTransferKind::kContinue, StmtId{static_cast<std::uint32_t>(i)}}));
    } else if (const auto* clause = std::get_if<SwitchCaseStmt>(&statement)) {
      // Dispatch and fallthrough can enter each case independently. Model
      // transfers within its body and stop before the next case.
      root_body(clause->body, StatementStop{});
    } else if (follow_labels || function_transfers) {
      // Independent roots prevent a projection from crossing a handler,
      // finalizer or iteration protocol.
      if (const auto* guarded = std::get_if<TryStmt>(&statement)) {
        root_body(guarded->body, StatementStop{});
        if (guarded->handler) root_body(guarded->handler->body, StatementStop{});
        if (guarded->finalizer) root_body(*guarded->finalizer, StatementStop{});
      }
    }
  }
  const auto enqueue=[&](StmtId id,StatementSuccessor next,ScopeId binding_scope) {
    RequireTree(size<pending.size(),TreeStructureError::kOwnership);
    pending[size++]={id,next,binding_scope};
  };
  while(size) {
    budget.Step();const auto task=pending[--size];const auto id=task.statement;
    RequireTree(id.value<count&&!seen[id.value],TreeStructureError::kOwnership);seen[id.value]=1;
    auto& node=result.nodes[id.value];node.statement=id;node.successors[0]=task.next;
    const auto& syntax=tree.statements[id.value].statement;
    if (follow_labels) result.bound_scopes[id.value] = task.bound_scope;
    if(const auto* block=std::get_if<BlockStmt>(&syntax)) {
      const bool lexical_break = follow_labels && block->label.has_value();
      const bool boundary=(!follow_labels && block->label) || bound.at(block->scope.value);
      node.kind=boundary ? StatementProgramKind::kBarrier : StatementProgramKind::kTransparent;
      auto next=task.next;
      if(lexical_break || (boundary && std::holds_alternative<StatementProgramId>(next))) {
        RequireTree(used<result.nodes.size(),TreeStructureError::kOwnership);
        const StatementProgramId exit{static_cast<std::uint32_t>(used++)};
        result.nodes[exit.value].successors[0]=next;next=exit;
        if (lexical_break) {
          // Both normal fallthrough and every break to this label arrive at
          // the same exit. The exit is in the graph only, never a printed op.
          destinations[id.value].breaking = exit;
          result.label_exits[exit.value] = id;
          result.nodes[exit.value].kind = StatementProgramKind::kTransparent;
        }
      }
      for(std::uint32_t j=block->child_count;j-->0;) {
        budget.Step();const auto child=tree.children.at(block->first_child+j);
        enqueue(child,next,bound[block->scope.value] ? block->scope : task.bound_scope);
        next=StatementProgramId{child.value};
      }
      node.successors[0]=next;
    } else if(const auto* branch=std::get_if<IfStmt>(&syntax)) {
      node.kind=StatementProgramKind::kDecision;node.successors[0]=StatementProgramId{branch->consequent.value};
      node.successors[1]=branch->alternate ? StatementSuccessor{StatementProgramId{branch->alternate->value}} : task.next;
      enqueue(branch->consequent,task.next,task.bound_scope);
      if(branch->alternate)enqueue(*branch->alternate,task.next,task.bound_scope);
    } else if(std::holds_alternative<ExpressionStmt>(syntax))node.kind=StatementProgramKind::kExpression;
    else if(const auto* transfer=std::get_if<ContinueStmt>(&syntax)) {
      node.kind = follow_labels ? StatementProgramKind::kTransparent : StatementProgramKind::kTransfer;
      node.successors[0] = transfer_exit({StatementTransferKind::kContinue, transfer->target});
    } else if(const auto* transfer=std::get_if<BreakStmt>(&syntax)) {
      node.kind = follow_labels ? StatementProgramKind::kTransparent : StatementProgramKind::kTransfer;
      node.successors[0] = transfer_exit({StatementTransferKind::kBreak, transfer->target});
    } else if ((follow_labels || function_transfers) &&
        (std::holds_alternative<ReturnStmt>(syntax) || std::holds_alternative<ThrowStmt>(syntax))) {
      if (function_transfers) node.kind = StatementProgramKind::kTransfer;
      node.successors[0] = StatementStop{};
    }
    // Other statements retain their actual normal successor for dominance,
    // but no expression summary. Nested loops have separate program roots;
    // no handler/finalizer or iteration protocol is crossed by this adapter.
  }
  const StatementProgramId root{static_cast<std::uint32_t>(used++)};result.nodes.resize(used);
  std::vector<std::uint32_t> offsets;
  std::vector<analysis::BlockId> incoming;
  StatementAdjacency graph{result.nodes, std::span{roots}.first(root_count), {}, {}};
  IndexPredecessors(graph, follow_labels, budget, offsets, incoming);
  graph.incoming_offsets = offsets;
  graph.incoming = incoming;
  result.dominators = IndexDominators(graph, root, budget);
  if (follow_labels)
    result.postdominators = IndexDominators(analysis::detail::TransposedDominatorAdjacency<StatementAdjacency>{graph, {offsets, incoming}},
        {static_cast<std::uint32_t>(used)}, budget);
  std::vector<Visit> visits;std::vector<std::uint8_t> colors;
  budget.Array(visits,2*used);budget.Array(colors,used);budget.Array(result.postorder,used);
  size=0;std::size_t ordered=0;visits[size++]={root,false};
  while(size) {
    budget.Step();const auto visit=visits[--size];const auto id=visit.node.value;
    if(visit.finish){colors[id]=2;result.postorder[ordered++]=visit.node;continue;}
    if(colors[id]==2)continue;
    RequireTree(colors[id]==0,TreeStructureError::kOwnership);colors[id]=1;visits[size++]={visit.node,true};
    for (std::size_t edge = 0; edge < graph.Count(id); ++edge) {
      budget.Step();RequireTree(size<visits.size(),TreeStructureError::kOwnership);visits[size++]={{graph.Target(id, edge).value},false};
    }
  }
  result.postorder.resize(ordered);return result;
}
}

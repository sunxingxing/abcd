// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "brace_plan.h"
#include "statement_projection.h"
#include "../phase_arena.h"
namespace abcd::source {
namespace {
enum class Position : std::uint8_t {kRequired,kList,kAlternate};
bool Projected(StmtId id,const BindingInitializers& bindings,const NullishSyntax& nullish) {
  // Initializer relocation can create a printed lexical declaration even when
  // the original block scope has no symbols. Its new scope must remain intact.
  return bindings.statements[id.value] || bindings.omitted[id.value] ||
      HasStatementProjection(id,bindings,nullish);
}
}
BracePlan BuildBracePlan(const FunctionTree& tree,const BindingInitializers& bindings,
    const NullishSyntax& nullish,const LoopSyntax& loops) {
  return BuildBracePlan(StatementProjection{tree,bindings,nullish,loops});
}
BracePlan BuildBracePlan(const StatementProjection& projection) {
  const auto& tree = projection.tree;
  const auto& bindings = projection.bindings;
  const auto& nullish = projection.nullish;
  const auto& loops = projection.loops;
  const auto& bound = projection.bound;
  BracePlan result;
  result.statements.resize(tree.statements.size());
  {
    PhaseArena scratch;
    std::pmr::vector<std::uint8_t> target(tree.statements.size(), &scratch);
    std::pmr::vector<Position> positions(tree.statements.size(), &scratch);
    for(std::size_t i=0;i<tree.statements.size();++i) {
      const auto& node=tree.statements[i].statement;
      if(const auto* block=std::get_if<BlockStmt>(&node)) {
        for(std::uint32_t j=0;j<block->child_count;++j) {
          positions.at(tree.children.at(block->first_child+j).value)=Position::kList;
        }
      } else if(const auto* branch=std::get_if<IfStmt>(&node)) {
        if(branch->alternate)positions.at(branch->alternate->value)=Position::kAlternate;
      }
      if(const auto* exit=std::get_if<BreakStmt>(&node))target.at(exit->target.value)=1;
      if(const auto* exit=std::get_if<ContinueStmt>(&node))target.at(exit->target.value)=1;
    }
    // The continuing arm becomes the first statement of the recovered loop,
    // even when it originally occupied an if/else grammar position.
    for (const auto& condition : loops.conditions) {
      if (condition && condition->body) positions.at(condition->body->value) = Position::kList;
    }
    for(std::size_t i=0;i<tree.statements.size();++i) {
      auto& reason=result.statements[i];reason=BraceReason::kRequired;
      const auto* block=std::get_if<BlockStmt>(&tree.statements[i].statement);
      if(!block || i==tree.body.value || positions[i]==Position::kRequired)continue;
      if(block->label || target[i]){reason=BraceReason::kLabel;continue;}
      if(tree.scopes.at(block->scope.value).kind!=ScopeKind::kBlock){reason=BraceReason::kScope;continue;}
      if(bound.at(block->scope.value)){reason=BraceReason::kBinding;continue;}
      const auto& origin=tree.origins.at(tree.statements[i].origin.value);
      if(std::holds_alternative<LoopOrigin>(origin)||std::holds_alternative<TryOrigin>(origin)||
          std::holds_alternative<BindingOrigin>(origin)||std::holds_alternative<RegionOrigin>(origin)){reason=BraceReason::kScope;continue;}
      if(Projected({static_cast<std::uint32_t>(i)},bindings,nullish)){
        reason=BraceReason::kProjection;continue;
      }
      reason=BraceReason::kContent;
      // The update clause already owns the suffix. BlockCursor emits only
      // the prefix and preserves its boundaries in either block form.
      const auto end = loops.tail_starts[i].value_or(block->child_count);
      if (!end) continue;
      // A binding can fold a temporary into the test without erasing
      // its original statement. Count visible children, but keep the
      // original cursor so every omitted expression retains its span.
      const bool alternate = positions[i] == Position::kAlternate;
      const bool transparent = alternate && block->child_count > 1 && end == block->child_count &&
          !loops.tail_starts[i] && !loops.initializer_owners[i] &&
          (tree.native_capture_slots.empty() || tree.native_capture_slots[i].empty()) &&
          bindings.frame_markers.empty() && bindings.frame_resets_before.empty() &&
          bindings.frame_transfers_before.empty() && bindings.frame_resets_after.empty() &&
          bindings.frame_predicate_resets.empty();
      std::uint32_t visible = 0;
      bool single_if = false;
      bool clear=true;
      for(std::uint32_t j=0;j<end;++j){
        const auto child=tree.children.at(block->first_child+j);
        const auto& statement=tree.statements.at(child.value).statement;
        if (transparent && BindingElidesExpression(tree,bindings,child) &&
            !bindings.statements[child.value] && !HasStatementProjection(child,bindings,nullish) &&
            !loops.initializer_owners[child.value] && !loops.tail_starts[child.value]) continue;
        if (alternate) {
          ++visible;
          single_if = std::holds_alternative<IfStmt>(statement);
        }
        if(std::holds_alternative<DeclarationStmt>(statement)||std::holds_alternative<UnrecoveredStmt>(statement)||
            Projected(child,bindings,nullish)||loops.initializer_owners[child.value])clear=false;
      }
      if(!clear)continue;
      const auto first=tree.children[block->first_child];
      if(const auto* expression=std::get_if<ExpressionStmt>(&tree.statements[first.value].statement))
        if(const auto* literal=std::get_if<TreeLiteral>(&tree.expressions[expression->expression.value].expression))
          if(std::holds_alternative<TextId>(*literal)){reason=BraceReason::kDirective;continue;}
      // Empty-scope unlabelled BlockEvaluation returns exactly its StatementList
      // completion. Flattening preserves UpdateEmpty, abrupt payloads and order.
      if(positions[i]==Position::kList)reason=BraceReason::kStatementList;
      else if(visible == 1 && single_if && (block->child_count == 1 || transparent))
        reason=BraceReason::kElseIf; // inner arms stay braced: no dangling-else reassociation
    }
  }
  return result;
}
bool VerifyBracePlan(const FunctionTree& tree,const BindingInitializers& bindings,
    const NullishSyntax& nullish,const LoopSyntax& loops,const BracePlan& plan) {
  return BuildBracePlan(tree,bindings,nullish,loops).statements==plan.statements;
}
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "readable_statements.h"
#include <algorithm>
#include "discarded_read.h"
#include "original_flow.h"
#include "statement_children.h"
#include "grouping_plan.h"
#include "switch_syntax.h"
#include "cell_access.h"

namespace abcd::source {
namespace {
bool ReplacedStatement(StmtId id, const BindingInitializers& b, const NullishSyntax& n,
               const LoopSyntax& loops) {
  return b.omitted[id.value] || b.statement_values[id.value] ||
      b.declaration_values[id.value] || b.declaration_completions[id.value] ||
      loops.initializer_owners[id.value] || loops.tail_starts[id.value] ||
      (!n.statement_projections.empty() && n.statement_projections[id.value]) || n.Omission(id).has_value();
}
bool Projected(StmtId id, const BindingInitializers& b, const NullishSyntax& n,
               const LoopSyntax& loops) {
  return b.statements[id.value] || ReplacedStatement(id, b, n, loops);
}
// The base is evaluated before any key or stored value. Follow
// only eager base edges, never a conditional arm or a deferred body.
std::optional<ExprId> ReceiverAssignment(const FunctionTree& tree,
    const BindingInitializers& bindings, StmtId id) {
  const auto& statement = tree.statements[id.value].statement;
  std::optional<ExprId> root;
  if (const auto& init = bindings.statements[id.value])
    root = std::get<AssignmentExpr>(tree.expressions[init->assignment.value].expression).value;
  else if (const auto* declaration = std::get_if<DeclarationStmt>(&statement))
    root = declaration->initializer;
  else if (const auto* effect = std::get_if<ExpressionStmt>(&statement))
    root = effect->expression;
  if (!root) return {};
  auto at = *root;
  while (!bindings.replacements[at.value]) {
    const auto& expression = tree.expressions[at.value].expression;
    if (const auto* member = std::get_if<MemberExpr>(&expression)) {
      if (member->lookup != analysis::PropertyLookup::kObject) return {};
      at = member->base;
    } else if (const auto* store = std::get_if<AssignmentExpr>(&expression)) {
      if (const auto* target = std::get_if<MemberTarget>(&store->target)) {
        if (store->lookup != analysis::PropertyLookup::kObject) return {};
        at = target->base;
      } else {
        if (at != *root && bindings.normal_stores[at.value]) return at;
        return {};
      }
    } else return {};
  }
  return {};
}

void CollectReceiverInitializers(const FunctionTree& tree, const BindingInitializers& bindings,
    const NullishSyntax& nullish, const LoopSyntax& loops, ReadableStatements& out) {
  // Keep the original lexical activation. Nested statements with an outer
  // declaration need a separate lifetime proof before narrowing their scope.
  const auto* body = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
  if (!body || bindings.scope_uses.empty() || !bindings.derived_super_prefixes.empty() ||
      tree.generator_invocation_end || tree.script_scope) return;
  for (const auto id : std::span(tree.children).subspan(body->first_child, body->child_count)) {
    if (ReplacedStatement(id, bindings, nullish, loops) || out.statements[id.value].omit_snapshot) continue;
    const auto assignment = ReceiverAssignment(tree, bindings, id);
    if (!assignment) continue;
    const auto& store = std::get<AssignmentExpr>(tree.expressions[assignment->value].expression);
    const auto binding = std::get<SymbolTarget>(store.target).symbol;
    const auto& use = bindings.scope_uses[binding.value];
    if (!use.private_temporary || !use.declaration || use.unlocated || use.retired ||
        use.capture_at_or_before_first_use || use.first != id || use.read_at_first ||
        use.writes != BindingScopeUse::Writes::kOne || bindings.Storage(binding) != binding ||
        tree.symbols[binding.value].scope != body->scope ||
        Projected(*use.declaration, bindings, nullish, loops) ||
        bindings.undefined_stores[use.declaration->value]) continue;
    out.receivers.push_back({id, *assignment, binding});
    out.receiver_declarations.push_back(*use.declaration);
  }
  std::ranges::sort(out.receivers, {}, &ReceiverInitializer::statement);
  std::ranges::sort(out.receiver_declarations);
}
}
ReadableStatements BuildReadableStatements(const FunctionTree& tree,
    const BindingInitializers& bindings, const NullishSyntax& nullish,
    const LoopSyntax& loops, const OriginalFlow* original) {
  switch(kReadablePrinterPolicy){case PrinterPolicy::kReadableV1:break;}
  ReadableStatements out;
  const auto count = tree.statements.size();
  out.statements.resize(count);
  PhaseArena scratch;
  std::pmr::vector<std::uint32_t> reads{&scratch}, writes{&scratch};
  std::pmr::vector<std::uint8_t> captured{&scratch};
  // Only a switch with an adjacent snapshot needs the symbol census.
  // All such switches share the same immutable tree and capture facts.
  std::optional<SourceCells> cells;
  const auto prepare_switch = [&] {
    if (cells) return;
    reads.resize(tree.symbols.size());writes.resize(tree.symbols.size());
    captured.resize(tree.symbols.size());
    for(const auto symbol:tree.closure_captures){captured.at(symbol.value)=1;}
    for(const auto& e:tree.expressions){
      if(const auto* ref=std::get_if<SymbolExpr>(&e.expression))++reads.at(ref->symbol.value);
      if(const auto* assignment=std::get_if<AssignmentExpr>(&e.expression))
        if(const auto* target=std::get_if<SymbolTarget>(&assignment->target))++writes.at(target->symbol.value);
      if(const auto* update=std::get_if<UpdateExpr>(&e.expression))++writes.at(update->symbol.value);
    }
    for (const auto& s : tree.statements) {
      if (const auto* d = std::get_if<DeclarationStmt>(&s.statement); d && d->initializer)
        ++writes.at(d->symbol.value);
    }
    cells = AnalyzeSourceCells(tree);
  };
  std::pmr::vector<std::uint8_t> bound{&scratch}, guarded{&scratch}, empty{&scratch};
  std::pmr::vector<std::uint32_t> label_uses{&scratch}, removed_uses{&scratch};
  bound.resize(tree.scopes.size());
  empty.resize(count);label_uses.resize(tree.labels.size());
  removed_uses.resize(tree.labels.size());
  for(const auto& s:tree.symbols){bound.at(s.scope.value)=1;}
  if(tree.capture_scope)bound.at(tree.capture_scope->value)=1;
  // Build the guard index only when an adjacent read and write have
  // already passed the storage, projection and loading checks.
  const auto has_guard = [&](ExprId expression) {
    if (!original) return false;
    if (!guarded.empty()) return guarded[expression.value] != 0;
    guarded.resize(tree.expressions.size());
    // OriginalActionRegion is the independently checked raw read+HoleGuard
    // composition. A coincident identifier spelling is never guard evidence.
    for(const auto& r:original->action_regions){
      if(r.expression.value<guarded.size() && r.entry!=r.exit &&
          r.reference && r.reference->value<tree.symbols.size() &&
          FindOriginalActionRegion(*original,r.entry)==&r) {
        const auto* ref=std::get_if<SymbolExpr>(&tree.expressions[r.expression.value].expression);
        if(ref&&ref->symbol==r.reference)guarded[r.expression.value]=1;
      }
    }
    for(const auto& operation:original->operations) {
      if(!operation.evidence.Read().initialized_guard)continue;
      const auto& proof=*operation.evidence.Read().initialized_guard;
      const auto result=FindOriginalResult(*original,proof.load);
      if(!result || result->value!=proof.value || result->expression.value>=guarded.size())continue;
      // An initialized-cell guard is a verified non-Hole fact, not an absent
      // certificate. Retain the raw read/guard identity even when the VM guard
      // has already become a nonexecuting source anchor.
      const auto* read=std::get_if<SymbolExpr>(&tree.expressions[result->expression.value].expression);
      if(read && original->cells && proof.load.value<original->cells->references.size()) {
        const auto& ref=original->cells->references[proof.load.value];
        if(ref && ref->kind==CellAccessKind::kLoad && ref->expression==result->expression &&
            ref->cell.value<original->cells->bindings.size() &&
            original->cells->bindings[ref->cell.value].binding==read->symbol)guarded[result->expression.value]=1;
      }
    }
    return guarded[expression.value] != 0;
  };
  // Tail continues: walk each loop body's tail through blocks and unprojected
  // if-branches only (never into try/switch/labels of other statements).
  // Iterative; each statement is visited from at most one loop tail.
  std::pmr::vector<StmtId> tails{&scratch};
  for(std::size_t i=0;i<count;++i){
    const auto& node=tree.statements[i].statement;
    std::optional<StmtId> body;
    if(const auto* l=std::get_if<LoopStmt>(&node))body=l->body;
    else if(const auto* f=std::get_if<ForInStmt>(&node))body=f->body;
    else if(const auto* f=std::get_if<ForOfStmt>(&node))body=f->body;
    if(!body)continue;
    if (tails.empty()) tails.resize(count);
    const StmtId loop{static_cast<std::uint32_t>(i)};
    std::size_t size=0;tails[size++]=*body;
    while(size){const auto at=tails[--size];
      if(Projected(at,bindings,nullish,loops))continue;
      const auto& tail=tree.statements[at.value].statement;
      if(const auto* c=std::get_if<ContinueStmt>(&tail)){
        if(c->target!=loop)continue;
        if(!bindings.frame_resets_before.empty()) {
          if(std::ranges::binary_search(bindings.frame_resets_before,at))continue;
        }
        out.statements[at.value].omit_continue=1;
      }
      else if(const auto* block=std::get_if<BlockStmt>(&tail)){
        if(block->child_count)tails[size++]=tree.children[block->first_child+block->child_count-1];
      } else if(const auto* branch=std::get_if<IfStmt>(&tail)){
        tails[size++]=branch->consequent;
        if(branch->alternate){RequireTree(size<tails.size(),TreeStructureError::kOwnership);tails[size++]=*branch->alternate;}
      }
    }
  }
  for(std::size_t i=0;i<count;++i){
    const auto id=StmtId{static_cast<std::uint32_t>(i)};
    const auto* b=std::get_if<BlockStmt>(&tree.statements[i].statement);
    if(b&&!b->label&&!bound[b->scope.value] &&
        tree.scopes[b->scope.value].kind==ScopeKind::kBlock && !Projected(id,bindings,nullish,loops)) {
      bool clear=true;
      for(std::uint32_t j=0;j<b->child_count;++j){
        const auto child=tree.children[b->first_child+j];
        clear &= bindings.omitted[child.value] || out.statements[child.value].omit_continue ||
            DiscardedInvocationRead(tree,child).has_value();
      }
      empty[i]=clear;
    }
    const auto* block=std::get_if<BlockStmt>(&tree.statements[i].statement);
    if(!block)continue;
    for(std::uint32_t j=0;j<block->child_count;++j){
      const auto child=tree.children[block->first_child+j];
      // Only a discarded literal has no observable identity. Keep script
      // completion, frame checkpoints and other statement projections intact.
      if (!tree.script_scope && bindings.frame_markers.empty() &&
          bindings.frame_resets_before.empty() && bindings.frame_transfers_before.empty() &&
          bindings.frame_resets_after.empty() && !bindings.statements[child.value] &&
          !bindings.omitted[child.value] && !loops.initializer_owners[child.value] &&
          !loops.tail_starts[child.value] && !nullish.Omission(child) &&
          (nullish.statement_projections.empty() || !nullish.statement_projections[child.value])) {
        auto discarded = bindings.statement_values[child.value];
        if (!discarded) {
          if (const auto* effect = std::get_if<ExpressionStmt>(&tree.statements[child.value].statement))
            discarded = effect->expression;
        }
        if (discarded) {
          while (bindings.replacements[discarded->value])
            discarded = bindings.replacements[discarded->value];
          const auto& value = tree.expressions[discarded->value].expression;
          const auto* literal = std::get_if<ObjectExpr>(&value);
          const bool empty_object = std::holds_alternative<EmptyObjectExpr>(value) ||
              (literal && literal->kind == AggregateKind::kObject && !literal->properties.count);
          if (empty_object && !bindings.transports[discarded->value])
            out.statements[child.value].omit_snapshot = 1;
        }
      }
      // A switch's repeated cache reads print once. Forward only its sole
      // adjacent private definition; captured/observable/name-inferred values
      // and every additional read/write keep the original snapshot.
      if(j && std::holds_alternative<SwitchStmt>(tree.statements[child.value].statement)) {
        const auto& sw=std::get<SwitchStmt>(tree.statements[child.value].statement);
        if (sw.predicate_cases) continue;
        const auto syntax=VerifySwitchSyntax(tree,sw);
        const auto previous=tree.children[block->first_child+j-1];
        std::optional<ExprId> value;std::optional<SymbolId> target;
        if(const auto* d=std::get_if<DeclarationStmt>(&tree.statements[previous.value].statement)){
          value=d->initializer;target=d->symbol;
        } else if(const auto* st=std::get_if<ExpressionStmt>(&tree.statements[previous.value].statement))
          if(const auto* a=std::get_if<AssignmentExpr>(&tree.expressions[st->expression.value].expression))
            if(const auto* t=std::get_if<SymbolTarget>(&a->target)){value=a->value;target=t->symbol;}
        const auto& cases=std::get<BlockStmt>(tree.statements[sw.body.value].statement);
        std::uint32_t uses=0;
        for(std::uint32_t c=0;c<cases.child_count;++c){
          const auto& clause=std::get<SwitchCaseStmt>(tree.statements[tree.children[cases.first_child+c].value].statement);
          if(clause.condition)++uses;
        }
        if (!value || target != syntax.cache) continue;
        prepare_switch();
        if(cells->captures_complete &&
            cells->access[syntax.cache.value]==CellVisibility::kClosed && !captured[syntax.cache.value] &&
            tree.symbols[syntax.cache.value].kind==BindingKind::kCompilerTemporary &&
            bindings.Storage(syntax.cache)==syntax.cache && bindings.ReadBinding(syntax.cache)==syntax.cache &&
            reads[syntax.cache.value]==uses && writes[syntax.cache.value]==1 &&
            !Projected(child,bindings,nullish,loops) && !bindings.omitted[previous.value] &&
            !bindings.statement_values[previous.value] && !bindings.declaration_values[previous.value] &&
            !bindings.declaration_completions[previous.value] && !loops.initializer_owners[previous.value] &&
            !loops.tail_starts[previous.value] &&
            !std::holds_alternative<FunctionExpr>(tree.expressions[value->value].expression) &&
            !std::holds_alternative<ClassExpr>(tree.expressions[value->value].expression)) {
          if (out.switch_values.empty()) out.switch_values.resize(count);
          out.switch_values[child.value]=value;out.statements[previous.value].omit_snapshot=1;
        }
      }
      const auto* expr=std::get_if<ExpressionStmt>(&tree.statements[child.value].statement);
      if(!expr)continue;
      const auto* read=std::get_if<SymbolExpr>(&tree.expressions[expr->expression.value].expression);
      if(!read)continue;
      out.statements[child.value].guard=ReadableGuard::kNoCertificate;
      // A lazy module GetValue can execute dependency code, not just a TDZ
      // check. A native write cannot replace that independent observation.
      if(read->loading!=analysis::ModuleLoading::kOrdinary)continue;
      if(j+1==block->child_count)continue;
      const auto next=tree.children[block->first_child+j+1];
      const auto* statement=std::get_if<ExpressionStmt>(&tree.statements[next.value].statement);
      if(!statement)continue;
      const auto* assignment=std::get_if<AssignmentExpr>(&tree.expressions[statement->expression.value].expression);
      const auto* update=std::get_if<UpdateExpr>(&tree.expressions[statement->expression.value].expression);
      std::optional<SymbolId> target;
      if(assignment) {
        if(const auto* symbol=std::get_if<SymbolTarget>(&assignment->target))target=symbol->symbol;
      } else if(update)target=update->symbol;
      if(!target)continue;
      out.statements[child.value].guard=ReadableGuard::kBinding;
      // Compare actual projected storage/reference identity, never just names.
      if(bindings.ReadBinding(expr->expression,read->symbol)!=bindings.Storage(*target))continue;
      out.statements[child.value].guard=ReadableGuard::kProjection;
      if(Projected(child,bindings,nullish,loops)||Projected(next,bindings,nullish,loops)||
          bindings.replacements[expr->expression.value] ||
          bindings.replacements[statement->expression.value] ||
          (!bindings.read_literals.empty() && bindings.read_literals[expr->expression.value]) ||
          (!bindings.literals.empty() && bindings.literals[read->symbol.value]))continue;
      out.statements[child.value].guard=ReadableGuard::kNoCertificate;
      if(!has_guard(expr->expression))continue;
      out.statements[child.value].guard=ReadableGuard::kRhsEffect;
      // Whole projected RHS summary includes every child, hook, throw and
      // suspension. PutValue's TDZ test moves only across an inert evaluation.
      if(assignment && bindings.evaluations[assignment->value.value]!=ExpressionEvaluation::kInert)continue;
      // Native update GetValue is its first action, before ToNumeric and
      // PutValue. The same binding's TDZ check therefore does not move at all.
      out.statements[child.value].guard=ReadableGuard::kRemove;
    }
  }
  struct Visit {StmtId id;std::optional<StmtId> breakable;};
  const bool ark_retained_cleanup = original && original->iterations && !original->iterations->retained_returns.empty();
  // Reuse the emptied tail walk's stack as the optional context column.
  // Its end index cannot denote a statement, and ordinary methods leave it idle.
  const StmtId no_iteration{static_cast<std::uint32_t>(count)};
  std::pmr::vector<Visit> stack{&scratch};stack.resize(count);std::size_t size=0;
  if(count) {
    if (ark_retained_cleanup) {
      if (tails.empty()) tails.resize(count);
      tails[0] = no_iteration;
    }
    stack[size++]={tree.body,{}};
  }
  while(size){
    const auto at=stack[--size];const auto& node=tree.statements[at.id.value].statement;
    const auto tail_iteration = ark_retained_cleanup && tails[size] != no_iteration
        ? std::optional{tails[size]} : std::nullopt;
    if(const auto* b=std::get_if<IfStmt>(&node);b&&b->alternate&&!Projected(at.id,bindings,nullish,loops)){
      if(empty[b->alternate->value])out.statements[at.id.value].branch=ReadableBranch::kDropElse;
      else if(empty[b->consequent.value])out.statements[at.id.value].branch=ReadableBranch::kInvert;
    }
    if(const auto* exit=std::get_if<BreakStmt>(&node);exit&&exit->label){
      ++label_uses.at(exit->label->value);
      if(at.breakable==exit->target && std::holds_alternative<SwitchStmt>(tree.statements[exit->target.value].statement)){
        out.statements[at.id.value].plain_break=1;++removed_uses.at(exit->label->value);
      }
    }
    if(const auto* exit=std::get_if<ContinueStmt>(&node);exit&&exit->label) {
      ++label_uses.at(exit->label->value);
      if (tail_iteration == exit->target && at.breakable != tail_iteration &&
          !Projected(at.id, bindings, nullish, loops)) {
        out.statements[at.id.value].plain_break = 1;
        ++removed_uses.at(exit->label->value);
      }
    }
    const auto* ordinary_loop = std::get_if<LoopStmt>(&node);
    const auto* iterator = std::get_if<ForOfStmt>(&node);
    const bool other_breakable = std::holds_alternative<SwitchStmt>(node) ||
        std::holds_alternative<ForInStmt>(node);
    const auto owner = ordinary_loop || iterator || other_breakable ? std::optional{at.id} : at.breakable;
    auto tail = tail_iteration;
    std::optional<StmtId> last;
    // Ark can inline an iterator close on a labelled continue across an
    // ordinary loop. At the outer iteration's normal tail, breaking that
    // single inner loop reaches the same next step without an iterator exit.
    if (iterator) {
      tail = ark_retained_cleanup && !Projected(at.id, bindings, nullish, loops)
          ? std::optional{at.id} : std::nullopt;
    } else if (tail) {
      const bool awaiting_loop = at.breakable == tail;
      const auto* protection = std::get_if<TryStmt>(&node);
      if (other_breakable || (ordinary_loop && !awaiting_loop) ||
          (protection && protection->finalizer) || Projected(at.id, bindings, nullish, loops)) {
        tail.reset();
      } else if (awaiting_loop && !ordinary_loop && !std::holds_alternative<IfStmt>(node) && !protection) {
        const auto* block = std::get_if<BlockStmt>(&node);
        if (block && !block->label && block->child_count)
          last = tree.children[block->first_child + block->child_count - 1];
        else tail.reset();
      }
    }
    StatementChildren(tree, at.id, [&](StmtId child) {
      RequireTree(size < stack.size(), TreeStructureError::kOwnership);
      if (ark_retained_cleanup)
        tails[size] = !last || last == child ? tail.value_or(no_iteration) : no_iteration;
      stack[size++] = {child, owner};
    });
  }
  for(std::size_t i=0;i<count;++i){
    if(const auto* sw=std::get_if<SwitchStmt>(&tree.statements[i].statement);sw&&sw->label)
      out.statements[i].omit_label=label_uses[sw->label->value]==removed_uses[sw->label->value];
    if (ark_retained_cleanup) {
      if (const auto* loop = std::get_if<ForOfStmt>(&tree.statements[i].statement); loop && loop->label)
        out.statements[i].omit_label = removed_uses[loop->label->value] != 0 &&
            label_uses[loop->label->value] == removed_uses[loop->label->value];
    }
  }
  for(std::size_t i=0;i<count;++i){
    if(const auto* b=std::get_if<BreakStmt>(&tree.statements[i].statement);b&&b->label&&out.statements[i].plain_break)
      out.statements[i].plain_break=label_uses[b->label->value]==removed_uses[b->label->value];
  }
  CollectReceiverInitializers(tree, bindings, nullish, loops, out);
  return out;
}
bool VerifyReadableStatements(const FunctionTree& t,const BindingInitializers& b,
    const NullishSyntax& n,const LoopSyntax& l,const OriginalFlow* original,
    const ReadableStatements& plan){
  return plan==BuildReadableStatements(t,b,n,l,original);
}
}

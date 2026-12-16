// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_STATIC_ELEMENTS_H_
#define ABCD_SOURCE_STATIC_ELEMENTS_H_
#include <limits>
#include "statement_children.h"
#include "binding_initializer.h"
namespace abcd::source {
struct StaticElements {
  std::vector<std::uint8_t> sequences;
  // A block identity names a contiguous run of ordinary statements. Native
  // fields separate runs; transparent lexical sequences do not.
  std::vector<std::optional<StmtId>> blocks;
  std::vector<std::optional<StmtId>> declaration_groups,declaration_heads,declaration_next;
  // Private bindings shared with the immediately following field belong to
  // the field's lexical initializer rather than a preceding static block.
  std::vector<std::optional<StmtId>> field_preludes;
  bool operator==(const StaticElements&) const = default;
};
inline StaticElements PlanStaticElementSequences(
    const FunctionTree& tree,const BindingInitializers& bindings) {
  StaticElements result;std::size_t definitions=0;
  for(const auto& expression:tree.expressions){definitions+=std::holds_alternative<FieldDefinitionExpr>(expression.expression);}
  if(!definitions)return result;
  const auto size=tree.statements.size();
  result.sequences.resize(size);result.blocks.resize(size);
  std::vector<std::uint8_t> fields,bound;fields.resize(size);bound.resize(tree.scopes.size());
  const auto bind=[&](SymbolId id){bound[tree.symbols[bindings.Storage(id).value].scope.value]=1;};
  // Only declarations that survive the common binding projection own lexical
  // boundaries. Retired compiler slots cannot impose a source scope.
  for(std::size_t i=0;i<size;++i){
    if(bindings.omitted[i])continue;
    if(const auto& completion=bindings.declaration_completions[i]) {
      if(completion->kind==DeclarationCompletionKind::kInitialize)bind(completion->binding);
    }else if(bindings.declaration_values[i])continue;
    else if(const auto& declaration=bindings.statements[i])bind(declaration->symbol);
    else if(const auto* declaration=std::get_if<DeclarationStmt>(&tree.statements[i].statement))bind(declaration->symbol);
  }
  struct Visit {StmtId id;bool finish=false;};
  std::vector<Visit> pending;
  constexpr std::size_t kVisitsPerStatement=2;
  RequireTree(size<=std::numeric_limits<std::size_t>::max()/sizeof(Visit)/kVisitsPerStatement,TreeStructureError::kResourceLimit);
  pending.resize(size*kVisitsPerStatement);std::size_t count=1;pending[0]={tree.body};
  while(count){
    const auto at=pending[--count];
    if(!at.finish){pending[count++]={at.id,true};StatementChildren(tree,at.id,[&](StmtId child){pending[count++]={child};});continue;}
    const auto& node=tree.statements[at.id.value].statement;
    if(const auto* expression=std::get_if<ExpressionStmt>(&node))
      fields[at.id.value]=std::holds_alternative<FieldDefinitionExpr>(tree.expressions[expression->expression.value].expression);
    StatementChildren(tree,at.id,[&](StmtId child){fields[at.id.value]|=fields[child.value];});
  }
  std::vector<std::optional<StmtId>> field_scopes;
  if (!bindings.scope_uses.empty()) field_scopes.resize(size);
  std::optional<StmtId> group;std::size_t represented=0;
  count=1;pending[0]={tree.body};
  while(count){
    const auto at=pending[--count];const auto& node=tree.statements[at.id.value].statement;
    const auto* block=std::get_if<BlockStmt>(&node);
    if(block&&!block->label&&(fields[at.id.value]||at.id==tree.body)){
      result.sequences[at.id.value]=1;
      // Retain lexical activation boundaries with surviving declarations;
      // field-free nested blocks stay opaque and preserve their own braces.
      if(at.id!=tree.body&&bound[block->scope.value])group.reset();
      if(at.finish)continue;
      pending[count++]={at.id,true};
      for(std::size_t i=block->child_count;i>0;--i){pending[count++]={tree.children[block->first_child+i-1]};}
    }else {
      if(fields[at.id.value]){
        const auto* expression=std::get_if<ExpressionStmt>(&node);
        if(!expression||!std::holds_alternative<FieldDefinitionExpr>(tree.expressions[expression->expression.value].expression))
          throw TreeStructureError::kUnsupportedSyntax;
        // A field with no preceding run can own empty declarations itself.
        if (!field_scopes.empty()) field_scopes[at.id.value] = group.value_or(at.id);
        ++represented;group.reset();
      }else{if(!group)group=at.id;result.blocks[at.id.value]=group;}
    }
  }
  if(represented!=definitions||!result.sequences[tree.body.value])throw TreeStructureError::kUnsupportedSyntax;
  if(!bindings.scope_uses.empty()) {
    std::vector<std::optional<StmtId>> owners;
    std::vector<std::size_t> order;
    owners.resize(size);order.resize(size);
    struct Location {StmtId id;std::optional<StmtId> group;};
    std::vector<Location> locations;locations.resize(size);
    count=1;locations[0]={tree.body,{}};std::size_t ordinal=0;
    while(count) {
      const auto at=locations[--count];order[at.id.value]=ordinal++;
      const auto group=result.blocks[at.id.value]?result.blocks[at.id.value]:at.group;
      owners[at.id.value]=group;
      // Child order is the same semantic ownership order used by scope uses.
      const auto start=count;
      StatementChildren(tree,at.id,[&](StmtId child){locations[count++]={child,group};});
      std::reverse(locations.begin()+start,locations.begin()+count);
    }
    result.declaration_groups.resize(size);result.declaration_heads.resize(size);result.declaration_next.resize(size);
    const auto move_declaration = [&](StmtId declaration, StmtId group) {
      result.declaration_groups[declaration.value] = group;
      result.declaration_next[declaration.value] = result.declaration_heads[group.value];
      result.declaration_heads[group.value] = declaration;
    };
    const auto attach_field = [&](StmtId prelude, StmtId field) {
      if (result.field_preludes.empty()) result.field_preludes.resize(size);
      result.field_preludes[prelude.value] = field;
    };
    for(const auto& use:bindings.scope_uses) {
      if(use.unlocated||!use.first||!use.last)continue;
      const auto group=owners[use.first->value];
      const auto prelude = field_scopes[use.last->value];
      // After declaration folding the first write already owns the binding.
      // Keep the whole consecutive run with the field without moving an RHS
      // or requiring an empty declaration that no longer exists.
      if (!use.declaration) {
        if (use.private_temporary && prelude && group == prelude)
          attach_field(*prelude, *use.last);
        continue;
      }
      const auto declaration=*use.declaration;
      const auto declaration_group = result.blocks[declaration.value];
      if (bindings.omitted[declaration.value] || !declaration_group ||
          order[declaration.value] >= order[use.first->value]) continue;
      if (prelude && (group == prelude || use.first == use.last) &&
          (declaration_group == prelude || order[declaration.value] < order[prelude->value])) {
        attach_field(*prelude, *use.last);
        // The empty private declaration may precede earlier fields. Every
        // effective use still lies in this initializer's consecutive run.
        if (declaration_group != prelude) move_declaration(declaration, *prelude);
        continue;
      }
      // Only straight-line class-element declarations move. Every actual use
      // must belong to the one destination, after the old activation. No RHS,
      // escaping cell, conditional initialization or cross-field use moves.
      if(!group||group!=owners[use.last->value]||group==declaration_group)continue;
      move_declaration(declaration, *group);
    }
  }
  return result;
}
}
#endif

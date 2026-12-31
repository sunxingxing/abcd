// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "object_rest_surface.h"
#include "object_rest_plan.h"
#include "tree_flow.h"
#include "original_flow.h"
namespace abcd::source {
namespace {
constexpr auto kProof=TreeStructureError::kUnsupportedSyntax;
ObjectRestSurfaceField Field(const FunctionTree& tree,const OriginalFlow& original,analysis::OpId operation){
  const auto& op=original.operations[operation.value];RequireTree(op.expression&&op.result&&op.statement,kProof);
  const auto* s=std::get_if<ExpressionStmt>(&tree.statements[op.statement->value].statement);RequireTree(s,kProof);
  const auto* a=std::get_if<AssignmentExpr>(&tree.expressions[s->expression.value].expression);RequireTree(a&&a->value==*op.expression,kProof);
  const auto* target=std::get_if<SymbolTarget>(&a->target);RequireTree(target,kProof);
  const auto& d=original.definitions.Find(s->expression);RequireTree(d&&d->binding==target->symbol&&d->input==a->value,kProof);const auto* r=std::get_if<OriginalResultDefinition>(&d->origin);RequireTree(r&&r->operation==operation&&r->value==*op.result,kProof);return {*op.statement,a->value,target->symbol,{},NameId{}};
}

const AssignmentExpr* AssignmentAt(const FunctionTree& tree, StmtId statement) {
  const auto* node = std::get_if<ExpressionStmt>(&tree.statements[statement.value].statement);
  return node ? std::get_if<AssignmentExpr>(&tree.expressions[node->expression.value].expression) : nullptr;
}
std::optional<SymbolId> Target(const AssignmentExpr& assignment) {
  const auto* target = std::get_if<SymbolTarget>(&assignment.target);
  return target ? std::optional{target->symbol} : std::nullopt;
}
bool IsUndefined(const FunctionTree& tree, ExprId expression) {
  const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[expression.value].expression);
  return literal && std::holds_alternative<UndefinedLiteral>(*literal);
}
}
std::optional<DiscardedRestDefault> MatchDiscardedRestDefault(const FunctionTree& tree, const IfStmt& branch) {
  if (branch.alternate) return {};
  // An unused default can leave only a conditional allocation. Keep it
  // in the initializer, but only assign it to an otherwise dead temporary.
  const auto* test = std::get_if<BinaryExpr>(&tree.expressions[branch.condition.value].expression);
  if (!test || test->operation != analysis::BinaryOperator::kStrictEqual ||
      !IsUndefined(tree, test->right)) return {};
  const auto* read = std::get_if<SymbolExpr>(&tree.expressions[test->left.value].expression);
  if (!read || read->loading != analysis::ModuleLoading::kOrdinary ||
      read->domain != analysis::ModuleDomain::kOrdinary || read->approximate_import) return {};
  const auto* block = std::get_if<BlockStmt>(&tree.statements[branch.consequent.value].statement);
  if (!block || block->label || block->child_count != 1) return {};
  const auto body = tree.children[block->first_child];
  const auto* effect = std::get_if<ExpressionStmt>(&tree.statements[body.value].statement);
  if (!effect || !std::holds_alternative<EmptyArrayExpr>(tree.expressions[effect->expression.value].expression))
    return {};
  return DiscardedRestDefault{read->symbol, test->left, effect->expression};
}
namespace {
struct DefaultSelection {
  SymbolId target;
  ExprId test, keep, fallback;
  std::size_t writes;
  bool discarded = false;
};
std::optional<DefaultSelection> SelectUndefined(const FunctionTree& tree, StmtId statement) {
  const auto split = [&](ExprId condition, ExprId consequent, ExprId alternate,
                         SymbolId target, std::size_t writes) -> std::optional<DefaultSelection> {
    bool positive = true;
    if (const auto* unary = std::get_if<UnaryExpr>(&tree.expressions[condition.value].expression);
        unary && unary->operation == TreeUnary::kNot) {
      condition = unary->operand;
      positive = false;
    }
    const auto* test = std::get_if<BinaryExpr>(&tree.expressions[condition.value].expression);
    if (!test) return {};
    using Operator = analysis::BinaryOperator;
    if (test->operation == Operator::kStrictNotEqual) positive = !positive;
    else if (test->operation != Operator::kStrictEqual) return {};
    auto input = test->left;
    if (!IsUndefined(tree, test->right)) {
      if (!IsUndefined(tree, test->left)) return {};
      input = test->right;
    }
    return DefaultSelection{target, input, positive ? alternate : consequent,
                            positive ? consequent : alternate, writes};
  };
  if (const auto* assignment = AssignmentAt(tree, statement)) {
    const auto target = Target(*assignment);
    const auto* choice = std::get_if<ConditionalExpr>(&tree.expressions[assignment->value.value].expression);
    if (target && choice) return split(choice->condition, choice->consequent, choice->alternate, *target, 1);
    return {};
  }
  const auto* branch = std::get_if<IfStmt>(&tree.statements[statement.value].statement);
  if (!branch) return {};
  if (!branch->alternate) {
    const auto match = MatchDiscardedRestDefault(tree, *branch);
    if (!match) return {};
    return DefaultSelection{match->target, match->test, match->test, match->fallback, 1, true};
  }
  const auto arm = [&](StmtId id) -> const AssignmentExpr* {
    if (const auto* block = std::get_if<BlockStmt>(&tree.statements[id.value].statement)) {
      if (block->label || block->child_count != 1) return nullptr;
      id = tree.children[block->first_child];
    }
    return AssignmentAt(tree, id);
  };
  const auto* consequent = arm(branch->consequent);
  const auto* alternate = arm(*branch->alternate);
  const auto target = consequent ? Target(*consequent) : std::nullopt;
  if (!target || !alternate || Target(*alternate) != target) return {};
  return split(branch->condition, consequent->value, alternate->value, *target, 2);
}
std::optional<SymbolId> Read(const FunctionTree& tree, ExprId id) {
  const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[id.value].expression);
  return symbol ? std::optional{symbol->symbol} : std::nullopt;
}
bool PrivateTarget(const FunctionTree& tree, SymbolId id) {
  const auto& binding = tree.symbols[id.value];
  return binding.kind == BindingKind::kCompilerTemporary &&
      binding.declaration == DeclarationKind::kLet && binding.scope == tree.body_scope;
}

std::optional<ObjectRestCellStore> CellStoreAt(const FunctionTree& tree,
    const OriginalFlow& original, StmtId statement) {
  if (!original.cells) return {};
  const auto* stmt = std::get_if<ExpressionStmt>(&tree.statements[statement.value].statement);
  const auto* assignment = stmt ? std::get_if<AssignmentExpr>(&tree.expressions[stmt->expression.value].expression) : nullptr;
  const auto target = assignment ? Target(*assignment) : std::nullopt;
  if (!target || tree.symbols[target->value].kind != BindingKind::kLocal ||
      tree.symbols[target->value].declaration != DeclarationKind::kLet) return {};
  const auto* def = original.definitions.Find(stmt->expression);
  if (!def || def->binding != target || def->input != assignment->value) return {};
  const auto* saved = std::get_if<OriginalSavedDefinition>(&def->origin);
  const auto* operation = saved ? std::get_if<analysis::OpId>(&saved->placement) : nullptr;
  if (!operation || operation->value >= original.cells->references.size() ||
      operation->value >= original.operations.size()) return {};
  const auto& reference = original.cells->references[operation->value];
  const auto& store = original.operations[operation->value];
  using analysis::LanguageEffect;
  if (!reference || reference->kind != CellAccessKind::kStore || reference->expression != stmt->expression ||
      store.statement != statement || store.exceptional != analysis::ExceptionalCompletion::kImpossible ||
      store.before_throw != LanguageEffect::kNone ||
      store.normal != (LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead) ||
      store.write != OriginalWriteSite{stmt->expression}) return {};
  if (reference->cell.value >= original.cells->bindings.size() ||
      original.cells->bindings[reference->cell.value].binding != target) return {};
  return ObjectRestCellStore{statement, stmt->expression, *target};
}

// Source verification has already reconstructed the conditional's true/false
// execution and every throwing expression. Use its sibling order to recognize
// the complete replacement surface across any number of raw CFG splits.
class DefaultFields {
 public:
  DefaultFields(const analysis::ValueProgram& graph, const FunctionTree& tree,
      const OriginalFlow& original)
      : tree_(tree), original_(original) {
    previous_.resize(tree.statements.size());
    reads_.resize(tree.symbols.size());
    writes_.resize(tree.symbols.size());
    producers_.resize(tree.expressions.size());
    for (const auto& site : tree.statements) {
      if (const auto* block = std::get_if<BlockStmt>(&site.statement)) {
        const auto children = std::span(tree.children).subspan(block->first_child, block->child_count);
        for (std::size_t i = 1; i < children.size(); ++i) {
          previous_[children[i].value] = children[i - 1];
        }
      } else if (const auto* declaration = std::get_if<DeclarationStmt>(&site.statement);
                 declaration && declaration->initializer) ++writes_[declaration->symbol.value];
    }
    for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
      const auto& node = tree.expressions[i].expression;
      if (const auto* symbol = std::get_if<SymbolExpr>(&node)) ++reads_[symbol->symbol.value];
      if (const auto* assignment = std::get_if<AssignmentExpr>(&node)) {
        if (const auto target = Target(*assignment)) ++writes_[target->value];
      } else if (const auto* update = std::get_if<UpdateExpr>(&node)) {
        ++reads_[update->symbol.value];
        ++writes_[update->symbol.value];
      }
    }
    for (const auto captured : tree.closure_captures) {
      ++reads_[captured.value];
      ++writes_[captured.value];
    }
    for (std::uint32_t i = 0; i < original.operations.size(); ++i) {
      const auto& operation = original.operations[i];
      if (operation.expression && operation.result &&
          (std::holds_alternative<analysis::ValueNamedRead>(graph.ops[i].operation) ||
           std::holds_alternative<analysis::ValuePropertyRead>(graph.ops[i].operation)) &&
          std::holds_alternative<MemberExpr>(tree.expressions[operation.expression->value].expression)) {
        auto& result = producers_[operation.expression->value];
        RequireTree(!result, kProof);
        result = analysis::OpId{i};
      }
    }
  }
  void Resolve(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      const ObjectRestEntry& entry, ObjectRestSurface& surface) {
    const auto& base = tree_.expressions[surface.source.value].expression;
    RequireTree(std::holds_alternative<SymbolExpr>(base) || std::holds_alternative<ThisExpr>(base), kProof);
    struct KeySnapshot { SymbolId binding; bool inside = false; };
    std::vector<KeySnapshot> keys;
    keys.resize(surface.keys.count);
    std::size_t key_count = 0;
    for (const auto key : std::span(tree_.arguments).subspan(surface.keys.first, surface.keys.count)) {
      if (const auto read = Read(tree_, key); read && PrivateTarget(tree_, *read) &&
          reads_[read->value] == 1 && writes_[read->value] == 1)
        keys[key_count++] = {*read};
    }
    keys.resize(key_count);
    const auto key_less = [&](SymbolId left, SymbolId right) {
      return left < right;
    };
    std::ranges::sort(keys, key_less, &KeySnapshot::binding);
    const auto key_snapshot = [&](SymbolId binding) -> KeySnapshot* {
      const auto found = std::ranges::lower_bound(keys, binding, key_less, &KeySnapshot::binding);
      return found != keys.end() && found->binding == binding ? &*found : nullptr;
    };
    const auto previous_value = [&](StmtId statement) {
      auto previous = previous_[statement.value];
      while (previous) {
        const auto* assignment = AssignmentAt(tree_, *previous);
        const auto target = assignment ? Target(*assignment) : std::nullopt;
        auto* key = target ? key_snapshot(*target) : nullptr;
        if (!key ||
            !std::holds_alternative<TreeLiteral>(tree_.expressions[assignment->value.value].expression))
          break;
        key->inside = true;
        previous = previous_[previous->value];
      }
      RequireTree(previous.has_value(), kProof);
      return *previous;
    };
    auto cursor = surface.statement;
    bool selected = false;
    for (std::size_t j = entry.fields.size(); j-- > 0;) {
      cursor = previous_value(cursor);
      const auto cell_store = CellStoreAt(tree_, original_, cursor);
      std::optional<SymbolId> transported;
      if (cell_store) {
        const auto* write = AssignmentAt(tree_, cursor);
        transported = Read(tree_, write->value);
        // The store consumes the selected value immediately. Its private
        // transport has no observations to keep after binding the field
        // directly to the same cell. A conditional stored directly needs
        // no transport at all.
        if (transported) {
          RequireTree(PrivateTarget(tree_, *transported) && reads_[transported->value] == 1, kProof);
          cursor = previous_value(cursor);
        }
        surface.at_first_read = true;
      }
      const auto selection = SelectUndefined(tree_, cursor);
      const auto* value = AssignmentAt(tree_, cursor);
      const auto output = selection ? std::optional{selection->target} : value ? Target(*value) : std::nullopt;
      RequireTree(output.has_value(), kProof);
      if (cell_store && !transported) RequireTree(output == cell_store->target && selection, kProof);
      else RequireTree((!transported || output == transported) && PrivateTarget(tree_, *output) &&
          writes_[output->value] == (selection ? selection->writes : 1), kProof);
      ExprId expression;
      std::optional<ObjectRestDefaultSurface> fallback;
      if (selection) {
        if (selection->discarded) RequireTree(!cell_store && reads_[output->value] == 1, kProof);
        const auto keep = Read(tree_, selection->keep);
        RequireTree(keep && PrivateTarget(tree_, *keep) && writes_[keep->value] == 1, kProof);
        const auto* embedded = std::get_if<AssignmentExpr>(&tree_.expressions[selection->test.value].expression);
        ExprId assignment = selection->test;
        auto field = cursor;
        auto* read = embedded;
        if (!embedded) {
          RequireTree(Read(tree_, selection->test) == keep, kProof);
          field = previous_value(cursor);
          read = AssignmentAt(tree_, field);
          RequireTree(read, kProof);
          assignment = std::get<ExpressionStmt>(tree_.statements[field.value].statement).expression;
        }
        RequireTree(Target(*read) == keep && reads_[keep->value] == (embedded || selection->discarded ? 1 : 2), kProof);
        fallback = ObjectRestDefaultSurface{cursor, assignment, selection->fallback};
        cursor = field;
        expression = read->value;
        selected = true;
      } else expression = value->value;
      const auto operation = producers_[expression.value];
      const auto* member = std::get_if<MemberExpr>(&tree_.expressions[expression.value].expression);
      RequireTree(operation && member && evaluation.object_rest->nonnull[operation->value] == 3 &&
          MatchesObjectRestRead(graph, evaluation, *operation, entry.source, entry.fields[j].key), kProof);
      surface.fields[j] = {cursor, expression, *output, member->base, member->key, fallback, cell_store};
    }
    RequireTree(selected, kProof);
    if (surface.at_first_read) for (std::size_t j = 0; j < surface.fields.size(); ++j) {
      if (!std::holds_alternative<ComputedKey>(surface.fields[j].key)) continue;
      const auto key = Read(tree_, tree_.arguments[surface.keys.first + j]);
      const auto* saved = key ? key_snapshot(*key) : nullptr;
      // Computed exclusions must be available at the earlier pattern site.
      // Skipped assignments to named exclusions do not supply a printed key.
      RequireTree(!saved || !saved->inside, kProof);
    }
    std::vector<KeySnapshot>{}.swap(keys);
  }

 private:
  const FunctionTree& tree_;
  const OriginalFlow& original_;
  std::vector<std::optional<StmtId>> previous_;
  std::vector<std::optional<analysis::OpId>> producers_;
  std::vector<std::size_t> reads_, writes_;
};
}
void RetainObjectRests(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const FunctionTree& tree, OriginalFlow& original) {
  const auto& certificate = *evaluation.object_rest;
  std::optional<DefaultFields> defaults;
  if (!certificate.nonnull.empty()) defaults.emplace(graph, tree, original);
  original.object_rests.resize(certificate.entries.size());
  for (std::size_t i = 0; i < certificate.entries.size(); ++i) {
    const auto& proof = certificate.entries[i];
    const auto copy = Field(tree, original, proof.copy);
    const auto* rest = std::get_if<ObjectRestExpr>(&tree.expressions[copy.expression.value].expression);
    RequireTree(rest, kProof);
    auto& surface = original.object_rests[i];
    surface.statement = copy.statement;
    surface.expression = copy.expression;
    surface.target = copy.target;
    surface.source = rest->source;
    surface.keys = rest->keys;
    surface.at_first_read = proof.at_first_read;
    surface.fields.resize(proof.fields.size());
    if (proof.NeedsFieldSelection()) {
      RequireTree(defaults.has_value(), kProof);
      defaults->Resolve(graph, evaluation, proof, surface);
      continue;
    }
    for (std::size_t j = 0; j < proof.fields.size(); ++j) {
      auto& field = surface.fields[j];
      field = Field(tree, original, *proof.fields[j].read);
      const auto* member = std::get_if<MemberExpr>(&tree.expressions[field.expression.value].expression);
      RequireTree(member, kProof);
      field.base = member->base;
      field.key = member->key;
      field.split_key = proof.fields[j].extraction_key.has_value();
      surface.uses_ark_keys |= field.split_key;
    }
    original.requires_ark_rest_keys |= surface.uses_ark_keys;
  }
  defaults.reset();
  VerifyObjectRestSurface(tree,original);
}
void VerifyObjectRestSurface(const FunctionTree& tree,const OriginalFlow& original){
  if(original.object_rests.empty())return;
  auto structure=tree.class_scope?VerifyClassInitializerStructure(tree):VerifyTreeStructure(tree);
  if(const auto* error=std::get_if<TreeStructureError>(&structure))throw *error;
  const auto& scopes=std::get<TreeStructure>(structure);
  std::size_t query_count=0;for(const auto& pattern:original.object_rests){RequireTree(query_count<SIZE_MAX&&pattern.fields.size()<=SIZE_MAX-query_count-1,TreeStructureError::kResourceLimit);query_count+=pattern.fields.size()+1;}
  const std::size_t references_per_field = original.requires_ark_rest_keys ? 3 : 2;
  RequireTree(query_count<=SIZE_MAX/references_per_field,TreeStructureError::kResourceLimit);
  std::vector<TreeScopedReference> queries(references_per_field * query_count);
  std::size_t query = 0;
  std::vector<std::size_t> discarded_reads;
  bool requires_ark = false;
  std::vector<std::uint8_t> consumed,captured;consumed.resize(tree.statements.size());captured.resize(tree.symbols.size());for(auto binding:tree.closure_captures){captured[binding.value]=1;}
  const auto target=[&](SymbolId binding,ScopeId scope){RequireTree(binding.value<tree.symbols.size()&&PrivateTarget(tree,binding)&&!captured[binding.value],kProof);queries[query++]={binding,scope};};
  // A computed key is a read, never a destructuring destination. A
  // parameter is stable across intervening getters only if the binding
  // cannot be assigned, captured or aliased by mapped arguments.
  std::vector<std::uint8_t> written;
  const auto key_read = [&](SymbolId binding, ScopeId scope) {
    RequireTree(binding.value < tree.symbols.size(), kProof);
    if (tree.symbols[binding.value].kind != BindingKind::kParameter)
      return target(binding, scope);
    RequireTree(tree.strictness == Strictness::kStrict && !captured[binding.value], kProof);
    if (written.empty()) {
      written.resize(tree.symbols.size());
      for (const auto& expression : tree.expressions) {
        if (const auto* assignment = std::get_if<AssignmentExpr>(&expression.expression)) {
          if (const auto symbol = Target(*assignment)) written[symbol->value] = 1;
        } else if (const auto* update = std::get_if<UpdateExpr>(&expression.expression)) {
          written[update->symbol.value] = 1;
        }
      }
    }
    RequireTree(!written[binding.value], kProof);
    queries[query++] = {binding, scope};
  };
  for (const auto& pattern : original.object_rests) {
    RequireTree(pattern.statement.value < tree.statements.size() && !consumed[pattern.statement.value]++, kProof);
    const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[pattern.statement.value].statement);
    RequireTree(statement, kProof);
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[statement->expression.value].expression);
    const auto& definition = original.definitions.Find(statement->expression);
    RequireTree(definition && definition->binding == pattern.target && definition->input == pattern.expression, kProof);
    const auto* binding = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    RequireTree(binding && binding->symbol == pattern.target && assignment->value == pattern.expression, kProof);
    const auto* rest = std::get_if<ObjectRestExpr>(&tree.expressions[pattern.expression.value].expression);
    RequireTree(rest && rest->source == pattern.source && rest->keys.first == pattern.keys.first &&
        rest->keys.count == pattern.keys.count, kProof);
    auto destination = scopes.expression_scopes[pattern.expression.value];
    if (pattern.at_first_read) {
      RequireTree(!pattern.fields.empty() && pattern.fields.front().expression.value < tree.expressions.size(), kProof);
      destination = scopes.expression_scopes[pattern.fields.front().expression.value];
      const auto& source = tree.expressions[rest->source.value].expression;
      if (const auto* symbol = std::get_if<SymbolExpr>(&source)) queries[query++] = {symbol->symbol, destination};
      else RequireTree(std::holds_alternative<ThisExpr>(source), kProof);
    }
    target(pattern.target, destination);
    std::size_t key_index = 0;
    bool uses_ark_keys = false;
    for (const auto& field : pattern.fields) {
      if (const auto& store = field.cell_store) {
        RequireTree(pattern.at_first_read && store->statement.value < tree.statements.size() &&
            CellStoreAt(tree, original, store->statement) == store, kProof);
        const auto& write = std::get<AssignmentExpr>(tree.expressions[store->assignment.value].expression);
        const auto final = field.fallback ? field.fallback->statement : field.statement;
        if (store->statement == final) RequireTree(field.fallback && field.target == store->target, kProof);
        else {
          RequireTree(!consumed[store->statement.value]++ && field.target.value < tree.symbols.size() &&
              PrivateTarget(tree, field.target) &&
              !captured[field.target.value] && Read(tree, write.value) == field.target, kProof);
        }
        queries[query++] = {store->target, destination};
      } else target(field.target, destination);
      RequireTree(field.statement.value < tree.statements.size() && !consumed[field.statement.value]++, kProof);
      const auto* assignment = AssignmentAt(tree, field.statement);
      if (const auto& fallback = field.fallback) {
        const bool embedded = fallback->statement == field.statement;
        if (!embedded)
          RequireTree(fallback->statement.value < tree.statements.size() && !consumed[fallback->statement.value]++, kProof);
        const auto choice = SelectUndefined(tree, fallback->statement);
        RequireTree(choice && choice->target == field.target && choice->fallback == fallback->fallback, kProof);
        if (choice->discarded) {
          // Recheck the dead destination on the published tree. The existing
          // target check excludes captured and externally visible bindings.
          if (discarded_reads.empty()) {
            discarded_reads.resize(tree.symbols.size());
            for (const auto& node : tree.expressions) {
              if (const auto* read = std::get_if<SymbolExpr>(&node.expression))
                ++discarded_reads[read->symbol.value];
              if (const auto* update = std::get_if<UpdateExpr>(&node.expression))
                ++discarded_reads[update->symbol.value];
            }
          }
          RequireTree(discarded_reads[field.target.value] == 1, kProof);
        }
        const auto* raw = std::get_if<AssignmentExpr>(&tree.expressions[fallback->raw_assignment.value].expression);
        const auto raw_target = raw ? Target(*raw) : std::nullopt;
        RequireTree(raw_target && (choice->discarded ? !embedded && !field.cell_store && *raw_target == field.target
                                                : *raw_target != field.target) &&
            Read(tree, choice->keep) == raw_target &&
            (embedded ? choice->test == fallback->raw_assignment
                      : assignment == raw && Read(tree, choice->test) == raw_target) &&
            raw->value == field.expression, kProof);
      } else {
        RequireTree(assignment, kProof);
        const auto& statement = std::get<ExpressionStmt>(tree.statements[field.statement.value].statement);
        const auto& defined = original.definitions.Find(statement.expression);
        RequireTree(defined && defined->binding == field.target && defined->input == field.expression &&
            assignment->value == field.expression && Target(*assignment) == field.target, kProof);
      }
      const auto* member = std::get_if<MemberExpr>(&tree.expressions[field.expression.value].expression);
      RequireTree(member && member->base == field.base && member->key == field.key, kProof);
      if (field.split_key) {
        RequireTree(original.requires_ark_rest_keys && !field.fallback &&
            std::holds_alternative<ComputedKey>(member->key), kProof);
        uses_ark_keys = true;
      }
      if (const auto* computed = std::get_if<ComputedKey>(&member->key)) {
        const auto& operand = tree.expressions[computed->expression.value].expression;
        RequireTree(std::holds_alternative<SymbolExpr>(operand) || std::holds_alternative<TreeLiteral>(operand), kProof);
        RequireTree(key_index < rest->keys.count, kProof);
        const auto key = tree.arguments[rest->keys.first + key_index];
        if (const auto* read = std::get_if<SymbolExpr>(&tree.expressions[key.value].expression)) {
          key_read(read->symbol, destination);
        } else RequireTree(std::holds_alternative<TreeLiteral>(tree.expressions[key.value].expression), kProof);
        // Only inert reads are moved into the Ark projection. The two
        // original producers stay at their checked evaluation sites.
        if (field.split_key)
          if (const auto snapshot = Read(tree, computed->expression)) key_read(*snapshot, destination);
      }
      ++key_index;
    }
    RequireTree(pattern.uses_ark_keys == uses_ark_keys, kProof);
    requires_ark |= uses_ark_keys;
  }
  RequireTree(original.requires_ark_rest_keys == requires_ark, kProof);
  queries.resize(query);auto resolved=ResolveTreeReferences(tree,queries);for(auto valid:resolved){RequireTree(valid,kProof);}
}
}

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
struct DefaultSelection {
  SymbolId target;
  ExprId test, keep, fallback;
  std::size_t writes;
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
  if (!branch || !branch->alternate) return {};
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

// Source verification has already reconstructed the conditional's true/false
// execution and every throwing expression. Use its sibling order to recognize
// the complete replacement surface across any number of raw CFG splits.
class DefaultFields {
 public:
  DefaultFields(const analysis::ValueProgram& graph, const FunctionTree& tree,
      const OriginalFlow& original, TreeCheckBudget& budget)
      : tree_(tree), budget_(budget) {
    budget.Array(previous_, tree.statements.size());
    budget.Array(reads_, tree.symbols.size());
    budget.Array(writes_, tree.symbols.size());
    budget.Array(producers_, tree.expressions.size());
    for (const auto& site : tree.statements) {
      budget.Step();
      if (const auto* block = std::get_if<BlockStmt>(&site.statement)) {
        const auto children = std::span(tree.children).subspan(block->first_child, block->child_count);
        for (std::size_t i = 1; i < children.size(); ++i) {
          budget.Step();
          previous_[children[i].value] = children[i - 1];
        }
      } else if (const auto* declaration = std::get_if<DeclarationStmt>(&site.statement);
                 declaration && declaration->initializer) ++writes_[declaration->symbol.value];
    }
    for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
      budget.Step();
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
      budget.Step();
      ++reads_[captured.value];
      ++writes_[captured.value];
    }
    for (std::uint32_t i = 0; i < original.operations.size(); ++i) {
      budget.Step();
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
    std::vector<SymbolId> keys;
    const auto before = budget_.ActiveBytes();
    budget_.Array(keys, surface.keys.count);
    std::size_t key_count = 0;
    for (const auto key : std::span(tree_.arguments).subspan(surface.keys.first, surface.keys.count)) {
      budget_.Step();
      if (const auto read = Read(tree_, key); read && PrivateTarget(tree_, *read) &&
          reads_[read->value] == 1 && writes_[read->value] == 1)
        keys[key_count++] = *read;
    }
    keys.resize(key_count);
    std::sort(keys.begin(), keys.end(), [&](SymbolId left, SymbolId right) {
      budget_.Step();
      return left < right;
    });
    const auto previous_value = [&](StmtId statement) {
      auto previous = previous_[statement.value];
      while (previous) {
        budget_.Step(1 + std::bit_width(keys.size()));
        const auto* assignment = AssignmentAt(tree_, *previous);
        const auto target = assignment ? Target(*assignment) : std::nullopt;
        if (!target || !std::binary_search(keys.begin(), keys.end(), *target) ||
            !std::holds_alternative<TreeLiteral>(tree_.expressions[assignment->value.value].expression))
          break;
        previous = previous_[previous->value];
      }
      RequireTree(previous.has_value(), kProof);
      return *previous;
    };
    auto cursor = surface.statement;
    bool selected = false;
    for (std::size_t j = entry.fields.size(); j-- > 0;) {
      cursor = previous_value(cursor);
      const auto selection = SelectUndefined(tree_, cursor);
      const auto* value = AssignmentAt(tree_, cursor);
      const auto output = selection ? std::optional{selection->target} : value ? Target(*value) : std::nullopt;
      RequireTree(output && PrivateTarget(tree_, *output) &&
          writes_[output->value] == (selection ? selection->writes : 1), kProof);
      ExprId expression;
      std::optional<ObjectRestDefaultSurface> fallback;
      if (selection) {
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
        RequireTree(Target(*read) == keep && reads_[keep->value] == (embedded ? 1 : 2), kProof);
        fallback = ObjectRestDefaultSurface{cursor, assignment, selection->fallback};
        cursor = field;
        expression = read->value;
        selected = true;
      } else expression = value->value;
      const auto operation = producers_[expression.value];
      const auto* member = std::get_if<MemberExpr>(&tree_.expressions[expression.value].expression);
      RequireTree(operation && member && evaluation.object_rest->nonnull[operation->value] == 3 &&
          MatchesObjectRestRead(graph, evaluation, *operation, entry.source, entry.fields[j].key), kProof);
      surface.fields[j] = {cursor, expression, *output, member->base, member->key, fallback};
    }
    RequireTree(selected, kProof);
    std::vector<SymbolId>{}.swap(keys);
    budget_.Release(budget_.ActiveBytes() - before);
  }

 private:
  const FunctionTree& tree_;
  TreeCheckBudget& budget_;
  std::vector<std::optional<StmtId>> previous_;
  std::vector<std::optional<analysis::OpId>> producers_;
  std::vector<std::size_t> reads_, writes_;
};
}
void RetainObjectRests(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const FunctionTree& tree, OriginalFlow& original, TreeCheckBudget& b) {
  const auto& certificate = *evaluation.object_rest;
  std::optional<DefaultFields> defaults;
  const auto before_defaults = b.ActiveBytes();
  if (!certificate.nonnull.empty()) defaults.emplace(graph, tree, original, b);
  const auto default_bytes = b.ActiveBytes() - before_defaults;
  b.Array(original.object_rests,certificate.entries.size());
  for (std::size_t i = 0; i < certificate.entries.size(); ++i) {
    b.Step();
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
    b.Array(surface.fields, proof.fields.size());
    if (proof.NeedsFieldSelection()) {
      RequireTree(defaults.has_value(), kProof);
      defaults->Resolve(graph, evaluation, proof, surface);
      continue;
    }
    for (std::size_t j = 0; j < proof.fields.size(); ++j) {
      b.Step();
      auto& field = surface.fields[j];
      field = Field(tree, original, *proof.fields[j].read);
      const auto* member = std::get_if<MemberExpr>(&tree.expressions[field.expression.value].expression);
      RequireTree(member, kProof);
      field.base = member->base;
      field.key = member->key;
    }
  }
  defaults.reset();
  b.Release(default_bytes);
  VerifyObjectRestSurface(tree,original,b);
}
void VerifyObjectRestSurface(const FunctionTree& tree,const OriginalFlow& original,TreeCheckBudget& b){
  if(original.object_rests.empty())return;
  auto structure=tree.class_scope?VerifyClassInitializerStructure(tree,b.Remaining()):VerifyTreeStructure(tree,b.Remaining());
  if(const auto* error=std::get_if<TreeStructureError>(&structure))throw *error;
  const auto& scopes=std::get<TreeStructure>(structure);b.Admit(scopes.allocated_bytes,1);b.Step(scopes.work);
  std::size_t query_count=0;for(const auto& pattern:original.object_rests){b.Step();RequireTree(query_count<SIZE_MAX&&pattern.fields.size()<=SIZE_MAX-query_count-1,TreeStructureError::kResourceLimit);query_count+=pattern.fields.size()+1;}
  RequireTree(query_count<=SIZE_MAX/2,TreeStructureError::kResourceLimit);std::vector<TreeScopedReference> queries;b.Array(queries,2*query_count);std::size_t query=0;
  std::vector<std::uint8_t> consumed,captured;b.Array(consumed,tree.statements.size());b.Array(captured,tree.symbols.size());for(auto binding:tree.closure_captures){b.Step();captured[binding.value]=1;}
  const auto target=[&](SymbolId binding,ScopeId scope){RequireTree(binding.value<tree.symbols.size(),kProof);const auto& symbol=tree.symbols[binding.value];RequireTree(symbol.kind==BindingKind::kCompilerTemporary&&symbol.declaration==DeclarationKind::kLet&&symbol.scope==tree.body_scope&&!captured[binding.value],kProof);queries[query++]={binding,scope};};
  for (const auto& pattern : original.object_rests) {
    b.Step();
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
    for (const auto& field : pattern.fields) {
      b.Step();
      target(field.target, destination);
      RequireTree(field.statement.value < tree.statements.size() && !consumed[field.statement.value]++, kProof);
      const auto* assignment = AssignmentAt(tree, field.statement);
      if (const auto& fallback = field.fallback) {
        const bool embedded = fallback->statement == field.statement;
        if (!embedded)
          RequireTree(fallback->statement.value < tree.statements.size() && !consumed[fallback->statement.value]++, kProof);
        const auto choice = SelectUndefined(tree, fallback->statement);
        RequireTree(choice && choice->target == field.target && choice->fallback == fallback->fallback, kProof);
        const auto* raw = std::get_if<AssignmentExpr>(&tree.expressions[fallback->raw_assignment.value].expression);
        const auto raw_target = raw ? Target(*raw) : std::nullopt;
        RequireTree(raw_target && *raw_target != field.target && Read(tree, choice->keep) == raw_target &&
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
      if (const auto* computed = std::get_if<ComputedKey>(&member->key)) {
        const auto& operand = tree.expressions[computed->expression.value].expression;
        RequireTree(std::holds_alternative<SymbolExpr>(operand) || std::holds_alternative<TreeLiteral>(operand), kProof);
        RequireTree(key_index < rest->keys.count, kProof);
        const auto key = tree.arguments[rest->keys.first + key_index];
        if (const auto* read = std::get_if<SymbolExpr>(&tree.expressions[key.value].expression)) {
          target(read->symbol, destination);
          RequireTree(!captured[read->symbol.value], kProof);
        } else RequireTree(std::holds_alternative<TreeLiteral>(tree.expressions[key.value].expression), kProof);
      }
      ++key_index;
    }
  }
  queries.resize(query);auto resolved=ResolveTreeReferences(tree,queries,b);for(auto valid:resolved){b.Step();RequireTree(valid,kProof);}
}
}

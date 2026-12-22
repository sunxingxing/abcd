// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "constructor_spelling.h"
#include "phased_parameter_defaults.h"
#include "abcd/source/concurrent_directive.h"
#include "expression_children.h"
#include "tree_checks.h"
#include "abcd/source/global_reference.h"
#include <algorithm>
#include <set>

namespace abcd::source {
namespace {
const TreeExpression& Node(const FunctionTree& tree, ExprId id) {
  return tree.expressions[id.value].expression;
}
bool Undefined(const FunctionTree& tree, ExprId id) {
  const auto* literal = std::get_if<TreeLiteral>(&Node(tree, id));
  return literal && std::holds_alternative<UndefinedLiteral>(*literal);
}
// A closed literal may move between the entry prefix and parameter evaluation.
// Never move a lookup, conversion of user data, spread, computed key or call.
bool ClosedLiteral(const FunctionTree& tree, ExprId root) {
  std::vector<ExprId> pending{root};
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    const auto& node = Node(tree, id);
    if (std::holds_alternative<TreeLiteral>(node) || std::holds_alternative<EmptyArrayExpr>(node)) continue;
    if (const auto* unary = std::get_if<UnaryExpr>(&node)) {
      if (unary->operation != TreeUnary::kNegate || !std::holds_alternative<TreeLiteral>(Node(tree, unary->operand)))
        return false;
      continue;
    }
    if (const auto* object = std::get_if<ObjectExpr>(&node)) {
      if (object->kind != AggregateKind::kArray) return false;
      for (const auto& property : std::span(tree.properties).subspan(object->properties.first, object->properties.count))
        if (property.computed_key || property.kind != ObjectPropertyKind::kData) return false;
    } else if (const auto* element = std::get_if<ArrayElement>(&node)) {
      if (!std::holds_alternative<ArrayValueElement>(element->element)) return false;
    } else if (!std::holds_alternative<ArrayExpr>(node)) return false;
    VisitExpressionChildren(tree, node, [&](ExprId child) { pending.push_back(child); });
  }
  return true;
}
struct Store { SymbolId target; ExprId value; StmtId statement; };
struct Choice { ExprId condition; Store yes, no; };
std::optional<Choice> Selection(const FunctionTree& tree, StmtId id) {
  const auto store = [&](StmtId at) -> std::optional<Store> {
    while (const auto* block = std::get_if<BlockStmt>(&tree.statements[at.value].statement)) {
      if (block->label || block->child_count != 1) return {};
      at = tree.children[block->first_child];
    }
    const auto& statement = tree.statements[at.value].statement;
    if (const auto* declaration = std::get_if<DeclarationStmt>(&statement); declaration && declaration->initializer)
      return Store{declaration->symbol, *declaration->initializer, at};
    const auto* expr = std::get_if<ExpressionStmt>(&statement);
    const auto* assign = expr ? std::get_if<AssignmentExpr>(&Node(tree, expr->expression)) : nullptr;
    const auto* target = assign ? std::get_if<SymbolTarget>(&assign->target) : nullptr;
    if (!target) return {};
    return Store{target->symbol, assign->value, at};
  };
  if (const auto* branch = std::get_if<IfStmt>(&tree.statements[id.value].statement)) {
    if (!branch->alternate) return {};
    const auto yes = store(branch->consequent), no = store(*branch->alternate);
    if (!yes || !no || yes->target != no->target) return {};
    return Choice{branch->condition, *yes, *no};
  }
  const auto write = store(id);
  if (!write) return {};
  const auto* select = std::get_if<ConditionalExpr>(&Node(tree, write->value));
  if (!select) return {};
  return Choice{select->condition, {write->target, select->consequent, write->statement},
      {write->target, select->alternate, write->statement}};
}
struct FieldStore { NameId key; ExprId value; };
std::optional<FieldStore> Field(const FunctionTree& tree, StmtId id) {
  const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
  const auto* store = statement ? std::get_if<AssignmentExpr>(&Node(tree, statement->expression)) : nullptr;
  if (!store || store->lookup != analysis::PropertyLookup::kObject) return {};
  const auto* member = std::get_if<MemberTarget>(&store->target);
  if (!member) return {};
  const auto* base = std::get_if<ThisExpr>(&Node(tree, member->base));
  const auto* key = std::get_if<NameId>(&member->key);
  if (!base || base->owner != tree.owner || !key) return {};
  return FieldStore{*key, store->value};
}
}  // namespace

ParameterProjection PlanParameterProjection(const FunctionTree& tree, const BindingInitializers& bindings,
    const ClassNames& names, const GlobalScope* scope) {
  ParameterProjection out;
  const auto* body = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
  if (!body || !tree.recovery_issues.empty() || !bindings.capture_uses_complete ||
      bindings.scope_uses.size() != tree.symbols.size()) return out;
  const auto definitions = names.instance_definitions.find(&tree);
  if (tree.parameters.empty() && definitions == names.instance_definitions.end()) return out;
  const auto statements = std::span(tree.children).subspan(body->first_child, body->child_count);
  const auto count = tree.symbols.size();
  std::vector<std::size_t> writes(count), ordinal(count, tree.parameters.size());
  std::size_t next = tree.parameters.size();
  for (std::size_t i = 0; i < tree.parameters.size(); ++i) {
    const auto& p = tree.parameters[i];
    if (p.initializer) next = i + 1;
    if (!p.rest) ordinal[p.symbol.value] = i;
  }
  // Only a preceding default or a concurrent length marker can admit a
  // moved initializer. Ordinary field-based renaming needs no read census.
  const bool defaults = next < tree.parameters.size() || tree.concurrent;
  std::vector<std::size_t> reads(defaults ? count : 0);
  std::vector<std::optional<StmtId>> declarations(defaults ? count : 0);
  std::vector<bool> shared(defaults ? count : 0);
  if (defaults) for (std::size_t i = 0; i < count; ++i) {
    const auto symbol = SymbolId{static_cast<std::uint32_t>(i)};
    const auto storage = bindings.Storage(symbol);
    if (storage != symbol) shared[storage.value] = shared[i] = true;
  }
  for (const auto& statement : tree.statements) {
    if (const auto* loop = std::get_if<ForInStmt>(&statement.statement)) ++writes[loop->key.value];
    if (const auto* loop = std::get_if<ForOfStmt>(&statement.statement)) ++writes[loop->target.value];
  }
  std::set<std::u16string_view> reserved;
  if (tree.class_inner) reserved.insert(tree.names[tree.class_inner->name.value]);
  for (const auto& symbol : tree.symbols) reserved.insert(names.BindingName(tree.names[symbol.name.value]));
  for (const auto& item : tree.expressions) {
    const auto& node = item.expression;
    if (const auto* read = std::get_if<SymbolExpr>(&node); defaults && read) ++reads[read->symbol.value];
    if (const auto* update = std::get_if<UpdateExpr>(&node)) ++writes[update->symbol.value];
    if (const auto* assign = std::get_if<AssignmentExpr>(&node))
      if (const auto* target = std::get_if<SymbolTarget>(&assign->target)) ++writes[target->symbol.value];
    if (const auto* global = std::get_if<GlobalNameExpr>(&node)) reserved.insert(tree.names[global->name.value]);
    // Descendant name and capture projections must change together.
    // Concurrent defaults never rename fields. Prove both rewritten
    // symbols closed below, so unrelated nested functions remain legal.
    if (!tree.concurrent && (std::holds_alternative<FunctionExpr>(node) ||
                             std::holds_alternative<ClassExpr>(node))) return {};
  }
  out.names.resize(count);
  out.parameters.resize(count);
  if (defaults) {
    out.defaults.resize(tree.parameters.size());
    out.retained.resize(tree.statements.size());
  }
  if (defaults || definitions != names.instance_definitions.end()) out.omitted.resize(tree.statements.size());
  // Concurrent request metadata excludes parameter evaluation. An imported
  // read absent from the body requests can anchor a default at entry.
  std::set<SymbolId> imports;
  if (tree.concurrent) {
    if (tree.modules.empty()) return {};
    const auto& directive = *tree.concurrent;
    const auto requests = directive.Requests();
    std::set<abc::ModuleRequestId> body_requests(requests.begin(), requests.end());
    for (const auto& alias : tree.modules) {
      const auto index = alias.target.symbol.value;
      if (!alias.local && alias.target.owner.value == directive.Record().value &&
          index < directive.Bindings().size() && !body_requests.contains(directive.Bindings()[index]))
        imports.insert(alias.symbol);
    }
    if (imports.empty()) return {};
    if (tree.phased_defaults) {
      if (const auto marker = tree.phased_defaults->Evidence().length_marker) next = *marker;
    }
    // A synchronous signature must already own its original length marker.
    if (next == tree.parameters.size()) return {};
  }
  const auto imported = [&](ExprId id) {
    // Named property reads retain their receiver and getter order. Computed
    // keys need their own scope proof before moving to parameter evaluation.
    while (const auto* member = std::get_if<MemberExpr>(&Node(tree, id))) {
      if (member->lookup != analysis::PropertyLookup::kObject ||
          !std::holds_alternative<NameId>(member->key)) return false;
      id = member->base;
    }
    const auto* read = std::get_if<SymbolExpr>(&Node(tree, id));
    return read && imports.contains(read->symbol) && !shared[read->symbol.value];
  };
  bool moved_import = false;
  // Keep Function.length and parameter scope unchanged. A result replaces
  // its formal only when the two observed reads are the test and present arm.
  for (const auto id : statements) {
    if (next >= tree.parameters.size()) break;
    const auto& node = tree.statements[id.value].statement;
    if (const auto* decl = std::get_if<DeclarationStmt>(&node); decl && !decl->initializer) {
      declarations[decl->symbol.value] = id;
      continue;
    }
    const auto choice = Selection(tree, id);
    if (!choice) break;
    auto condition = choice->condition;
    bool inverted = false;
    while (const auto* unary = std::get_if<UnaryExpr>(&Node(tree, condition))) {
      if (unary->operation != TreeUnary::kNot) break;
      inverted = !inverted;
      condition = unary->operand;
    }
    const auto* test = std::get_if<BinaryExpr>(&Node(tree, condition));
    using Op = analysis::BinaryOperator;
    if (!test || (test->operation != Op::kStrictEqual && test->operation != Op::kStrictNotEqual)) break;
    const auto left = Undefined(tree, test->left);
    if (!left && !Undefined(tree, test->right)) break;
    const auto* param = std::get_if<SymbolExpr>(&Node(tree, left ? test->right : test->left));
    if (!param) break;
    const auto p = param->symbol.value;
    const auto i = ordinal[p];
    if (i < next || i >= tree.parameters.size() || tree.parameters[i].symbol != param->symbol ||
        shared[p] || reads[p] != 2 || writes[p] || bindings.scope_uses[p].writes != BindingScopeUse::Writes::kNone) break;
    const bool missing = (test->operation == Op::kStrictEqual) != inverted;
    const auto& fallback = missing ? choice->yes : choice->no;
    const auto& supplied = missing ? choice->no : choice->yes;
    const auto* present = std::get_if<SymbolExpr>(&Node(tree, supplied.value));
    const auto dst = supplied.target.value;
    const auto& symbol = tree.symbols[dst];
    const bool declared = tree.concurrent && std::holds_alternative<DeclarationStmt>(node);
    const auto expected_writes = declared ? 0u : (fallback.statement == supplied.statement ? 1u : 2u);
    const bool module_read = tree.concurrent && imported(fallback.value);
    if (!present || present->symbol != param->symbol || symbol.kind != BindingKind::kCompilerTemporary ||
        symbol.scope != tree.body_scope || shared[dst] ||
        writes[dst] != expected_writes || (!declared && !declarations[dst]) ||
        (!module_read && !ClosedLiteral(tree, fallback.value))) break;
    if (tree.concurrent && (!bindings.scope_uses[p].closed_storage ||
                            !bindings.scope_uses[dst].closed_storage)) break;
    moved_import |= module_read;
    if (!declared) out.omitted[declarations[dst]->value] = true;
    out.omitted[id.value] = true;
    out.retained[fallback.statement.value] = fallback.value;
    out.defaults[i] = fallback.value;
    out.parameters[dst] = param->symbol;
    ordinal[dst] = i;
    next = i + 1;
  }
  if (tree.concurrent) {
    if (!moved_import) return {};
    return out;
  }
  std::vector<std::optional<NameId>> proposed(tree.parameters.size());
  std::vector<bool> ambiguous(tree.parameters.size());
  for (const auto id : statements) {
    const auto field = Field(tree, id);
    if (!field) continue;
    const auto* read = std::get_if<SymbolExpr>(&Node(tree, field->value));
    if (!read || bindings.ReadLiteral(field->value, read->symbol) ||
        bindings.ReadBinding(field->value, read->symbol) != read->symbol) continue;
    const auto i = ordinal[read->symbol.value];
    if (i >= proposed.size()) continue;
    if (proposed[i] && tree.names[proposed[i]->value] != tree.names[field->key.value]) ambiguous[i] = true;
    proposed[i] = field->key;
  }
  for (std::size_t i = 0; i < proposed.size(); ++i) {
    const auto symbol = tree.parameters[i].symbol;
    if (!proposed[i] || ambiguous[i] || tree.symbols[symbol.value].evidence != NameEvidence::kSynthesized ||
        writes[symbol.value] || bindings.Storage(symbol) != symbol) continue;
    const auto& name = tree.names[proposed[i]->value];
    if (!IsSourceIdentifier(name) || reserved.contains(name) || IsHostOperationName(scope, name) ||
        IsIteratorBindingName(scope, name) || ResolveSymbolBinding(scope) == name ||
        ResolveArgumentSnapshotBinding(scope) == name) continue;
    if (const auto realm = ResolveRealmBinding(scope); realm && realm->name == name) continue;
    const std::string ascii(name.begin(), name.end());
    if (scope && (ascii == scope->class_binding || ascii == scope->self_binding ||
        std::ranges::binary_search(scope->enclosing_bindings, ascii) ||
        std::ranges::binary_search(scope->record_bindings, ascii) ||
        std::ranges::binary_search(scope->parameter_bindings, ascii) ||
        std::ranges::binary_search(scope->import_names, ascii))) continue;
    reserved.insert(name);
    out.names[symbol.value] = proposed[i];
  }
  // [[Set]] alone never proves an own property: the prototype may have a
  // setter. Only literal native fields on a fresh base instance establish
  // writable own slots. Any possible observation ends the overwrite interval.
  if (definitions == names.instance_definitions.end() || tree.callable != CallableKind::kBaseConstructor) return out;
  const auto& fields = *definitions->second;
  const auto* block = std::get_if<BlockStmt>(&fields.statements[fields.body.value].statement);
  if (!block) return out;
  std::map<std::u16string_view, std::optional<StmtId>> own;
  for (const auto id : std::span(fields.children).subspan(block->first_child, block->child_count)) {
    if (const auto* end = std::get_if<ReturnStmt>(&fields.statements[id.value].statement);
        end && (!end->value || Undefined(fields, *end->value))) break;
    const auto* expr = std::get_if<ExpressionStmt>(&fields.statements[id.value].statement);
    const auto* field = expr ? std::get_if<FieldDefinitionExpr>(&Node(fields, expr->expression)) : nullptr;
    const auto* key = field ? std::get_if<NameId>(&field->key) : nullptr;
    if (!key || !ClosedLiteral(fields, field->value)) return out;
    own.emplace(fields.names[key->value], std::nullopt);
  }
  for (const auto& p : tree.parameters) if (p.initializer && !ClosedLiteral(tree, *p.initializer)) return out;
  for (const auto id : statements) {
    if (out.omitted[id.value]) continue;
    const auto field = Field(tree, id);
    if (!field) break;
    const auto slot = own.find(tree.names[field->key.value]);
    if (slot == own.end()) break;
    const auto* read = std::get_if<SymbolExpr>(&Node(tree, field->value));
    if (!(read && ordinal[read->symbol.value] < tree.parameters.size()) && !ClosedLiteral(tree, field->value)) break;
    if (slot->second) out.omitted[slot->second->value] = true;
    slot->second = id;
  }
  return out;
}
}  // namespace abcd::source

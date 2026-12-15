// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "enum_declaration.h"
#include "abcd/source/scalar_expression.h"
#include <bit>
#include <cmath>
#include <map>
#include <set>

namespace abcd::source {
namespace {
const TreeExpression& Node(const FunctionTree& tree, ExprId id) {
  return tree.expressions[id.value].expression;
}
std::optional<SymbolId> Read(const FunctionTree& tree, ExprId id) {
  if (const auto* read = std::get_if<SymbolExpr>(&Node(tree, id))) return read->symbol;
  return {};
}
struct Creation {
  FamilyId function;
  SymbolId module;
  std::optional<StmtId> declaration;
  std::optional<SymbolId> argument;
  bool ambiguous = false;
};
}  // namespace

std::vector<EnumCandidate> ModuleEnumCandidates(const ConstructedFamily& family) {
  const auto& root = family.members[family.root.value].tree;
  // Standalone module drafts can lack the family creation index. Without
  // complete parent links we cannot prove which binding owns an initializer.
  if (root.modules.empty() || family.parents.size() != family.members.size()) return {};
  std::map<std::u16string_view, SymbolId> locals;
  for (const auto& alias : root.modules) if (alias.local)
    locals.emplace(root.names[root.symbols[alias.symbol.value].name.value], alias.symbol);
  std::map<ExprId, Creation> candidates;
  for (std::size_t i = 0; i < family.members.size(); ++i) {
    const auto& parent = family.parents[i];
    if (!parent || parent->function != family.root) continue;
    const auto& fn = family.members[i].tree;
    if (fn.callable != CallableKind::kFunction || !fn.inferred_name || fn.parameters.size() != 1 ||
        fn.parameters.front().rest || fn.parameters.front().initializer || !fn.recovery_issues.empty()) continue;
    const auto found = locals.find(fn.names[fn.inferred_name->value]);
    if (found != locals.end())
      candidates.emplace(parent->expression, Creation{FamilyId{static_cast<std::uint32_t>(i)}, found->second, {}, {}});
  }
  if (candidates.empty()) return {};
  // Follow copies through the two possible inputs to an enum initializer:
  // the existing module object or the fresh object installed into that slot.
  // A mixed origin, an unrelated argument or another call is ambiguous.
  std::map<SymbolId, Creation*> functions;
  std::vector<std::vector<SymbolId>> copies(root.symbols.size());
  std::vector<std::optional<SymbolId>> origins(root.symbols.size());
  std::vector<SymbolId> work;
  std::vector<bool> ambiguous(root.symbols.size());
  const auto observe = [&](SymbolId slot, SymbolId origin, bool mixed) {
    auto& current = origins[slot.value];
    if (ambiguous[slot.value]) return;
    if (mixed || (current && *current != origin)) ambiguous[slot.value] = true;
    else if (current) return;
    current = origin;
    work.push_back(slot);
  };
  for (const auto& [name, slot] : locals) observe(slot, slot, false);
  const auto define = [&](SymbolId target, ExprId value, StmtId statement) {
    if (auto found = candidates.find(value); found != candidates.end()) {
      auto& candidate = found->second;
      candidate.declaration = statement;
      auto [at, unique] = functions.emplace(target, &candidate);
      if (!unique) at->second->ambiguous = candidate.ambiguous = true;
    }
    if (const auto source = Read(root, value)) copies[source->value].push_back(target);
    else if (origins[target.value]) {
      auto current = value;
      std::vector<SymbolId> destinations;
      while (const auto* write = std::get_if<AssignmentExpr>(&Node(root, current))) {
        const auto* slot = std::get_if<SymbolTarget>(&write->target);
        if (!slot) break;
        destinations.push_back(slot->symbol);
        current = write->value;
      }
      if (std::holds_alternative<EmptyObjectExpr>(Node(root, current)))
        for (auto slot : destinations) observe(slot, target, false);
    } else observe(target, target, true);
  };
  for (std::size_t i = 0; i < root.statements.size(); ++i) {
    const StmtId id{static_cast<std::uint32_t>(i)};
    const auto& stmt = root.statements[i].statement;
    if (const auto* decl = std::get_if<DeclarationStmt>(&stmt); decl && decl->initializer)
      define(decl->symbol, *decl->initializer, id);
    if (const auto* expr = std::get_if<ExpressionStmt>(&stmt)) {
      const auto* write = std::get_if<AssignmentExpr>(&Node(root, expr->expression));
      const auto* slot = write ? std::get_if<SymbolTarget>(&write->target) : nullptr;
      if (slot) define(slot->symbol, write->value, id);
    }
  }
  while (!work.empty()) {
    const auto slot = work.back();
    work.pop_back();
    for (auto target : copies[slot.value]) observe(target, *origins[slot.value], ambiguous[slot.value]);
  }
  for (const auto& expr : root.expressions) {
    const auto* call = std::get_if<CallExpr>(&expr.expression);
    if (!call) continue;
    const auto callee = Read(root, call->callee);
    if (!callee) continue;
    const auto found = functions.find(*callee);
    if (found == functions.end()) continue;
    auto& candidate = *found->second;
    if (candidate.argument || call->reference != CallReference::kValue ||
        call->array_arguments || call->arguments.count != 1) candidate.ambiguous = true;
    else {
      candidate.argument = Read(root, root.arguments[call->arguments.first]);
      if (!candidate.argument) candidate.ambiguous = true;
    }
  }
  std::vector<EnumCandidate> result;
  for (const auto& [expression, entry] : candidates) {
    if (entry.ambiguous || !entry.declaration || !entry.argument || ambiguous[entry.argument->value] ||
        origins[entry.argument->value] != entry.module) continue;
    result.push_back({entry.function, *entry.declaration});
  }
  return result;
}

namespace {
class EnumWrites {
 public:
  EnumWrites(const FunctionTree& tree, const BindingInitializers& plan)
      : tree_(tree), plan_(plan), target_(tree.parameters.front().symbol) {}
  std::optional<EnumDeclaration> Collect() {
    const auto* block = std::get_if<BlockStmt>(&tree_.statements[tree_.body.value].statement);
    result_.name = tree_.names[tree_.inferred_name->value];
    if (!block || !IsSourceIdentifier(result_.name)) return {};
    for (auto id : std::span(tree_.children).subspan(block->first_child, block->child_count)) {
      if (plan_.omitted[id.value]) continue;
      const auto& stmt = tree_.statements[id.value].statement;
      if (const auto* end = std::get_if<ReturnStmt>(&stmt)) {
        if (end->value) {
          const auto value = Literal(*end->value);
          if (!value || !std::holds_alternative<UndefinedLiteral>(*value)) return {};
        }
        break;
      }
      const auto* expr = std::get_if<ExpressionStmt>(&stmt);
      if (!expr || !Write(id, expr->expression)) return {};
      previous_ = id;
    }
    if (result_.entries.empty() || !pending_.empty() || last_forward_ != last_reverse_) return {};
    return std::move(result_);
  }
 private:
  const TreeLiteral* Literal(ExprId id) const {
    if (const auto read = Read(tree_, id)) {
      if (const auto literal = plan_.ReadLiteral(id, *read)) return &plan_.primitives[literal->value];
    }
    return std::get_if<TreeLiteral>(&Node(tree_, id));
  }
  std::optional<std::u16string_view> StringValue(ExprId id) const {
    const auto* literal = Literal(id);
    const auto* text = literal ? std::get_if<TextId>(literal) : nullptr;
    if (!text) return {};
    return tree_.texts[text->value];
  }
  std::u16string_view Key(const MemberKey& key) const {
    if (const auto* name = std::get_if<NameId>(&key)) return tree_.names[name->value];
    return StringValue(std::get<ComputedKey>(key).expression).value_or(u"");
  }
  std::optional<double> Number(ExprId id) const {
    bool minus = false;
    while (const auto* unary = std::get_if<UnaryExpr>(&Node(tree_, id))) {
      if (unary->operation != TreeUnary::kNegate) return {};
      minus = !minus;
      id = unary->operand;
    }
    const auto* value = Literal(id);
    if (!value) return {};
    double number;
    if (const auto* integer = std::get_if<IntegerLiteral>(value)) number = integer->value;
    else if (const auto* real = std::get_if<NumberLiteral>(value)) number = std::bit_cast<double>(real->bits);
    else return {};
    if (!std::isfinite(number)) return {};
    return minus ? -number : number;
  }
  std::optional<double> ForwardValue(ExprId id) const {
    if (const auto number = Number(id)) return number;
    const auto* add = std::get_if<BinaryExpr>(&Node(tree_, id));
    if (!add || add->operation != analysis::BinaryOperator::kAdd) return {};
    const auto* member = std::get_if<MemberExpr>(&Node(tree_, add->left));
    if (!member || member->lookup != analysis::PropertyLookup::kObject || Read(tree_, member->base) != target_) return {};
    const auto prior = values_.find(Key(member->key));
    const auto increment = Number(add->right);
    if (prior == values_.end() || !increment) return {};
    const auto value = prior->second + *increment;
    if (!std::isfinite(value)) return {};
    return value;
  }
  const MemberTarget* Target(const AssignmentExpr& write) const {
    const auto* member = std::get_if<MemberTarget>(&write.target);
    return member && write.lookup == analysis::PropertyLookup::kObject &&
        Read(tree_, member->base) == target_ ? member : nullptr;
  }
  bool Forward(StmtId id, const MemberTarget& member, ExprId rhs, bool reversed) {
    const auto name = Key(member.key);
    if (!IsSourceIdentifier(name) || !members_.insert(name).second) return false;
    // A private snapshot may have moved to its only observation. Classify
    // the projected value but retain the destination id for token capture.
    const auto destination = rhs;
    while (const auto replacement = plan_.replacements[rhs.value]) rhs = *replacement;
    // TypeScript string members have no numeric reverse entry. An empty
    // string is still a value, distinct from a missing constant.
    if (const auto text = StringValue(rhs)) {
      if (reversed) return false;
      strings_.insert(name);
      result_.entries.push_back({name, *text, id, {}});
      return true;
    }
    if (const auto value = ForwardValue(rhs)) {
      values_.emplace(name, *value);
      if (!reversed) pending_.emplace(name, result_.entries.size());
      result_.entries.push_back({name, *value, id, {}});
      last_forward_[*value] = name;
      if (reversed) last_reverse_[*value] = name;
      return true;
    }
    // The assignment expression itself supplies the reverse key. A second
    // computation, even of an identical call, would not prove value identity.
    if (Literal(rhs)) return false;
    if (!reversed) {
      // String aliases read an earlier field without a reverse write.
      // Preserve the read itself rather than substituting its prior value.
      const auto* read = std::get_if<MemberExpr>(&Node(tree_, rhs));
      if (!read || read->lookup != analysis::PropertyLookup::kObject ||
          Read(tree_, read->base) != target_ || !strings_.contains(Key(read->key))) return false;
      strings_.insert(name);
    }
    result_.computed = true;
    result_.entries.push_back({name, EnumDeclaration::Computed{destination, {}}, id, {}});
    return true;
  }
  bool Write(StmtId id, ExprId expression) {
    const auto* write = std::get_if<AssignmentExpr>(&Node(tree_, expression));
    const auto* member = write ? Target(*write) : nullptr;
    if (!member) return false;
    if (!Key(member->key).empty()) return Forward(id, *member, write->value, false);
    const auto* index = std::get_if<ComputedKey>(&member->key);
    if (!index) return false;
    const auto name = StringValue(write->value);
    if (!name) return false;
    if (const auto* nested = std::get_if<AssignmentExpr>(&Node(tree_, index->expression))) {
      const auto* inner = Target(*nested);
      return inner && Key(inner->key) == *name && Forward(id, *inner, nested->value, true);
    }
    const auto number = Number(index->expression);
    const auto found = pending_.find(*name);
    if (found == pending_.end() || number != std::get<double>(result_.entries[found->second].value)) return false;
    // Repeated values are legal. Only describe an enum if its final
    // reverse lookup will name the last declared member of each value.
    last_reverse_[*number] = *name;
    auto& entry = result_.entries[found->second];
    if (entry.forward == previous_) entry.adjacent_reverse = id;
    pending_.erase(found);
    return true;
  }
  const FunctionTree& tree_;
  const BindingInitializers& plan_;
  SymbolId target_;
  EnumDeclaration result_;
  std::optional<StmtId> previous_;
  std::set<std::u16string_view> members_, strings_;
  std::map<double, std::u16string_view> last_forward_, last_reverse_;
  std::map<std::u16string_view, double> values_;
  std::map<std::u16string_view, std::size_t> pending_;
};
}  // namespace
std::optional<EnumDeclaration> InferEnumDeclaration(const FunctionTree& tree, const BindingInitializers& plan) {
  if (!tree.inferred_name || tree.parameters.size() != 1) return {};
  return EnumWrites(tree, plan).Collect();
}
}  // namespace abcd::source

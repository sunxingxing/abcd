// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "array_pattern_surface.h"

#include <array>
#include <bit>

#include "carried_slot.h"
#include "exception_stage_recovery.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using analysis::PatternAction;
struct StatementForm {
  ExprId value;
  std::optional<SymbolId> target;
  std::optional<DeclarationKind> declaration;
  std::optional<ExprId> member_assignment = {};
  std::optional<ArrayPatternCarriedTarget> carried = {};
};
const ArrayPatternExpr* Pattern(const FunctionTree& tree, ExprId id) {
  return std::get_if<ArrayPatternExpr>(&tree.expressions[id.value].expression);
}
const ArrayPatternExpr* Pattern(const FunctionTree& tree, ExprId id, PatternAction action) {
  const auto* pattern = Pattern(tree, id);
  return pattern && pattern->action == action ? pattern : nullptr;
}
// Projection vectors stay empty when their pass found nothing to record.
template <class T, class Alloc> T At(const std::vector<T, Alloc>& values, std::uint32_t index) {
  return index < values.size() ? values[index] : T{};
}
bool ReadsRecord(const FunctionTree& tree, ExprId operand, SymbolId record) {
  const auto* read = std::get_if<SymbolExpr>(&tree.expressions[operand.value].expression);
  return read && read->symbol == record;
}
}  // namespace

ArrayPatternSurfaces PlanArrayPatternSurfaces(const FunctionTree& tree,
    const BindingInitializers& bindings, const LoopSyntax& loops,
    const ReadableStatements& readable, const OriginalFlow* original) {
  ArrayPatternSurfaces out;
  bool present = false;
  for (const auto& node : tree.expressions) {
    if (std::holds_alternative<ArrayPatternExpr>(node.expression)) { present = true; break; }
  }
  if (!present) return out;
  out.statements.resize(tree.statements.size());
  out.members.resize(tree.statements.size());
  struct BindingUse {
    bool pattern_target : 1 = false;
    bool module_declaration : 1 = false;
  };
  std::vector<BindingUse> bound;
  bound.resize(tree.symbols.size());
  for (const auto& module : tree.modules) {
    if (module.local) bound[bindings.Storage(module.symbol).value].module_declaration = true;
  }
  const auto binding_read = [&](ExprId id) -> std::optional<SymbolId> {
    if (const auto* read = std::get_if<SymbolExpr>(&tree.expressions[id.value].expression))
      return bindings.ReadBinding(id, read->symbol);
    return {};
  };
  // A strict undefined test and the present arm account for both
  // remaining reads. Never conflate null with an absent iterator value.
  const auto default_arm = [&](ExprId id, SymbolId raw) -> std::optional<ExprId> {
    const auto* selection = std::get_if<ConditionalExpr>(&tree.expressions[id.value].expression);
    if (!selection) return {};
    auto test = selection->condition;
    bool inverted = false;
    while (const auto* unary = std::get_if<UnaryExpr>(&tree.expressions[test.value].expression)) {
      if (unary->operation != TreeUnary::kNot) return {};
      inverted = !inverted;
      test = unary->operand;
    }
    const auto* comparison = std::get_if<BinaryExpr>(&tree.expressions[test.value].expression);
    if (!comparison) return {};
    using analysis::BinaryOperator;
    if (comparison->operation != BinaryOperator::kStrictEqual &&
        comparison->operation != BinaryOperator::kStrictNotEqual) return {};
    const bool left = binding_read(comparison->left) == raw;
    if (!left && binding_read(comparison->right) != raw) return {};
    const auto unknown = left ? comparison->right : comparison->left;
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[unknown.value].expression);
    if (!literal || !std::holds_alternative<UndefinedLiteral>(*literal)) return {};
    const bool absent = (comparison->operation == BinaryOperator::kStrictEqual) != inverted;
    if (binding_read(absent ? selection->alternate : selection->consequent) != raw) return {};
    return absent ? selection->consequent : selection->alternate;
  };
  const auto inert_target_operand = [&](ExprId id) {
    if (At(bindings.replacements, id.value) || At(bindings.transports, id.value)) return false;
    const auto& expression = tree.expressions[id.value].expression;
    if (std::holds_alternative<TreeLiteral>(expression)) return true;
    if (std::holds_alternative<ThisExpr>(expression)) {
      // The expression plan has already checked receiver initialization.
      // Only an inert receiver read can run before the iterator advances.
      return id.value < bindings.evaluations.size() &&
          bindings.evaluations[id.value] == ExpressionEvaluation::kInert;
    }
    const auto binding = binding_read(id);
    if (!binding) return false;
    if (!bindings.literals.empty() && bindings.ReadLiteral(id, *binding)) return true;
    const auto kind = tree.symbols[binding->value].kind;
    return kind == BindingKind::kParameter ||
        (kind == BindingKind::kCompilerTemporary && At(bindings.scope_uses, binding->value).private_temporary);
  };
  const auto retained_value = [&](ExprId value, std::optional<ExprId> transferred) -> std::optional<ExprId> {
    if (At(bindings.replacements, value.value) != transferred || At(bindings.transports, value.value)) return {};
    if (transferred && (At(bindings.replacements, transferred->value) ||
        At(bindings.transports, transferred->value))) return {};
    return transferred.value_or(value);
  };
  const auto frame_marker = [&](StmtId id) {
    return std::ranges::binary_search(bindings.frame_markers, id);
  };
  const auto repeated_save = [&](StmtId id) {
    if (!original || At(bindings.statements, id.value) ||
        At(loops.initializer_owners, id.value) || At(bindings.statement_values, id.value) ||
        At(bindings.forwarded_values, id.value) || At(bindings.undefined_stores, id.value) ||
        At(bindings.declaration_values, id.value) || At(bindings.declaration_completions, id.value)) return false;
    const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
    if (!statement) return false;
    if (frame_marker(id)) return false;
    if (At(bindings.omitted, id.value)) {
      // Dead-definition recovery can already remove the save and its input.
      const auto* definition = original->definitions.Find(statement->expression);
      return definition && IsPatternExceptionSave(tree, *original, *definition);
    }
    if (bindings.repeated_pattern_saves.empty() || At(bindings.replacements, statement->expression.value) ||
        !At(bindings.normal_stores, statement->expression.value)) return false;
    const auto* save = std::get_if<AssignmentExpr>(&tree.expressions[statement->expression.value].expression);
    if (!save || At(bindings.evaluations, save->value.value) != ExpressionEvaluation::kInert) return false;
    return std::ranges::binary_search(bindings.repeated_pattern_saves, statement->expression);
  };
  const auto inert_omission = [&](StmtId id) {
    if (!At(bindings.omitted, id.value) || At(bindings.statement_values, id.value) ||
        At(bindings.forwarded_values, id.value) || At(bindings.declaration_completions, id.value) ||
        frame_marker(id)) return false;
    const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
    if (!statement) return false;
    // A committed assignment replacement can discard the write even when
    // the original root required evaluation. Only the retained value can
    // establish that the omitted statement separates no pattern events.
    const auto value = At(bindings.replacements, statement->expression.value)
        .value_or(statement->expression);
    // A committed omission can leave a read of a private step result.
    // Reuse the operand proof for these non-observable binding reads.
    return At(bindings.evaluations, value.value) == ExpressionEvaluation::kInert ||
        (binding_read(value) && inert_target_operand(value));
  };
  std::vector<const OriginalCarriedAccess*> carried_stores;
  if (original) {
    for (const auto& access : original->carried_accesses) {
      if (access && access->kind == OriginalCarriedAccessKind::kStore)
        carried_stores.push_back(&*access);
    }
    std::ranges::sort(carried_stores, {}, &OriginalCarriedAccess::expression);
  }
  const auto carried_step = [&](ExprId write, SymbolId storage,
      std::optional<ExprId> transferred) -> std::optional<StatementForm> {
    const auto entry = std::ranges::lower_bound(carried_stores, write, {}, &OriginalCarriedAccess::expression);
    if (entry == carried_stores.end() || (*entry)->expression != write || (*entry)->binding != storage)
      return {};
    // The original carry proof owns the binding. Recheck the write and its
    // intrinsic wrapper, then borrow the committed replacement of its value.
    const auto store = InspectCarriedSlotStore(tree, storage, write,
        tree.expressions[write.value].origin, CarriedStoreResult::kDiscarded);
    if (!store) return {};
    const auto step = retained_value(tree.properties[store->property.value].value, transferred);
    if (!step || !Pattern(tree, *step, PatternAction::kStep)) return {};
    return StatementForm{*step, {}, {}, {}, ArrayPatternCarriedTarget{write, store->syntax.wrapper, storage}};
  };
  // A retained binding at its original statement, with either its original
  // RHS or the exact Step replacement certified by the binding plan.
  const auto form = [&](StmtId id, std::optional<ExprId> transferred = {}, bool object_field = false) -> std::optional<StatementForm> {
    const auto s = id.value;
    const auto decision = At(readable.statements, s);
    if (At(loops.initializer_owners, s) || At(bindings.omitted, s) || decision.omit_snapshot ||
        decision.guard == ReadableGuard::kRemove || At(bindings.statement_values, s) ||
        At(bindings.forwarded_values, s) || At(bindings.undefined_stores, s) ||
        At(bindings.declaration_values, s) || At(bindings.declaration_completions, s)) return {};
    if (const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[s].statement)) {
      const auto storage = bindings.Storage(declaration->symbol);
      // Direct module bindings keep their declaration at the Step. Export
      // aliases remain owned by the record, never by a temporary transport.
      if (!declaration->initializer) return {};
      if (bound[storage.value].module_declaration &&
          (storage != declaration->symbol || object_field ||
           tree.symbols[storage.value].scope != tree.body_scope)) return {};
      const auto value = retained_value(*declaration->initializer, transferred);
      if (!value) return {};
      const auto* step = Pattern(tree, *value);
      const auto* field = object_field ? std::get_if<MemberExpr>(&tree.expressions[value->value].expression) : nullptr;
      if ((!step || (step->action != PatternAction::kStep && step->action != PatternAction::kCollectRest)) &&
          (!field || field->lookup != analysis::PropertyLookup::kObject || !std::holds_alternative<NameId>(field->key))) return {};
      const auto kind = tree.symbols[declaration->symbol.value].declaration;
      if (kind != DeclarationKind::kLet && kind != DeclarationKind::kConst) return {};
      return StatementForm{*value, declaration->symbol, kind};
    }
    const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[s].statement);
    if (!statement) return {};
    const auto expression = statement->expression;
    if (At(bindings.transports, expression.value)) return {};
    if (const auto replacement = At(bindings.replacements, expression.value)) {
      // A dead store can leave a live default expression. Only the exact
      // retained conditional may become a discarded pattern element.
      const auto* save = std::get_if<AssignmentExpr>(&tree.expressions[expression.value].expression);
      if (!save || !std::holds_alternative<SymbolTarget>(save->target) || save->value != *replacement ||
          transferred || object_field || At(bindings.statements, s) ||
          !std::holds_alternative<ConditionalExpr>(tree.expressions[replacement->value].expression)) return {};
      return StatementForm{*replacement, {}, {}};
    }
    const auto initializer = At(bindings.statements, s);
    if (initializer && initializer->assignment != expression) return {};
    if (const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[expression.value].expression)) {
      const auto* target = std::get_if<SymbolTarget>(&assignment->target);
      if (target && !initializer && !frame_marker(id) && !carried_stores.empty()) {
        if (const auto carried = carried_step(expression, target->symbol, transferred)) return carried;
      }
      const auto value = retained_value(assignment->value, transferred);
      if (!value) return {};
      if (!target) {
        const auto& member = std::get<MemberTarget>(assignment->target);
        const auto* key = std::get_if<ComputedKey>(&member.key);
        // Native destructuring prepares the reference before the step. Only
        // inert reads of retained inputs commute with that step. Coercion and
        // the actual Set still happen with the original yielded value.
        if (tree.strictness != Strictness::kStrict || initializer ||
            assignment->lookup != analysis::PropertyLookup::kObject || !inert_target_operand(member.base) ||
            (key && !inert_target_operand(key->expression))) return {};
        return StatementForm{*value, {}, {}, expression};
      }
      if (!initializer) return StatementForm{*value, target->symbol, {}};
      if (initializer->symbol != target->symbol ||
          (initializer->declaration != DeclarationKind::kLet &&
           initializer->declaration != DeclarationKind::kConst)) return {};
      return StatementForm{*value, target->symbol, initializer->declaration};
    }
    if (initializer || transferred) return {};
    return StatementForm{expression, {}, {}};
  };
  // With no live selected value, the missing arm can be a statement.
  // Require the exact moved Step, strict undefined and a scope-free call.
  const auto discarded_default = [&](StmtId id, ExprId step) -> std::optional<ExprId> {
    const auto* branch = std::get_if<IfStmt>(&tree.statements[id.value].statement);
    if (!branch || branch->alternate || frame_marker(id) || !retained_value(branch->condition, {})) return {};
    const auto* test = std::get_if<BinaryExpr>(&tree.expressions[branch->condition.value].expression);
    if (!test || test->operation != analysis::BinaryOperator::kStrictEqual) return {};
    const bool left = bool(retained_value(test->left, step));
    if (!left && !retained_value(test->right, step)) return {};
    const auto other = left ? test->right : test->left;
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[other.value].expression);
    if (!literal || !std::holds_alternative<UndefinedLiteral>(*literal) || !retained_value(other, {})) return {};
    const auto* arm = std::get_if<BlockStmt>(&tree.statements[branch->consequent.value].statement);
    if (!arm || arm->label || arm->child_count != 1 || frame_marker(branch->consequent)) return {};
    const auto body = tree.children[arm->first_child];
    const auto effect = form(body);
    if (!effect || effect->target || effect->member_assignment || effect->carried || frame_marker(body) ||
        !std::holds_alternative<CallExpr>(tree.expressions[effect->value.value].expression)) return {};
    return effect->value;
  };
  for (const auto& node : tree.statements) {
    const auto* block = std::get_if<BlockStmt>(&node.statement);
    if (!block) continue;
    for (std::uint32_t i = 0; i < block->child_count; ++i) {
      const auto acquire = tree.children[block->first_child + i];
      const auto head = form(acquire);
      if (!head || !head->target) continue;
      const auto* acquisition = Pattern(tree, head->value, PatternAction::kAcquire);
      if (!acquisition) continue;
      bool skipped_saves = false;
      const auto next_member = [&](std::uint32_t index) {
        while (index < block->child_count && repeated_save(tree.children[block->first_child + index])) {
          skipped_saves = true;
          ++index;
        }
        return index;
      };
      const auto next_step_consumer = [&](std::uint32_t from) {
        auto following = next_member(from);
        while (following < block->child_count &&
               inert_omission(tree.children[block->first_child + following]))
          following = next_member(following + 1);
        return following;
      };
      auto record = *head->target;
      struct Parent { SymbolId record; std::optional<ExprId> initializer; };
      std::vector<Parent> parents;
      bool nested = false;
      const auto first = static_cast<std::uint32_t>(out.targets.size());
      const auto first_store = static_cast<std::uint32_t>(out.stores.size());
      std::optional<StmtId> close;
      bool declared = false, assigned = false, mutable_binding = false, distinct = true;
      bool fixed_constant = false, lexical_declarations = false;
      bool strict_rest = false, computed_default = false;
      bool member_targets = false;
      bool carried_targets = false;
      bool private_initialization = true;
      bool stageable_initialization = true;
      std::uint32_t discard_count = 0;
      const auto local_declaration = [&](SymbolId target, StmtId member) {
        return !std::holds_alternative<DeclarationStmt>(tree.statements[member.value].statement) ||
            tree.symbols[bindings.Storage(target).value].scope == block->scope;
      };
      const auto record_target = [&](SymbolId target, std::optional<DeclarationKind> declaration, StmtId member) {
        const auto storage = bindings.Storage(target);
        lexical_declarations |= std::holds_alternative<DeclarationStmt>(tree.statements[member.value].statement);
        (declaration ? declared : assigned) = true;
        mutable_binding |= declaration == DeclarationKind::kLet;
        // A private single-assignment temporary may share a let pattern
        // with a mutable captured cell. Never weaken a user const binding.
        if (declaration == DeclarationKind::kConst) {
          const auto& symbol = tree.symbols[storage.value];
          fixed_constant |= symbol.kind != BindingKind::kCompilerTemporary &&
              !At(bindings.scope_uses, storage.value).private_temporary;
        }
        if (declaration) {
          const auto use = At(bindings.scope_uses, storage.value);
          const bool private_storage = use.private_temporary && !use.unlocated && use.first == member;
          private_initialization &= private_storage;
          const auto& symbol = tree.symbols[storage.value];
          stageable_initialization &= private_storage ||
              (bindings.rest_capture_uses_complete && !use.capture_at_or_before_first_use &&
               !use.unlocated && use.first == member && symbol.kind == BindingKind::kLocal && symbol.scope == block->scope);
        }
        distinct &= !bound[storage.value].pattern_target;
        bound[storage.value].pattern_target = true;
      };
      const auto object_field = [&](StmtId id, std::optional<ExprId> transfer,
          std::optional<ExprId> element, std::optional<SymbolId> storage) -> std::optional<ArrayPatternTarget> {
        const auto field = form(id, transfer, true);
        const auto* access = field ? std::get_if<MemberExpr>(&tree.expressions[field->value.value].expression) : nullptr;
        const auto* key = access ? std::get_if<NameId>(&access->key) : nullptr;
        if (!key || field->member_assignment || access->lookup != analysis::PropertyLookup::kObject ||
            !retained_value(access->base, element) || (!element && binding_read(access->base) != storage) ||
            frame_marker(id) || (field->target && !local_declaration(*field->target, id))) return {};
        return ArrayPatternTarget{id, field->target, field->declaration, {}, {}, {}, {}, {}, ArrayTargetKind::kElement, *key};
      };
      const auto record_object = [&](StmtId element, std::size_t first_field) {
        const auto open = ArrayPatternTarget{element, {}, {}, {}, {}, {}, {}, {}, ArrayTargetKind::kOpenObject};
        out.targets.insert(out.targets.begin() + static_cast<std::ptrdiff_t>(first_field), open);
        for (auto at = first_field + 1; at < out.targets.size(); ++at) {
          const auto& field = out.targets[at];
          if (field.symbol) record_target(*field.symbol, field.declaration, field.statement);
          else ++discard_count;
        }
        out.targets.push_back({out.targets.back().statement, {}, {}, {}, {}, {}, {}, {}, ArrayTargetKind::kCloseObject});
        nested = true;
      };
      std::uint32_t j = next_member(i + 1);
      for (; j < block->child_count; j = next_member(j + 1)) {
        auto member = tree.children[block->first_child + j];
        auto current = form(member);
        struct Preparation { SymbolId binding; ArrayTargetPreparation source; };
        // A Reference consumes at most one base and one computed key.
        // Their retained roots can contain independently checked expression
        // subtrees, but no other statement may run between the preparations
        // and the iterator step.
        std::array<Preparation, 2> preparations{};
        std::size_t prepared = 0;
        while (current && current->target && !Pattern(tree, current->value) &&
               prepared < preparations.size() && j + 1 < block->child_count) {
          const auto storage = bindings.Storage(*current->target);
          const auto use = At(bindings.scope_uses, storage.value);
          if (!use.IsolatedDefinitionRead() || use.first != member ||
              bound[storage.value].module_declaration) break;
          if (frame_marker(member)) break;
          const auto following = next_member(j + 1);
          if (following == block->child_count) break;
          preparations[prepared++] = {storage, {member, current->value}};
          j = following;
          member = tree.children[block->first_child + j];
          current = form(member);
        }
        std::optional<ExprId> nested_step;
        std::optional<StmtId> step_statement;
        std::optional<ExprId> initializer;
        if (!prepared && current && current->target && !frame_marker(member)) {
          const auto* raw = Pattern(tree, current->value, PatternAction::kStep);
          const auto storage = bindings.Storage(*current->target);
          const auto use = At(bindings.scope_uses, storage.value);
          if (raw && !raw->fallback && use.private_temporary && !use.unlocated && !use.read_at_first &&
              !bound[storage.value].module_declaration &&
              use.references == BindingScopeUse::kDefaultReferences && use.first == member) {
            const auto following = next_step_consumer(j + 1);
            if (following < block->child_count) {
              const auto dest = tree.children[block->first_child + following];
              auto next = form(dest);
              if (next && use.last == dest && !frame_marker(dest) && !next->member_assignment && !next->carried &&
                  (!next->target || bindings.Storage(*next->target) != storage)) {
                // The selected iterable can be consumed directly by the
                // child acquire. Its default belongs after the nested target.
                const auto* child = next->target ? Pattern(tree, next->value, PatternAction::kAcquire) : nullptr;
                const auto selected = child ? child->operand : next->value;
                if (retained_value(selected, {}) && (initializer = default_arm(selected, storage))) {
                  step_statement = member;
                  if (child) nested_step = current->value;
                  else next->value = current->value;
                  current = next;
                  member = dest;
                  j = following;
                }
              }
            }
          }
        }
        if (!current && At(bindings.omitted, member.value) && j + 1 < block->child_count) {
          // The binding plan may remove a private result slot and transfer the
          // very same Step to the following real binding. Use that committed
          // replacement, without rediscovering uses or moving another effect.
          const auto* producer = std::get_if<ExpressionStmt>(&tree.statements[member.value].statement);
          const auto* assignment = producer
              ? std::get_if<AssignmentExpr>(&tree.expressions[producer->expression.value].expression) : nullptr;
          const auto* step = assignment ? Pattern(tree, assignment->value, PatternAction::kStep) : nullptr;
          if (step && ReadsRecord(tree, step->operand, record)) {
            auto following = next_step_consumer(j + 1);
            if (following + 1 < block->child_count && !prepared && !step->fallback && !frame_marker(member)) {
              // A local export's omitted ordinary TDZ read can precede the
              // committed transfer. Its native PutValue checks the same cell.
              const auto guard = tree.children[block->first_child + following];
              const auto dest = tree.children[block->first_child + following + 1];
              const auto* stmt = std::get_if<ExpressionStmt>(&tree.statements[guard.value].statement);
              const auto* read = stmt ? std::get_if<SymbolExpr>(&tree.expressions[stmt->expression.value].expression) : nullptr;
              if (read && read->loading == analysis::ModuleLoading::kOrdinary &&
                  read->domain == analysis::ModuleDomain::kOrdinary && !read->approximate_import &&
                  At(bindings.omitted, guard.value) && !frame_marker(guard) && !frame_marker(dest) &&
                  retained_value(stmt->expression, {}) && !At(bindings.statement_values, guard.value) &&
                  !At(bindings.forwarded_values, guard.value) && !At(bindings.declaration_completions, guard.value)) {
                const auto store = form(dest, assignment->value);
                const auto cell = bindings.ReadBinding(stmt->expression, read->symbol);
                if (store && store->target && !store->declaration && bound[cell.value].module_declaration &&
                    bindings.Storage(*store->target) == cell) ++following;
              }
            }
            if (following < block->child_count) {
              const auto destination = tree.children[block->first_child + following];
              if (!prepared && !step->fallback && !frame_marker(member)) {
                initializer = discarded_default(destination, assignment->value);
                if (initializer) {
                  step_statement = member;
                  current = StatementForm{assignment->value, {}, {}};
                }
              }
              if (!current) current = form(destination, assignment->value);
              if (!current && !prepared && !step->fallback && !frame_marker(member)) {
                if (auto field = object_field(destination, {}, assignment->value, {})) {
                  const auto first_field = out.targets.size();
                  out.targets.push_back(std::move(*field));
                  record_object(member, first_field);
                  j = following;
                  continue;
                }
              }
              if (!current && !prepared) {
                const auto target = form(destination);
                const auto* inner = target && target->target ?
                    Pattern(tree, target->value, PatternAction::kAcquire) : nullptr;
                if (inner && retained_value(inner->operand, assignment->value)) {
                  current = target;
                  nested_step = assignment->value;
                  step_statement = member;
                }
              }
              if (current) { member = destination; j = following; }
            }
          }
        }
        if (!current && inert_omission(member)) continue;
        if (!current) break;
        if (const auto* step = Pattern(tree, current->value, PatternAction::kStep);
            step && !prepared && current->target && !step->fallback && ReadsRecord(tree, step->operand, record)) {
          const auto storage = bindings.Storage(*current->target);
          const auto use = At(bindings.scope_uses, storage.value);
          if (use.private_temporary && !use.unlocated && use.first == member && use.last && use.last != member &&
              use.writes == BindingScopeUse::Writes::kOne && !frame_marker(member)) {
            const auto first_field = out.targets.size();
            auto following = next_member(j + 1);
            for (; following < block->child_count; following = next_member(following + 1)) {
              const auto id = tree.children[block->first_child + following];
              auto field = object_field(id, {}, {}, storage);
              if (!field && At(bindings.omitted, id.value) && !frame_marker(id)) {
                const auto* producer = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
                const auto* assign = producer ? std::get_if<AssignmentExpr>(&tree.expressions[producer->expression.value].expression) : nullptr;
                const auto destination = next_member(following + 1);
                if (assign && destination < block->child_count) {
                  field = object_field(tree.children[block->first_child + destination], assign->value, {}, storage);
                  if (field) { field->step_statement = id; following = destination; }
                }
              }
              if (!field) break;
              out.targets.push_back(*field);
              if (id == use.last || field->statement == use.last) break;
            }
            if (out.targets.size() != first_field &&
                (out.targets.back().statement == use.last || out.targets.back().step_statement == use.last)) {
              // Each Get remains in the element interval. All uses of the
              // private element are these receiver reads, so the temporary
              // store can become the native nested object's input.
              record_object(member, first_field);
              j = following;
              continue;
            }
            out.targets.resize(first_field);
          }
        }
        if (!initializer && current->target && j + 1 < block->child_count) {
          const auto* step = Pattern(tree, current->value, PatternAction::kStep);
          const auto storage = bindings.Storage(*current->target);
          const auto use = At(bindings.scope_uses, storage.value);
          if (step && ReadsRecord(tree, step->operand, record) && storage != bindings.Storage(record) &&
              use.IsolatedDefinitionRead() && use.first == member) {
            const auto following = next_member(j + 1);
            const auto destination = following < block->child_count ?
                std::optional{tree.children[block->first_child + following]} : std::nullopt;
            auto next = destination && use.last == destination ? form(*destination) : std::nullopt;
            if (next) {
              const auto* inner = next->target && !prepared ?
                  Pattern(tree, next->value, PatternAction::kAcquire) : nullptr;
              bool destination_ready = false;
              if (inner && binding_read(inner->operand) == storage &&
                  retained_value(inner->operand, {}) && !frame_marker(member) && !frame_marker(*destination)) {
                // A retained private Step result can feed a nested acquire
                // just as a committed replacement can. Its only read is the
                // iterable operand, after the Step and before any other effect.
                nested_step = current->value;
                destination_ready = true;
              } else if (const bool direct = binding_read(next->value) == storage; direct && next->member_assignment) {
                const auto& assignment = std::get<AssignmentExpr>(tree.expressions[next->member_assignment->value].expression);
                const auto& target = std::get<MemberTarget>(assignment.target);
                const auto* key = std::get_if<ComputedKey>(&target.key);
                // The member RHS is the private slot's only read, never the base or key.
                destination_ready = binding_read(target.base) != storage && (!key || binding_read(key->expression) != storage);
              } else if (direct && next->target && !next->declaration) {
                const auto expr = std::get<ExpressionStmt>(tree.statements[destination->value].statement).expression;
                // The intervening store must commit directly after the step,
                // before the next advance or any observable iterator close.
                // A native pattern must not add a throwing PutValue here.
                destination_ready = At(bindings.normal_stores, expr.value) &&
                    !frame_marker(member) && !frame_marker(*destination);
              }
              if (destination_ready) {
                step_statement = member;
                if (!nested_step) next->value = current->value;
                current = std::move(next);
                member = *destination;
                j = following;
              }
            }
          }
        }
        const auto* step = Pattern(tree, current->value);
        if (step && step->action == PatternAction::kAcquire && current->target && !prepared) {
          // The inner acquisition must consume the enclosing Step itself.
          // Independent acquisitions cannot cross a close or an intervening use.
          const auto* input = Pattern(tree, nested_step.value_or(step->operand), PatternAction::kStep);
          if (!input || input->fallback || !ReadsRecord(tree, input->operand, record)) break;
          parents.push_back({record, initializer});
          computed_default |= initializer.has_value();
          nested = true;
          record = *current->target;
          out.targets.push_back({member, {}, {}, {}, step_statement, {}, {}, {}, ArrayTargetKind::kOpen});
          out.targets.back().initializer = initializer;
          continue;
        }
        if (step && (step->action == PatternAction::kStep || step->action == PatternAction::kCollectRest)) {
          const bool rest = step->action == PatternAction::kCollectRest;
          if (!ReadsRecord(tree, step->operand, record)) break;
          std::optional<ArrayTargetPreparation> base, key;
          if (prepared) {
            if (rest || !current->member_assignment) break;
            const auto& assignment = std::get<AssignmentExpr>(tree.expressions[current->member_assignment->value].expression);
            const auto& target = std::get<MemberTarget>(assignment.target);
            const auto* computed = std::get_if<ComputedKey>(&target.key);
            const auto base_binding = binding_read(target.base);
            const auto key_binding = computed ? binding_read(computed->expression) : std::nullopt;
            bool matched = true;
            for (const auto& preparation : std::span(preparations).first(prepared)) {
              const auto use = At(bindings.scope_uses, preparation.binding.value);
              if (use.last != member) { matched = false; break; }
              if (base_binding == preparation.binding && !key && !base)
                base = preparation.source;
              else if (key_binding == preparation.binding && !key)
                key = preparation.source;
              else { matched = false; break; }
            }
            // An unprepared base must be stable across the prepared key.
            if (!matched) break;
            if (key && !base && base_binding) {
              const auto& use = At(bindings.scope_uses, base_binding->value);
              // Entry identity rules out mapped arguments and external writes.
              // Explicit writes, including those inside the key, still matter.
              if (!use.private_temporary &&
                  !(use.stable_entry && use.writes == BindingScopeUse::Writes::kNone)) break;
            }
          }
          if (current->target) {
            if (!local_declaration(*current->target, member)) break;
            record_target(*current->target, current->declaration, member);
          } else if (current->member_assignment || current->carried) {
            member_targets = assigned = true;
          } else if (!rest) ++discard_count;
          out.targets.push_back({member, current->target, current->declaration,
              current->member_assignment, step_statement, base, key, step->fallback});
          auto& target = out.targets.back();
          target.initializer = initializer;
          computed_default |= initializer.has_value();
          target.carried = current->carried;
          carried_targets |= current->carried.has_value();
          if (!rest && current->target && !prepared && !frame_marker(member)) {
            const auto storage = bindings.Storage(*current->target);
            target.first_store = static_cast<std::uint32_t>(out.stores.size());
            bool publishes_snapshot = false;
            auto last = j;
            for (auto following = next_step_consumer(j + 1); following < block->child_count;
                 following = next_step_consumer(following + 1)) {
              const auto id = tree.children[block->first_child + following];
              const auto store = form(id);
              if (!store || !store->target || store->declaration || store->carried || frame_marker(id)) break;
              const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
              const auto source = binding_read(store->value);
              if (!statement || !source || !At(bindings.normal_stores, statement->expression.value) ||
                  At(bindings.evaluations, store->value.value) != ExpressionEvaluation::kInert) break;
              const auto destination = bindings.Storage(*store->target);
              const auto& symbol = tree.symbols[destination.value];
              const bool snapshot = symbol.temporary == TemporaryReason::kExceptionSnapshot;
              if (bound[destination.value].module_declaration ||
                  (*source != storage && !snapshot)) break;
              // The checked local stores run in their original order after
              // this yielded value, before a later step can fail or reenter.
              out.stores.push_back({id, statement->expression});
              publishes_snapshot |= snapshot;
              last = following;
            }
            if (publishes_snapshot) {
              target.store_count = static_cast<std::uint32_t>(out.stores.size()) - target.first_store;
              assigned = true;
              j = last;
            } else {
              out.stores.resize(target.first_store);
            }
          }
          if (rest) {
            close = member;
            strict_rest = true;
            break;
          }
          continue;
        }
        if (const auto* end = Pattern(tree, current->value, PatternAction::kClose);
            end && !prepared && !current->target && !current->member_assignment && ReadsRecord(tree, end->operand, record)) {
          if (!parents.empty()) {
            out.targets.push_back({member, {}, {}, {}, {}, {}, {}, {}, ArrayTargetKind::kClose});
            out.targets.back().initializer = parents.back().initializer;
            record = parents.back().record;
            parents.pop_back();
            continue;
          }
          close = member;
        }
        break;
      }
      for (std::uint32_t k = first; k < out.targets.size(); ++k) {
        if (out.targets[k].symbol) bound[bindings.Storage(*out.targets[k].symbol).value].pattern_target = false;
      }
      // A declaration pattern cannot write an existing binding. Introduce
      // private storage in the same block only if its first direct use is
      // the original Step. Iterator effects cannot observe that storage.
      const bool mixed = declared && assigned;
      // The strict collector performs user-observable indexed writes. New
      // declarations may receive staged results only if all of their reads
      // and closure creations follow the run, in the same lexical activation.
      const bool stage_rest = strict_rest && declared && !private_initialization &&
          stageable_initialization;
      // Ordinary indexed assignment requires the same strict Set operation.
      if (!close || (declared && !distinct) ||
          (lexical_declarations && mutable_binding && fixed_constant && !stage_rest) ||
          ((mixed || strict_rest) && !private_initialization && !stage_rest) ||
          (strict_rest && (computed_default || nested || member_targets || out.stores.size() != first_store ||
                           tree.strictness != Strictness::kStrict))) {
        out.targets.resize(first);
        out.stores.resize(first_store);
        continue;
      }
      ArrayPatternSurface surface{acquire, *close, acquisition->operand, first,
          static_cast<std::uint32_t>(out.targets.size() - first), discard_count, {},
          !stage_rest && (mixed || (strict_rest && declared)), strict_rest, stage_rest};
      if (!strict_rest) {
        if (declared && !mixed) surface.declaration = mutable_binding ? DeclarationKind::kLet : DeclarationKind::kConst;
        else if (discard_count && !assigned) surface.declaration = DeclarationKind::kConst;
      }
      out.needs_discard_bindings |= discard_count != 0 || strict_rest || carried_targets ||
          out.stores.size() != first_store;
      out.statements[acquire.value] = static_cast<std::uint32_t>(out.patterns.size());
      out.patterns.push_back(surface);
      for (std::uint32_t k = first; k < out.targets.size(); ++k) {
        const auto& target = out.targets[k];
        auto& origin = out.members[target.statement.value];
        // The native target will publish the original assignment span.
        // Omitting the statement must keep that span and its printed operands.
        if (target.carried) origin = target.carried->write;
        else if (target.member_assignment) origin = *target.member_assignment;
        else origin = FoldedArrayPatternMember{};
        if (const auto step = target.step_statement) {
          out.members[step->value] = FoldedArrayPatternMember{};
          if (target.initializer) origin = *target.initializer;
          else if (target.symbol && !strict_rest)
            origin = std::get<ExpressionStmt>(tree.statements[target.statement.value].statement).expression;
        }
        if (const auto& base = target.base) out.members[base->statement.value] = base->value;
        if (const auto& key = target.key) out.members[key->statement.value] = key->value;
      }
      for (std::size_t k = first_store; k < out.stores.size(); ++k) {
        const auto& store = out.stores[k];
        out.members[store.statement.value] = store.assignment;
      }
      for (std::uint32_t at = i + 1; skipped_saves && at < j; ++at) {
        const auto member = tree.children[block->first_child + at];
        if (repeated_save(member)) out.members[member.value] = FoldedArrayPatternMember{};
      }
      out.members[close->value] = FoldedArrayPatternMember{};
      i = j;
    }
  }
  return out;
}
}  // namespace abcd::source

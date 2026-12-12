// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "carried_recovery.h"

#include "carried_declarations.h"
#include "carried_slot.h"
#include "original_flow.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Access = OriginalCarriedAccessKind;
using Kind = CarriedRecoveryKind;

void Require(bool condition) { RequireTree(condition, TreeStructureError::kOwnership); }

class Index {
 public:
  Index(const FunctionTree& tree, const OriginalFlow& original, TreeCheckBudget& budget)
      : tree_(tree), original_(original), budget_(budget) {
    Require(original.cells.has_value() &&
        original.carried_accesses.size() == original.operations.size() &&
        original.cells->references.size() == original.operations.size());
    budget_.Array(result_.expressions, tree_.expressions.size());
    budget_.Array(result_.actions, original_.operations.size());
    budget_.Array(states_, tree_.symbols.size());
    budget_.Array(pending_, tree_.symbols.size());
    budget_.Array(slots_, original_.cells->bindings.size());
    budget_.Array(declarations_, tree_.statements.size());
    budget_.Array(result_.bindings, tree_.symbols.size());
    budget_.Array(result_.statements, tree_.statements.size());
    budget_.Array(result_.opaque_values, original_.values.size());
    if (!original_.guarded_local_slots.empty())
      budget_.Array(guarded_locals_, original_.cells->bindings.size());
  }

  CarriedRecoveryIndex Run() {
    for (const auto& slot : original_.carried_slots) Slot(slot);
    for (const auto cell : original_.guarded_local_slots) LocalSlot(cell);
    for (const auto& seed : original_.carried_seeds) Seed(seed);
    for (std::uint32_t i = 0; i < original_.carried_accesses.size(); ++i) {
      budget_.Step();
      const auto& access = original_.carried_accesses[i];
      if (access && access->kind == Access::kGuard) Guard({i}, *access);
    }
    for (std::uint32_t i = 0; i < original_.carried_accesses.size(); ++i) {
      budget_.Step();
      const auto& access = original_.carried_accesses[i];
      if (access && access->kind != Access::kGuard && !result_.actions[i])
        Operation({i}, *access);
    }
    CheckPrivateUses();
    if (!original_.canonical_values.empty()) {
      Require(original_.canonical_values.size() == result_.opaque_values.size());
      for (std::size_t i = 0; i < result_.opaque_values.size(); ++i) {
        budget_.Step();
        const auto canonical = original_.canonical_values[i].value;
        Require(canonical < result_.opaque_values.size());
        if (result_.opaque_values[i]) result_.opaque_values[canonical] = 1;
      }
      for (std::size_t i = 0; i < result_.opaque_values.size(); ++i) {
        budget_.Step();
        result_.opaque_values[i] |= result_.opaque_values[original_.canonical_values[i].value];
      }
    }
    return std::move(result_);
  }

 private:
  template <class T>
  const T* Node(ExprId id, TreeOriginId origin) const {
    if (id.value >= tree_.expressions.size()) return nullptr;
    const auto& node = tree_.expressions[id.value];
    return node.origin == origin ? std::get_if<T>(&node.expression) : nullptr;
  }
  void Mark(ExprId expr, Kind kind) {
    Require(expr.value < result_.expressions.size() && result_.expressions[expr.value] == Kind::kOrdinary);
    result_.expressions[expr.value] = kind;
  }
  const OriginalOperation& Raw(OpId id) const {
    Require(id.value < original_.operations.size());
    const auto& op = original_.operations[id.value];
    Require(op.life == ValueLife::kLive && op.origin.value < original_.origins.size() &&
        op.origin.value < tree_.origins.size());
    return op;
  }
  const OriginalCellBinding& Cell(CellId id) const {
    Require(id.value < original_.cells->bindings.size());
    return original_.cells->bindings[id.value];
  }
  void Slot(const OriginalCarriedSlot& slot) {
    budget_.Step();
    const auto& cell = Cell(slot.cell);
    Require(cell.declaration == slot.declaration && !cell.activation &&
        !slots_[slot.cell.value] && slot.pending.value < pending_.size() &&
        !pending_[slot.pending.value] && cell.binding.value < states_.size() &&
        std::holds_alternative<EnvironmentId>(cell.storage.environment) &&
        VerifyCarriedDeclaration(tree_, slot.loop, slot.ordinal, slot.declaration,
                                 cell.binding, slot.pending));
    pending_[slot.pending.value] = 1;
    states_[cell.binding.value] = 1;
    result_.bindings[cell.binding.value] = 1;
    result_.bindings[slot.pending.value] = 1;
    result_.statements[slot.declaration.value] = 1;
    slots_[slot.cell.value] = &slot;
    declarations_[slot.declaration.value] = 1;
    const auto& declaration = std::get<DeclarationStmt>(tree_.statements[slot.declaration.value].statement);
    Mark(*declaration.initializer, Kind::kPendingRead);
  }
  void Seed(const OriginalCarriedSeed& seed) {
    budget_.Step();
    const auto& op = Raw(seed.allocation);
    const auto* slot = seed.cell.value < slots_.size() ? slots_[seed.cell.value] : nullptr;
    Require(slot && VerifyCarriedSeed(tree_, seed.statement, slot->pending, {op.origin.value}));
    const auto effects = LanguageEffect::kAllocation | LanguageEffect::kEnvironmentRead;
    Require(op.normal == (effects | LanguageEffect::kEnvironmentWrite) && op.before_throw == effects &&
        op.exceptional == ExceptionalCompletion::kMayThrow && !op.use_count);
    const auto& statement = std::get<ExpressionStmt>(tree_.statements[seed.statement.value].statement);
    Mark(statement.expression, Kind::kSeed);
    result_.statements[seed.statement.value] = 1;
  }
  void LocalSlot(CellId id) {
    budget_.Step();
    const auto& cell = Cell(id);
    Require(cell.activation && cell.activation->marker && cell.declaration &&
        cell.declaration->value < tree_.statements.size() && !slots_[id.value] &&
        !guarded_locals_[id.value] && cell.binding.value < states_.size() &&
        std::holds_alternative<EnvironmentId>(cell.storage.environment));
    const auto& statement = tree_.statements[cell.declaration->value];
    const auto* declaration = std::get_if<DeclarationStmt>(&statement.statement);
    const auto& allocation = Raw(cell.activation->operation);
    const auto& symbol = tree_.symbols[cell.binding.value];
    Require(declaration && !declaration->initializer && declaration->symbol == cell.binding &&
        statement.origin.value == allocation.origin.value && symbol.kind == BindingKind::kLocal &&
        symbol.declaration == DeclarationKind::kLet && symbol.scope == cell.scope);
    guarded_locals_[id.value] = 1;
    states_[cell.binding.value] = 1;
    result_.bindings[cell.binding.value] = 1;
    result_.statements[cell.declaration->value] = 1;
    declarations_[cell.declaration->value] = 1;
  }
  void CheckReference(OpId op, const OriginalCarriedAccess& access, CellAccessKind kind,
                      ExprId expression) {
    const auto& ref = original_.cells->references[op.value];
    Require(ref && ref->cell == access.cell && ref->kind == kind && ref->expression == expression);
  }
  void CheckBinding(const OriginalCarriedAccess& access) {
    const auto& cell = Cell(access.cell);
    Require(access.binding.value < tree_.symbols.size());
    if (access.pending || access.kind == Access::kRestore) {
      const auto* slot = slots_[access.cell.value];
      Require(slot && slot->pending == access.binding);
    } else {
      Require(cell.binding == access.binding &&
          (slots_[access.cell.value] || (!guarded_locals_.empty() && guarded_locals_[access.cell.value]) ||
              std::holds_alternative<CapturedDepth>(cell.storage.environment)));
      states_[access.binding.value] = 1;
      result_.bindings[access.binding.value] = 1;
    }
  }
  CarriedSlotRead Read(const OriginalCarriedAccess& access, ExprId occurrence, TreeOriginId origin) {
    const auto* member = Node<MemberExpr>(occurrence, origin);
    const auto* key = member ? std::get_if<NameId>(&member->key) : nullptr;
    Require(key != nullptr);
    const auto matched = VerifyCarriedSlotRead(tree_, {access.binding, *key}, occurrence, origin);
    Require(matched.has_value());
    return *matched;
  }
  void Guard(OpId id, const OriginalCarriedAccess& access) {
    CheckBinding(access);
    Require(access.load && access.load->value < original_.carried_accesses.size());
    const auto load = *access.load;
    const auto& read = original_.carried_accesses[load.value];
    const auto& guard = Raw(id);
    const auto& raw = Raw(load);
    Require(read && read->kind == Access::kLoad && !read->load && !read->name &&
        read->expression == access.expression && read->binding == access.binding && read->cell == access.cell &&
        guard.normal == LanguageEffect::kGuard && guard.before_throw == LanguageEffect::kGuard &&
        guard.exceptional == ExceptionalCompletion::kMayThrow && !guard.result &&
        raw.result && raw.normal == CarriedRecoveryEffects(Kind::kStateRead).normal &&
        raw.before_throw == LanguageEffect::kNone && raw.exceptional == ExceptionalCompletion::kImpossible);
    if (!access.name) {
      Require(guard.initialized_guard && guard.initialized_guard->load == load &&
              guard.initialized_guard->value == *raw.result);
      return;
    }
    const auto* region = FindOriginalActionRegion(original_, id);
    Require(region && region == FindOriginalActionRegion(original_, load) &&
        region->kind == OriginalReadKind::kCarriedCapture && region->entry == load &&
        region->exit == id && region->result == load && region->reference == access.binding &&
        region->expression == access.expression);
    const auto& name = *access.name;
    Require(name.name.value < tree_.texts.size() && name.spelling &&
        tree_.texts[name.name.value] == *name.spelling &&
        IsSourceIdentifier(std::u16string_view{*name.spelling}));
    Require(guard.use_count == 1 && guard.first_use.value < original_.uses.size());
    const auto& operand = original_.uses[guard.first_use.value];
    const auto* value = std::get_if<ValueId>(&operand.operand);
    Require(operand.owner == decltype(operand.owner){id} && operand.role == OperandRole::kGuardValue &&
        operand.life == ValueLife::kLive && value && (*value == *raw.result ||
        (value->value < original_.canonical_values.size() &&
         raw.result->value < original_.canonical_values.size() &&
         original_.canonical_values[value->value] == original_.canonical_values[raw.result->value])));
    const TreeOriginId read_origin{raw.origin.value};
    Require(access.expression.value < tree_.expressions.size());
    const auto* choice = std::get_if<ConditionalExpr>(&tree_.expressions[access.expression.value].expression);
    Require(choice != nullptr);
    const auto read_state = VerifyCarriedSlotHoleTest(tree_, access.binding, choice->condition, read_origin);
    const auto* thrower = Node<NamedTdzExpr>(choice->consequent, {guard.origin.value});
    Require(read_state && thrower && thrower->name == name.name);
    const auto payload = Read(access, choice->alternate, read_origin);
    CheckReference(load, access, CellAccessKind::kLoad, *read_state);
    Mark(access.expression, Kind::kGuard);
    Mark(*read_state, Kind::kStateRead);
    Mark(choice->consequent, Kind::kTdz);
    // Testing and extracting are separated only by the guard. The success
    // branch has no callback, side effect or suspension which resamples state.
    Mark(payload.state, Kind::kPendingRead);
    Mark(payload.value, Kind::kPayload);
    result_.actions[load.value] = *read_state;
  }
  void Operation(OpId id, const OriginalCarriedAccess& access) {
    CheckBinding(access);
    const auto& op = Raw(id);
    const TreeOriginId origin{op.origin.value};
    Require(!access.load && !access.name && op.expression == access.expression &&
        op.before_throw == LanguageEffect::kNone && op.exceptional == ExceptionalCompletion::kImpossible);
    auto& action = result_.actions[id.value];
    switch (access.kind) {
      case Access::kLoad: {
        const auto read = Read(access, access.expression, origin);
        CheckReference(id, access, CellAccessKind::kLoad, read.state);
        Mark(read.state, Kind::kStateRead);
        Mark(read.value, Kind::kPayload);
        action = read.state;
        break;
      }
      case Access::kSnapshot:
        Require(VerifyCarriedSlotStateValue(tree_, access.binding, access.expression, origin) &&
            op.result && op.result->value < result_.opaque_values.size());
        result_.opaque_values[op.result->value] = 1;
        CheckReference(id, access, CellAccessKind::kLoad, access.expression);
        Mark(access.expression, Kind::kStateRead);
        action = access.expression;
        break;
      case Access::kStore: {
        const auto store = InspectCarriedSlotStore(tree_, access.binding, access.expression,
            origin, Node<MemberExpr>(access.expression, origin) ? CarriedStoreResult::kValue :
                                                                CarriedStoreResult::kDiscarded);
        Require(store.has_value());
        CheckReference(id, access, CellAccessKind::kStore, store->syntax.write);
        Require(op.write == OriginalWriteSite{store->syntax.write});
        Mark(store->syntax.wrapper, Kind::kWrapper);
        Mark(store->syntax.write, Kind::kStore);
        if (store->syntax.projected_result) Mark(*store->syntax.projected_result, Kind::kPayload);
        action = store->syntax.write;
        break;
      }
      case Access::kRestore: {
        const auto input = CarriedRestoreInput(tree_, access.expression, access.binding, origin);
        Require(input && op.use_count == 1 && op.first_use.value < original_.uses.size() &&
            input->value < original_.input_ranges.size());
        const auto& raw_use = original_.uses[op.first_use.value];
        const auto* saved = std::get_if<ValueId>(&raw_use.operand);
        const auto range = original_.input_ranges[input->value];
        Require(raw_use.owner == decltype(raw_use.owner){id} && raw_use.role == OperandRole::kStoredValue &&
            raw_use.life == ValueLife::kLive && saved && saved->value < result_.opaque_values.size() &&
            range.first <= original_.inputs.size() && range.count <= original_.inputs.size() - range.first);
        bool recorded = false;
        for (const auto& occurrence : std::span(original_.inputs).subspan(range.first, range.count)) {
          budget_.Step();
          if (occurrence.occurrence != op.first_use) continue;
          const auto* actual = std::get_if<ValueId>(&occurrence.operand);
          Require(!recorded && occurrence.expression == input && actual && *actual == *saved);
          recorded = true;
        }
        Require(recorded);
        result_.opaque_values[saved->value] = 1;
        Mark(access.expression, Kind::kRestore);
        action = access.expression;
        break;
      }
      case Access::kGuard: throw TreeStructureError::kOwnership;
    }
    Require(op.normal == CarriedRecoveryEffects(result_.Kind(*action)).normal);
  }
  void CheckPrivateUses() {
    // A private wrapper only lives in this initialized state, in the temporary
    // carrying its verified snapshot, or in a closure's proved lexical alias.
    // Pending itself is never captured or evaluated by arbitrary source.
    for (const auto binding : tree_.closure_captures) {
      budget_.Step();
      Require(binding.value < pending_.size() && !pending_[binding.value]);
    }
    for (std::uint32_t i = 0; i < tree_.statements.size(); ++i) {
      budget_.Step();
      const auto* declaration = std::get_if<DeclarationStmt>(&tree_.statements[i].statement);
      if (!declaration) continue;
      const auto symbol = declaration->symbol.value;
      Require(symbol < states_.size());
      if (states_[symbol]) Require(declarations_[i]);
      if (pending_[symbol]) {
        Require(VerifyCarriedPending(tree_, {i}, declaration->symbol));
        result_.statements[i] = 1;
      }
    }
    for (std::uint32_t i = 0; i < tree_.expressions.size(); ++i) {
      budget_.Step();
      const auto& expr = tree_.expressions[i].expression;
      std::optional<SymbolId> symbol;
      if (const auto* read = std::get_if<SymbolExpr>(&expr)) symbol = read->symbol;
      if (const auto* update = std::get_if<UpdateExpr>(&expr)) symbol = update->symbol;
      if (const auto* assignment = std::get_if<AssignmentExpr>(&expr))
        if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) symbol = target->symbol;
      if (!symbol) continue;
      Require(symbol->value < states_.size());
      if (pending_[symbol->value] || states_[symbol->value])
        Require(result_.expressions[i] != Kind::kOrdinary);
    }
  }

  const FunctionTree& tree_;
  const OriginalFlow& original_;
  TreeCheckBudget& budget_;
  CarriedRecoveryIndex result_;
  std::vector<const OriginalCarriedSlot*> slots_;
  std::vector<std::uint8_t> states_, pending_, declarations_, guarded_locals_;
};
}  // namespace

CarriedRecoveryKind CarriedRecoveryIndex::Kind(ExprId expression) const {
  return expressions.empty() ? CarriedRecoveryKind::kOrdinary : expressions[expression.value];
}

SourceEffects CarriedRecoveryEffects(CarriedRecoveryKind kind) {
  using Effect = analysis::LanguageEffect;
  using Completion = analysis::ExceptionalCompletion;
  switch (kind) {
    case Kind::kStateRead: return CarriedSlotEffects(CarriedSlotAction::kReadBinding);
    case Kind::kStore: case Kind::kRestore: return CarriedSlotEffects(CarriedSlotAction::kWriteBinding);
    case Kind::kGuard: return {Effect::kGuard, Effect::kGuard, Completion::kMayThrow};
    case Kind::kTdz: return {Effect::kNone, Effect::kGuard, Completion::kAlwaysThrow};
    case Kind::kPendingRead: case Kind::kPayload: case Kind::kWrapper: case Kind::kSeed:
      return {};
    case Kind::kOrdinary: throw TreeStructureError::kOwnership;
  }
  std::terminate();
}

CarriedRecoveryIndex IndexCarriedRecovery(
    const FunctionTree& tree, const OriginalFlow& original, TreeCheckBudget& budget) {
  if (original.carried_slots.empty() && original.carried_accesses.empty() && original.carried_seeds.empty()) return {};
  Require(tree.identity.contract == SourceContract::kLanguageSourceV10);
  return Index(tree, original, budget).Run();
}
}  // namespace abcd::source

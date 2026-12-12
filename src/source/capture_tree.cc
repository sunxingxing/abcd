// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "capture_tree.h"
#include "abcd/analysis/environment_renewal.h"
#include "class_tree.h"
#include "class_inner_scope.h"
#include "function_context.h"
#include "tree_checks.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <utility>

namespace abcd::source {
namespace {
using Error = CaptureTreeError;
void Require(bool condition, Error error) { if (!condition) throw error; }
void Revision(CaptureTree function, analysis::IrRevision value, analysis::CfgRevision cfg) {
  Require(function.tree.value_revision == value && function.tree.cfg_revision == cfg &&
      function.flow.value_revision == value && function.flow.cfg_revision == cfg, Error::kRevision);
}
SymbolId CellSymbol(CaptureTree function, CellId cell) {
  Require(cell.value < function.flow.cells.size() && function.flow.cells[cell.value], Error::kCell);
  const auto symbol = *function.flow.cells[cell.value];
  Require(symbol.value < function.tree.symbols.size(), Error::kCell);
  return symbol;
}
template <class Step>
CaptureRange CaptureCreation(const CaptureCells& cells, CaptureTree parent,
                             FunctionOwnerId child, Step step) {
  std::uint64_t examined = 0;
  const auto expression = FunctionCreationExpression(parent, cells.creation, &examined);
  const auto* creation = expression ? CreationFunctionExpr(parent.tree, *expression, child, &examined) : nullptr;
  step(examined);
  Require(creation, Error::kCreation);
  const auto range = creation->captures;
  Require(range.first <= parent.tree.closure_captures.size() &&
      range.count <= parent.tree.closure_captures.size() - range.first &&
      range.count == cells.targets.size(), Error::kCoverage);
  return range;
}
}  // namespace

std::optional<ExprId> FunctionCreationExpression(CaptureTree parent,
    analysis::OpId operation, std::uint64_t* examined) {
  ++*examined;
  const auto& flow = parent.flow;
  const auto body = operation.value < flow.expressions.size() ? flow.expressions[operation.value] : std::nullopt;
  if (!flow.original || !flow.original->parameter_defaults) return body;
  const auto& source = *flow.original->parameter_defaults;
  const auto at = std::lower_bound(source.creation_entries.begin(), source.creation_entries.end(), operation,
      [&](std::size_t index, analysis::OpId wanted) {
        ++*examined;
        return index < source.entries.size() && source.entries[index].proof.Initializer() < wanted;
      });
  if (at == source.creation_entries.end()) return body;
  if (*at >= source.entries.size()) return std::nullopt;
  const auto& entry = source.entries[*at];
  if (entry.proof.Initializer() != operation) return body;
  const auto* function = std::get_if<CellParameterFunction>(&entry.proof.source);
  if (body || !function || !std::holds_alternative<OriginalParameterFunction>(entry.source) ||
      entry.proof.parameter >= parent.tree.parameters.size()) return std::nullopt;
  const auto& parameter = parent.tree.parameters[entry.proof.parameter];
  if (parameter.symbol != entry.parameter || parameter.initializer != entry.initializer || parameter.rest)
    return std::nullopt;
  return entry.initializer;
}

static std::span<const OriginalCellBinding> CellBindings(const TreeFlow& flow) {
  if (flow.original && flow.original->cells) return flow.original->cells->bindings;
  return flow.cell_bindings;
}
namespace {
bool IsCarriedSlot(std::span<const analysis::EnvironmentCarry> carries,
                   analysis::EnvironmentId family, analysis::LexicalSlot slot) {
  const auto key = std::pair{family, slot.value};
  const auto found = std::lower_bound(carries.begin(), carries.end(), key,
      [](const analysis::EnvironmentCarry& carry, const auto& wanted) {
        return std::pair{carry.family, carry.slot} < wanted;
      });
  return found != carries.end() && found->family == family && found->slot == slot.value;
}
const OriginalCarriedSlot* DeferredCarrier(CaptureTree parent, CellId cell) {
  if (!parent.flow.original || parent.flow.original->carried_slots.empty()) return nullptr;
  const auto& carried = parent.flow.original->carried_slots;
  const auto found = std::lower_bound(carried.begin(), carried.end(), cell,
      [](const OriginalCarriedSlot& row, CellId wanted) { return row.cell < wanted; });
  return found != carried.end() && found->cell == cell ? &*found : nullptr;
}

void VerifyDeferredCarrier(CaptureTree parent, const OriginalCarriedSlot& slot,
                           const DeferredCellInitialization& request,
                           std::uint64_t& work) {
  const auto& original = *parent.flow.original;
  const auto& owner = original.environment_renewal;
  Require(owner && owner->CarriedTopology() &&
      original.identity == parent.tree.identity && original.method == parent.tree.method &&
      original.value_revision == parent.tree.value_revision &&
      original.cfg_revision == parent.tree.cfg_revision && original.cells &&
      slot.cell == request.cell && slot.cell.value < original.cells->bindings.size(), Error::kCell);
  const auto& binding = original.cells->bindings[slot.cell.value];
  const auto* family = std::get_if<analysis::EnvironmentId>(&binding.storage.environment);
  const auto lookup = std::bit_width(owner->proof.carries.size());
  Require(lookup <= work, Error::kWorkLimit);
  work -= lookup;
  Require(family && IsCarriedSlot(owner->proof.carries, *family, binding.storage.slot), Error::kCell);
  const auto symbol = CellSymbol(parent, slot.cell);
  const auto& syntax = parent.tree.symbols[symbol.value];
  Require(binding.binding == symbol && binding.declaration == slot.declaration &&
      slot.declaration.value < parent.tree.statements.size() &&
      slot.loop.value < parent.tree.statements.size() &&
      slot.pending.value < parent.tree.symbols.size() && slot.pending != symbol &&
      syntax.kind == BindingKind::kLocal && syntax.declaration == DeclarationKind::kLet &&
      !syntax.temporary && syntax.scope == binding.scope, Error::kTarget);
  const auto* declaration =
      std::get_if<DeclarationStmt>(&parent.tree.statements[slot.declaration.value].statement);
  Require(declaration && declaration->initializer && declaration->symbol == symbol, Error::kTarget);

  // The native first-store declaration is replaced by a per-generation
  // carrier. Its original store must now write that very carrier binding.
  const auto store = request.store.value;
  Require(store < original.operations.size() && store < original.cells->references.size() &&
      store < parent.flow.carried_accesses.size(), Error::kTarget);
  const auto& access = parent.flow.carried_accesses[store];
  const auto& reference = original.cells->references[store];
  const auto& operation = original.operations[store];
  Require(access && access->cell == slot.cell && access->kind == CarriedAccessKind::kStore &&
      reference && reference->cell == slot.cell && reference->kind == CellAccessKind::kStore &&
      operation.life == analysis::ValueLife::kLive &&
      operation.write == OriginalWriteSite{reference->expression} &&
      reference->expression.value < parent.tree.expressions.size() &&
      reference->expression.value < original.definitions.size(), Error::kTarget);
  const auto* definition = original.definitions.Find(reference->expression);
  const auto* saved = definition ? std::get_if<OriginalSavedDefinition>(&definition->origin) : nullptr;
  const auto* assignment = std::get_if<AssignmentExpr>(
      &parent.tree.expressions[reference->expression.value].expression);
  const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
  const auto* placement = saved ? std::get_if<analysis::OpId>(&saved->placement) : nullptr;
  Require(placement && *placement == request.store && definition->binding == symbol &&
      target && target->symbol == symbol, Error::kTarget);
}

bool NativeDeferredDeclaration(CaptureTree parent, CellId cell) {
  if (cell.value >= CellBindings(parent.flow).size() || cell.value >= parent.flow.cells.size() ||
      !parent.flow.cells[cell.value]) return false;
  const auto& binding = CellBindings(parent.flow)[cell.value];
  if (!binding.activation || binding.activation->marker || !binding.declaration ||
      binding.binding != *parent.flow.cells[cell.value] ||
      binding.declaration->value >= parent.tree.statements.size() || binding.binding.value >= parent.tree.symbols.size()) return false;
  const auto& symbol = parent.tree.symbols[binding.binding.value];
  const auto* declaration = std::get_if<DeclarationStmt>(&parent.tree.statements[binding.declaration->value].statement);
  return declaration && declaration->initializer && declaration->symbol == binding.binding &&
      symbol.kind == BindingKind::kLocal && symbol.declaration == DeclarationKind::kLet &&
      !symbol.temporary && symbol.scope == binding.scope;
}
}  // namespace

bool HasDeferredDeclaration(CaptureTree parent, CellId cell) {
  return !DeferredCarrier(parent, cell) && NativeDeferredDeclaration(parent, cell);
}
std::variant<std::uint64_t, CaptureTreeError> VerifyDeferredCaptureTree(
    const CaptureCells& cells, CaptureTree parent, analysis::SemanticBudget budget, std::optional<std::size_t>* rejected) {
  if (rejected) rejected->reset();
  try {
    Require(parent.tree.identity == cells.identity && parent.tree.method == cells.parent, Error::kOwner);
    Revision(parent, cells.parent_revision, cells.parent_cfg);
    auto work = budget.work;
    for (std::size_t i = 0; i < cells.deferred.size(); ++i) {
      if (rejected) *rejected = i;
      Require(work != 0, Error::kWorkLimit); --work;
      const auto& entry = cells.deferred[i];
      if (parent.flow.original && !parent.flow.original->carried_slots.empty()) {
        const auto lookup = std::bit_width(parent.flow.original->carried_slots.size());
        Require(lookup <= work, Error::kWorkLimit);
        work -= lookup;
        if (const auto* carrier = DeferredCarrier(parent, entry.cell)) {
          VerifyDeferredCarrier(parent, *carrier, entry, work);
          continue;
        }
      }
      Require(NativeDeferredDeclaration(parent, entry.cell), Error::kCell);
      const auto& binding = CellBindings(parent.flow)[entry.cell.value];
      Require(entry.store.value < parent.flow.statements.size() &&
          parent.flow.statements[entry.store.value] == binding.declaration &&
          entry.store.value < parent.flow.expressions.size(), Error::kTarget);
      const auto& declaration = std::get<DeclarationStmt>(parent.tree.statements[binding.declaration->value].statement);
      Require(parent.flow.expressions[entry.store.value] == declaration.initializer, Error::kTarget);
      // TreeFlow independently checked this original store/declaration against
      // the creator IR. Operand/recovery evidence is attached by the enclosing
      // semantics pass; a construction-only flow need not own that later product.
      if (parent.flow.original && parent.flow.original->cells) {
        Require(entry.cell.value < parent.flow.original->cells->bindings.size(), Error::kCell);
        const auto& original = parent.flow.original->cells->bindings[entry.cell.value];
        Require(original.storage.environment == binding.storage.environment &&
            original.storage.slot.value == binding.storage.slot.value && original.binding == binding.binding &&
            original.scope == binding.scope && original.declaration == binding.declaration &&
            original.activation == binding.activation, Error::kTarget);
      }
    }
    if (rejected) rejected->reset();
    return budget.work - work;
  } catch (Error error) { return error; }
}

namespace {
bool HasGuardedSlot(CaptureTree parent, CellId cell, TreeCheckBudget& check) {
  const auto* original = parent.flow.original.get();
  if (!original) return false;
  check.Step(1 + std::bit_width(original->guarded_local_slots.size()));
  return std::ranges::binary_search(original->guarded_local_slots, cell);
}

const OriginalCells& CarriedCellBindings(CaptureTree function) {
  const auto& flow = function.flow.original;
  Require(flow && flow->identity == function.tree.identity &&
      flow->method == function.tree.method &&
      flow->value_revision == function.tree.value_revision &&
      flow->cfg_revision == function.tree.cfg_revision, Error::kRevision);
  Require(flow->cells.has_value(), Error::kCell);
  return *flow->cells;
}
Error CheckError(TreeStructureError error) {
  return error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
      error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kTarget;
}
}  // namespace

std::variant<CarriedCaptures, CaptureTreeError> ProjectCarriedCaptures(
    const CaptureCells& cells, CaptureTree parent, FunctionOwnerId child,
    analysis::SemanticBudget budget, const ClassCaptureAnchor* class_anchor) try {
  const auto& original = parent.flow.original;
  const auto* renewal = original ? original->environment_renewal.get() : nullptr;
  const auto carries = renewal ? std::span<const analysis::EnvironmentCarry>(renewal->proof.carries)
                               : std::span<const analysis::EnvironmentCarry>{};
  if (cells.targets.empty()) return CarriedCaptures{};

  TreeCheckBudget check(budget);
  for (const auto cell : cells.guarded_slots) Require(HasGuardedSlot(parent, cell, check), Error::kTarget);
  if (carries.empty() && parent.carried.empty() &&
      (!original || original->guarded_local_slots.empty()))
    return CarriedCaptures{{}, check.Bytes(), check.Work()};
  check.Step();
  const auto& tree = parent.tree;
  Require(tree.owner != child && tree.identity == cells.identity &&
      tree.method == cells.parent, Error::kOwner);
  Revision(parent, cells.parent_revision, cells.parent_cfg);
  const auto& bindings = CarriedCellBindings(parent).bindings;
  CarriedCaptures result;
  CaptureRange range{};
  for (std::size_t i = 0; i < cells.targets.size(); ++i) {
    check.Step();
    const auto& edge = cells.targets[i];
    Require(i == 0 || cells.targets[i - 1].child < edge.child, Error::kCoverage);
    const auto* target = std::get_if<ParentCell>(&edge.target);
    Require(target, Error::kOuterCapture);
    Require(target->cell.value < bindings.size(), Error::kCell);
    const auto& binding = bindings[target->cell.value];
    const auto symbol = CellSymbol(parent, target->cell);
    Require(binding.binding == symbol, Error::kTarget);
    const auto& syntax = tree.symbols[symbol.value];
    const CapturedSymbol immediate{tree.owner, symbol};

    check.Step(std::bit_width(parent.carried.size()));
    const auto inherited = std::lower_bound(parent.carried.begin(), parent.carried.end(),
        target->cell, [](const CarriedCapture& row, CellId cell) { return row.cell < cell; });
    const bool forwarded = inherited != parent.carried.end() && inherited->cell == target->cell;
    std::optional<CarriedCellOrigin> origin;
    if (const auto* family = std::get_if<analysis::EnvironmentId>(&binding.storage.environment)) {
      Require(!forwarded, Error::kTarget);
      // Raw verification orders the disjoint carry/reset projections by slot
      // within each family. Query each captured cell; never rescan a parent's
      // entire method or carry list per child.
      check.Step(std::bit_width(carries.size()));
      if (IsCarriedSlot(carries, *family, binding.storage.slot)) {
        Require(syntax.kind == BindingKind::kLocal && !syntax.temporary &&
            syntax.scope == binding.scope, Error::kTarget);
        origin = CarriedCellOrigin{immediate, target->cell, *family, binding.storage.slot};
      } else if (HasGuardedSlot(parent, target->cell, check)) {
        Require(syntax.kind == BindingKind::kLocal && !syntax.temporary &&
            syntax.scope == binding.scope && binding.activation && binding.activation->marker,
            Error::kTarget);
        origin = CarriedCellOrigin{immediate, target->cell, *family, binding.storage.slot,
            CaptureSlotLifetime::kAllocated};
      }
    } else if (forwarded) {
      Require(syntax.kind == BindingKind::kCapture && !syntax.temporary &&
          inherited->target.owner != tree.owner &&
          inherited->origin.binding.owner != tree.owner, Error::kTarget);
      origin = inherited->origin;
    }
    if (!origin) continue;

    // Forward only at the exact creation where the checked cell is captured.
    // Class roots have a separately checked creator port instead of a
    // FunctionExpr capture range. Ordinary aliases retain their usual checks.
    if (result.rows.empty()) {
      if (class_anchor) {
        const auto checked = VerifyClassCaptureAnchor(cells, parent, *class_anchor, check.Remaining());
        if (const auto* error = std::get_if<Error>(&checked)) return *error;
        check.Step(std::get<std::uint64_t>(checked));
      } else {
        range = CaptureCreation(cells, parent, child, [&](auto examined) { check.Step(examined); });
      }
      check.Admit(cells.targets.size(), sizeof(CarriedCapture));
      result.rows.reserve(cells.targets.size());
      check.Admit(result.rows.capacity() - cells.targets.size(), sizeof(CarriedCapture));
    }
    Require(class_anchor || tree.closure_captures[range.first + i] == symbol, Error::kTarget);
    result.rows.push_back({edge.child, immediate, *origin});
  }
  result.allocated_bytes = check.Bytes();
  result.work = check.Work();
  return result;
} catch (Error error) { return error;
} catch (TreeStructureError error) { return CheckError(error);
} catch (const std::bad_alloc&) { return Error::kResourceLimit;
} catch (const std::length_error&) { return Error::kResourceLimit; }

std::variant<TreeStorage, CaptureTreeError> VerifyCarriedCaptures(
    const CaptureCells& cells, CaptureTree parent, CaptureTree child,
    analysis::SemanticBudget budget, const ClassCaptureAnchor* class_anchor) try {
  const auto expected = ProjectCarriedCaptures(cells, parent, child.tree.owner, budget, class_anchor);
  if (const auto* error = std::get_if<Error>(&expected)) return *error;
  const auto& projected = std::get<CarriedCaptures>(expected);
  Require(child.carried.size() == projected.rows.size(), Error::kCoverage);
  if (projected.rows.empty()) return TreeStorage{projected.allocated_bytes, projected.work};

  TreeCheckBudget check(budget);
  check.Admit(projected.allocated_bytes, 1);
  check.Step(projected.work);
  Require(child.tree.identity == cells.identity && child.tree.method == cells.child, Error::kOwner);
  Revision(child, cells.child_revision, cells.child_cfg);
  const auto& bindings = CarriedCellBindings(child).bindings;
  Require(child.tree.captures.size() == cells.targets.size(), Error::kCoverage);
  std::size_t row = 0;
  for (std::size_t i = 0; i < cells.targets.size() && row < projected.rows.size(); ++i) {
    check.Step();
    const auto& expected_row = projected.rows[row];
    const auto cell = cells.targets[i].child;
    if (expected_row.cell != cell) continue;
    Require(expected_row == child.carried[row], Error::kTarget);
    if (expected_row.origin.lifetime == CaptureSlotLifetime::kAllocated) {
      check.Step(1 + std::bit_width(child.source_carried.size()));
      const auto source = std::ranges::lower_bound(child.source_carried, cell, {}, &CarriedCapture::cell);
      Require(source != child.source_carried.end() && *source == expected_row, Error::kTarget);
    }
    const auto symbol = CellSymbol(child, cell);
    const auto& alias = child.tree.captures[i];
    Require(cell.value < bindings.size() && bindings[cell.value].binding == symbol &&
        std::holds_alternative<analysis::CapturedDepth>(bindings[cell.value].storage.environment) &&
        child.tree.symbols[symbol.value].kind == BindingKind::kCapture &&
        alias.symbol == symbol && alias.target == expected_row.target, Error::kTarget);
    ++row;
  }
  Require(row == projected.rows.size(), Error::kCoverage);
  return TreeStorage{check.Bytes(), check.Work()};
} catch (Error error) { return error;
} catch (TreeStructureError error) { return CheckError(error); }

std::variant<std::uint64_t, CaptureTreeError> VerifyCaptureTree(
    const CaptureCells& cells, CaptureTree parent, CaptureTree child, analysis::SemanticBudget budget,
    const ClassCaptureAnchor* class_anchor) {
  try {
    auto work = budget.work;
    const auto step = [&](std::uint64_t count = 1) {
      Require(count <= work, Error::kWorkLimit); work -= count;
    };
    step();
    const auto& outer = parent.tree;
    const auto& inner = child.tree;
    Require(outer.owner != inner.owner && outer.identity == cells.identity && inner.identity == cells.identity &&
        outer.method == cells.parent && inner.method == cells.child, Error::kOwner);
    Revision(parent, cells.parent_revision, cells.parent_cfg);
    Revision(child, cells.child_revision, cells.child_cfg);
    CaptureRange range{};
    if (class_anchor) {
      Require(inner.callable == class_anchor->owner.Callable(), Error::kOwner);
      const auto checked = VerifyClassCaptureAnchor(cells, parent, *class_anchor, {budget.bytes, work});
      if (const auto* error = std::get_if<Error>(&checked)) throw *error;
      step(std::get<std::uint64_t>(checked));
      const auto deferred = VerifyDeferredCaptureTree(cells, parent, {budget.bytes, work});
      if (const auto* error = std::get_if<Error>(&deferred)) throw *error;
      step(std::get<std::uint64_t>(deferred));
    } else {
      range = CaptureCreation(cells, parent, inner.owner, step);
    }
    Require(inner.captures.size() == cells.targets.size(), Error::kCoverage);
    for (std::size_t i = 0; i < cells.targets.size(); ++i) {
      step();
      const auto& binding = cells.targets[i];
      const auto* target = std::get_if<ParentCell>(&binding.target);
      Require(target != nullptr, Error::kOuterCapture);
      const auto parent_symbol = CellSymbol(parent, target->cell);
      const auto child_symbol = CellSymbol(child, binding.child);
      const auto& alias = inner.captures[i];
      Require((class_anchor || outer.closure_captures[range.first + i] == parent_symbol) && alias.symbol == child_symbol &&
          alias.target == CapturedSymbol{outer.owner, parent_symbol}, Error::kTarget);
      const auto& source = outer.symbols[parent_symbol.value];
      const auto& destination = inner.symbols[child_symbol.value];
      if (destination.kind == BindingKind::kClassInner) {
        Require(inner.class_scope && inner.class_inner && child.flow.original &&
            child.flow.original->cells && binding.child.value < child.flow.original->cells->bindings.size(), Error::kCell);
        const auto& storage = child.flow.original->cells->bindings[binding.child.value].storage;
        const auto* depth = std::get_if<analysis::CapturedDepth>(&storage.environment);
        step(std::bit_width(inner.class_scope->Scope().requirements.size()) + 1);
        Require(depth && inner.class_scope->SelfStorage({*depth, storage.slot}), Error::kCell);
        const bool own_class = class_anchor && inner.class_scope->Creator() == outer.method &&
            inner.class_scope->Scope().binding.creation == class_anchor->creation;
        Require(own_class || inner.class_scope->Inherits(outer, source), Error::kCell);
        // The alias above accounts for ORIGINAL environment transport. The
        // certified inner symbol is a native class binding, not this cache.
        continue;
      }
      Require((source.kind == BindingKind::kLocal || source.kind == BindingKind::kCapture) &&
          destination.kind == BindingKind::kCapture, Error::kCell);
      Require(source.name.value < outer.names.size() && destination.name.value < inner.names.size(), Error::kName);
      const auto& source_name = outer.names[source.name.value];
      const auto& destination_name = inner.names[destination.name.value];
      Require(source_name.size() == destination_name.size(), Error::kName);
      step(source_name.size());
      Require(source_name == destination_name, Error::kName);
    }
    return budget.work - work;
  } catch (Error error) { return error; }
}
static std::variant<std::uint64_t, CaptureTreeError> CheckClassSyntax(
    const CaptureCells& cells, ClassCaptureDestination parent, const FunctionContext& owner,
    analysis::SemanticBudget budget) {
  try {
    auto work = budget.work;
    const auto step = [&](std::uint64_t count = 1) { Require(count <= work, Error::kWorkLimit); work -= count; };
    step();
    Require((owner.ClassContext() || owner.InitializerSite()) && owner.Identity() == cells.identity && owner.Target() == cells.child &&
        parent.tree.identity == cells.identity && parent.tree.method == cells.parent, Error::kOwner);
    Require(parent.tree.value_revision == cells.parent_revision && parent.tree.cfg_revision == cells.parent_cfg, Error::kRevision);
    const auto expression = parent.expression;
    Require(expression.value < parent.tree.expressions.size(), Error::kCreation);
    const auto* syntax = std::get_if<ClassExpr>(&parent.tree.expressions[expression.value].expression);
    Require(syntax && syntax->definition, Error::kCreation);
    const auto& layout = *syntax->definition;
    const auto creation = layout.operation;
    Require(layout.identity == cells.identity && layout.creation.creator == cells.parent, Error::kOwner);
    if (const auto& initializer = owner.InitializerSite()) {
      const auto* site = owner.CreationSite();
      Require(site && site->creator == cells.parent && initializer->creation == creation &&
          initializer->method == cells.creation && cells.input.pc == site->pc &&
          cells.input.target == owner.Position(), Error::kCreation);
      if (initializer->kind == ClassInitializerKind::kStatic)
        Require(layout.initializer_site && layout.initializer_site->method == initializer->method,
            Error::kCreation);
    } else if (const auto* constructor = owner.ConstructorSite()) {
      Require(!owner.ClassContext()->Occurrence() && cells.creation == creation &&
          cells.input.pc == constructor->pc && cells.input.target == owner.Position() &&
          layout.creation.target == constructor->target && layout.creation.creator == constructor->creator &&
          layout.creation.pc == constructor->pc && layout.creation.creation == constructor->creation, Error::kCreation);
    } else if (const auto* member = owner.ClassSite()) {
      const auto occurrence = owner.ClassContext()->Occurrence();
      Require(occurrence && member->property < layout.member_sites.size() &&
                  layout.member_sites[member->property] == *occurrence &&
                  cells.creation == creation &&
                  cells.input.pc == layout.creation.pc &&
                  cells.input.target == owner.Position() &&
                  layout.creation.creator == member->creator &&
                  layout.creation.original_pc.value_or(layout.creation.pc) ==
                      member->pc &&
                  layout.creation.creation == member->creation,
              Error::kCreation);
    } else {
      const auto* defined = owner.ClassContext()->DefinedMember();
      const auto* live = defined ? std::get_if<LiveClassMember>(&defined->definition) : nullptr;
      Require(live && !owner.ClassContext()->Occurrence() && defined->function.creator == cells.parent &&
          cells.input.pc == defined->function.pc && cells.input.target == owner.Position(), Error::kCreation);
      step(std::bit_width(layout.definitions.size()) + 1);
      const auto found = std::lower_bound(layout.definitions.begin(), layout.definitions.end(), live->operation,
          [](const auto& definition, auto wanted) { return definition.site.definition < wanted; });
      Require(found != layout.definitions.end() && found->site.definition == live->operation &&
          found->site.creation == creation && found->site.Method(defined->kind) == cells.creation &&
          defined->placement == (found->site.prototype ? abc::ClassPlacement::kPrototype : abc::ClassPlacement::kStatic), Error::kCreation);
    }
    return budget.work - work;
  } catch (Error error) { return error; }
}
std::variant<std::uint64_t, CaptureTreeError> VerifyClassCaptureAnchor(
    const CaptureCells& cells, CaptureTree parent, const ClassCaptureAnchor& anchor,
    analysis::SemanticBudget budget) {
  try {
    Revision(parent, cells.parent_revision, cells.parent_cfg);
    Require(anchor.creation.value < parent.flow.expressions.size() && parent.flow.expressions[anchor.creation.value], Error::kCreation);
    const auto expression = *parent.flow.expressions[anchor.creation.value];
    Require(expression.value < parent.tree.expressions.size(), Error::kCreation);
    const auto* syntax = std::get_if<ClassExpr>(&parent.tree.expressions[expression.value].expression);
    Require(syntax && syntax->definition && syntax->definition->operation == anchor.creation, Error::kCreation);
    return CheckClassSyntax(cells, {parent.tree, expression}, anchor.owner, budget);
  } catch (Error error) { return error; }
}
std::variant<std::uint64_t, CaptureTreeError> VerifyClassCaptureDestination(
    const CaptureCells& cells, const FunctionTree& child, ClassCaptureDestination parent,
    const FunctionContext& owner, analysis::SemanticBudget budget) {
  try {
    const auto anchor = CheckClassSyntax(cells, parent, owner, budget);
    if (const auto* error = std::get_if<Error>(&anchor)) return *error;
    auto work = budget.work - std::get<std::uint64_t>(anchor);
    const auto step = [&](std::uint64_t count = 1) { Require(count <= work, Error::kWorkLimit); work -= count; };
    Require(child.identity == cells.identity && child.method == cells.child && child.owner != parent.tree.owner &&
        child.callable == owner.Callable(), Error::kOwner);
    Require(child.value_revision == cells.child_revision && child.cfg_revision == cells.child_cfg, Error::kRevision);
    Require(child.captures.size() == cells.targets.size(), Error::kCoverage);
    for (const auto& alias : child.captures) {
      step();
      Require(alias.target.owner == parent.tree.owner && alias.target.symbol.value < parent.tree.symbols.size() &&
          alias.symbol.value < child.symbols.size(), Error::kTarget);
      const auto& source = parent.tree.symbols[alias.target.symbol.value];
      const auto& target = child.symbols[alias.symbol.value];
      if (target.kind == BindingKind::kClassInner) {
        Require(child.class_scope && child.class_inner, Error::kCell);
        const auto& layout = *std::get<ClassExpr>(parent.tree.expressions[parent.expression.value].expression).definition;
        const bool own = layout.class_self && layout.class_self->certificate &&
            child.class_scope->Creator() == parent.tree.method &&
            child.class_scope->SameClass(*layout.class_self->certificate);
        Require(own || (child.class_scope->Inherits(parent.tree, source) &&
            source.name.value < parent.tree.names.size()), Error::kCell);
        const auto& spelling = own ? layout.name : parent.tree.names[source.name.value];
        Require(target.name.value < child.names.size(), Error::kName);
        step(spelling.size());
        Require(child.names[target.name.value] == spelling, Error::kName);
        continue;
      }
      Require((source.kind == BindingKind::kLocal || source.kind == BindingKind::kCapture) &&
          target.kind == BindingKind::kCapture, Error::kCell);
      Require(source.name.value < parent.tree.names.size() && target.name.value < child.names.size(), Error::kName);
      const auto& name = parent.tree.names[source.name.value];
      step(name.size()); Require(name == child.names[target.name.value], Error::kName);
    }
    return budget.work - work;
  } catch (Error error) { return error; }
}
}  // namespace abcd::source

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_identifier.h"
#include <algorithm>
#include <map>
#include <new>
#include <stdexcept>
#include <tuple>

#include "abcd/source/scalar_expression.h"
#include "class_self_resource.h"
#include "class_tree.h"
#include "creator_classes.h"
#include "family_file.h"
#include "receiver_cell.h"
#include "tree_checks.h"
#include "tree_constants.h"
namespace abcd::source {
namespace {
using namespace analysis;
using Error = ClassSelfInitializationError;
class DraftCheck {
 public:
  explicit DraftCheck(const ClassSelfInitializationInput& input) {
    failure.creator = input.creator.Method();
    failure.creation = input.call.creation;
    failure.location = OperationLocation(input.creator.Graph(),
                                         input.call.call, failure.creator);
  }
  void Require(bool ok, Error error) const {
    if (!ok) {
      auto f = failure;
      f.kind = error;
      throw f;
    }
  }
  template <class T, class... E>
  T Take(std::variant<T, E...> result, Error error) {
    if (std::get_if<T>(&result)) return std::get<T>(std::move(result));
    Require(false, ClassSelfResource(result).value_or(error));
    throw failure;
  }
  ClassSelfInitializationFailure failure{Error::kCorrespondence};
};
auto Key(const ClassSelfRequirement& r) {
  return std::tuple{r.owner.family, r.owner.member, r.incoming.depth.value,
                    r.incoming.slot.value};
}
const CreatorClasses* InitializerClasses(const ClassSelfInitializationInput& input) {
  if (!input.nested_creators.empty() && input.nested_creators.front().Key() == std::pair{0U, 0U})
    return &input.nested_creators.front().Plan();
  return nullptr;
}
}  // namespace
std::variant<std::monostate, ClassSelfInitializationFailure>
VerifyClassSelfClassDraft(const ClassSelfInitializationInput& input,
                          const ClassSelfInitialization& raw,
                          const ClassSelfScope& scope, const ClassTree& layout,
                          const EvaluationPlan& evaluation,
                          const ClassInitializerTreeDraft& draft,
                          std::span<const ClassSelfOuterBinding> outer_bindings,
                          std::optional<FunctionOwnerId> syntax_owner) {
  DraftCheck check(input);
  try {
    check.Take<std::monostate>(
        VerifyClassSelfScope(input, raw, scope),
        Error::kCorrespondence);
    check.Require(
        !input.families.empty() && !input.families[0].family.members.empty(),
        Error::kOccurrence);
    const auto& function = input.families[0].family.members[0].function;
    const auto& graph = function.Graph();
    const auto& tree = draft.tree;
    check.failure.initializer = function.Method();
    check.Require(tree.identity == input.creator.Identity() &&
                  tree.method == function.Method() &&
                  tree.owner == syntax_owner.value_or(
                                    input.families[0].family.Owner({0})) &&
                  tree.value_revision == graph.revision &&
                  tree.cfg_revision == graph.cfg_revision && tree.class_inner &&
                  tree.class_inner->binding == ClassNameBinding{scope.binding} &&
                  tree.class_inner->name.value < tree.names.size() &&
                  tree.names[tree.class_inner->name.value] == layout.name,
              Error::kName);
    check.Require(layout.class_self &&
                  layout.class_self->binding == scope.binding &&
                  layout.class_self->ports == scope.ports &&
                  layout.class_self->cleanup == scope.cleanup &&
                  layout.class_self->exception == scope.initializer_exception &&
                  layout.initializer_site == raw.call,
              Error::kCatchState);
    std::uint64_t owner_end = input.families[0].family.first_owner.value;
    for (const auto& occurrence : input.families) {
      check.Require(occurrence.family.first_owner.value == owner_end,
                Error::kScope);
      owner_end += occurrence.family.members.size();
      check.Require(owner_end <= std::uint64_t(UINT32_MAX) + 1,
                Error::kResourceLimit);
    }
    check.Require(layout.class_self->first_owner ==
                      input.families[0].family.first_owner &&
                  layout.class_self->owner_end == owner_end,
              Error::kScope);
    // A discovered layout may enter this draft only at its certified creation.
    // Verify the map in both directions so no nested class or heritage operand
    // can be lost before the actual member families become available.
    const auto* classes = InitializerClasses(input);
    if (classes) {
      check.Require(draft.expressions.size() == graph.ops.size(), Error::kCorrespondence);
      for (const auto& task : classes->tasks) {
        check.failure.location = OperationLocation(graph, task.operation, function.Method());
        check.Require(task.operation.value < draft.expressions.size() && draft.expressions[task.operation.value],
            Error::kOccurrence);
        const auto expression = *draft.expressions[task.operation.value];
        check.Require(expression.value < tree.expressions.size(), Error::kCorrespondence);
        const auto* created = std::get_if<ClassExpr>(&tree.expressions[expression.value].expression);
        check.Require(created && created->definition == task.tree &&
            created->heritage.has_value() == (task.tree->callable == CallableKind::kDerivedConstructor),
            Error::kCorrespondence);
      }
    }
    const auto* phase = function.Phase();
    const auto iteration = phase ? phase->Phases().ForOfInput() : std::nullopt;
    const auto* for_of = iteration ? &*iteration : nullptr;
    // The binding builder verifies the evaluation plan for this flow before
    // producing its layout. The initializer compares the incoming cells below.
    const auto parameters = input.families[0].context.Frame().parameters;
    const auto bindings = check.Take<BindingPlan>(
        phase ? BuildPhasedBindingPlan(graph, evaluation, parameters,
                                        ParameterForm::kFrameFormals, nullptr, for_of)
              : BuildBindingPlan(graph, evaluation, parameters),
        Error::kCorrespondence);
    check.Require(bindings.cells == draft.bindings.cells &&
                  tree.symbols.size() >= bindings.symbols.size(),
              Error::kCorrespondence);
    std::size_t outer = 0;
    const auto cells = evaluation.cells ? std::span<const Cell>{evaluation.cells->cells.cells}
                                        : std::span<const Cell>{};
    for (std::size_t i = 0; i < cells.size(); ++i) {
      const auto* incoming =
          std::get_if<IncomingCell>(&cells[i].storage);
      if (!incoming) continue;
      const auto key =
          std::tuple{0U, 0U, incoming->depth.value, incoming->slot.value};
      const auto found =
          std::lower_bound(scope.requirements.begin(), scope.requirements.end(),
                           key, [&](const auto& r, auto k) {
                             return Key(r) < k;
                           });
      check.Require(found != scope.requirements.end() && Key(*found) == key &&
                    i < bindings.cells.size(),
                Error::kScope);
      const auto symbol = bindings.cells[i];
      check.Require(symbol.value < tree.symbols.size(), Error::kScope);
      const auto& binding = tree.symbols[symbol.value];
      if (found->kind == ClassSelfRequirementKind::kClassInner) {
        check.Require(binding.kind == BindingKind::kClassInner &&
                      binding.scope == tree.class_inner->scope &&
                      binding.name == tree.class_inner->name &&
                      binding.declaration == DeclarationKind::kConst,
                  Error::kScope);
      } else {
        if (outer_bindings.empty()) {
          check.Require(outer < tree.capture_requirements.size(), Error::kScope);
          const auto& actual = tree.capture_requirements[outer++];
          check.Require(actual.symbol == symbol &&
                        actual.storage.depth == incoming->depth &&
                        actual.storage.slot.value == incoming->slot.value &&
                        actual.domain == found->domain &&
                        binding.kind == BindingKind::kCaptureRequirement,
                    Error::kStorage);
        } else {
          check.Require(tree.capture_requirements.empty() &&
                        outer < outer_bindings.size() &&
                        outer < tree.captures.size(),
                    Error::kScope);
          const auto& expected = outer_bindings[outer];
          const auto& actual = tree.captures[outer++];
          check.Require(expected.storage.depth == incoming->depth &&
                        expected.storage.slot.value == incoming->slot.value &&
                        expected.domain == found->domain &&
                        actual.symbol == symbol &&
                        actual.target == expected.target &&
                        binding.kind == BindingKind::kCapture,
                    Error::kStorage);
        }
      }
    }
    check.Require(outer_bindings.empty() ? outer == tree.capture_requirements.size()
                                     : outer == outer_bindings.size() &&
                                           outer == tree.captures.size(),
              Error::kScope);
    check.Take<TreeStructure>(
        VerifyClassInitializerStructure(tree), Error::kName);
    // Summarize the original-site DAG once, never walk a subtree per read.
    struct ReadOrigin {
      std::optional<std::size_t> read;
      bool mixed = false;
    };
    std::vector<ReadOrigin> sites, origins;
    sites.resize(graph.input.sites.size());
    origins.resize(tree.origins.size());
    std::vector<std::uint32_t> seen;
    seen.resize(scope.references.size());
    for (std::size_t r = 0; r < scope.references.size(); ++r) {
      const auto& ref = scope.references[r];
      if (ref.owner.family || ref.owner.member) continue;
      for (const auto op : {ref.read, ref.guard}) {
        check.Require(op.value < graph.ops.size(), Error::kGuard);
        const auto at =
            graph.origins[graph.ops[op.value].origin.value].site.value;
        check.Require(at < sites.size() && (!sites[at].read || sites[at].read == r),
                  Error::kGuard);
        sites[at].read = r;
      }
    }
    for (std::size_t i = 0; i < tree.origins.size(); ++i) {
      const auto& origin = tree.origins[i];
      if (const auto* at = std::get_if<OriginalSite>(&origin)) {
        check.Require(at->site.value < sites.size(), Error::kCorrespondence);
        origins[i] = sites[at->site.value];
      } else if (const auto* combined = std::get_if<CombinedOrigin>(&origin)) {
        check.Require(combined->first_part <= tree.origin_parts.size() &&
                      combined->part_count <=
                          tree.origin_parts.size() - combined->first_part,
                  Error::kCorrespondence);
        for (std::uint32_t p = 0; p < combined->part_count; ++p) {
          const auto part = tree.origin_parts[combined->first_part + p];
          check.Require(part.value < i, Error::kCorrespondence);
          const auto source = origins[part.value];
          origins[i].mixed |= source.mixed;
          if (source.read) {
            if (origins[i].read && origins[i].read != source.read)
              origins[i].mixed = true;
            else
              origins[i].read = source.read;
          }
        }
      }
    }
    std::size_t class_count = 0;
    for (const auto& expression : tree.expressions) {
      class_count += std::holds_alternative<ClassExpr>(expression.expression);
      const auto* symbol = std::get_if<SymbolExpr>(&expression.expression);
      if (!symbol ||
          tree.symbols[symbol->symbol.value].kind != BindingKind::kClassInner)
        continue;
      check.Require(expression.origin.value < origins.size(),
                Error::kCorrespondence);
      const auto source = origins[expression.origin.value];
      check.Require(source.read && !source.mixed && evaluation.cells, Error::kGuard);
      const auto& ref = scope.references[*source.read];
      const auto cell = evaluation.cells->cells.operations[ref.read.value];
      check.Require(cell && symbol->symbol == bindings.cells[cell->value] &&
                    ++seen[*source.read] == 1,
                Error::kGuard);
    }
    check.Require(class_count == (classes ? classes->tasks.size() : 0), Error::kOccurrence);
    for (std::size_t r = 0; r < scope.references.size(); ++r) {
      const auto& ref = scope.references[r];
      if (ref.owner.family || ref.owner.member) continue;
      check.failure.location =
          OperationLocation(graph, ref.guard, function.Method());
      check.failure.read = ref.read;
      check.failure.guard = ref.guard;
      check.Require(seen[r] == 1, Error::kGuard);
    }
    return std::monostate{};
  } catch (const ClassSelfInitializationFailure& f) {
    return f;
  } catch (const std::bad_alloc&) {
    check.failure.kind = Error::kResourceLimit;
    return check.failure;
  } catch (const std::length_error&) {
    check.failure.kind = Error::kResourceLimit;
    return check.failure;
  }
}
std::variant<ClassSelfClassDraft, ClassSelfInitializationFailure>
BuildClassSelfClassDraft(const ClassSelfInitializationInput& input,
                         const ClassSelfInitialization& raw,
                         const ClassSelfScope& scope, ClassTree& layout,
                         FileFunction* creator,
                         const RecordModuleContext* modules) {
  DraftCheck check(input);
  try {
    check.Require(creator == input.creator.Normal() &&
                  layout.operation == raw.call.creation &&
                  layout.identity == input.creator.Identity() &&
                  ClassBindingIdentifier(layout.name),
              Error::kOccurrence);
    check.Take<std::monostate>(
        VerifyClassSelfScope(input, raw, scope),
        Error::kCorrespondence);
    std::vector<CellDemand> demands;
    demands.reserve(scope.requirements.size());
    for (const auto& requirement : scope.requirements) {
      // Operation IDs refer to the graph that creates the family. A nested
      // root's requirements are already planned in its immediate creator.
      if (requirement.owner.member || input.families[requirement.owner.family].parent) continue;
      demands.push_back(
          {requirement.creation,
           {requirement.incoming.depth, requirement.incoming.slot},
           requirement.domain,
           {}});
    }
    if (creator) {
      auto cells = check.Take<CellPlan>(
          BuildDemandedCellPlan(creator->values.graph,
                                *creator->values.environments, demands),
          Error::kStorage);
      creator->values.cells.emplace(std::move(cells));
    }
    auto order = check.Take<ClassSelfOrder>(
        ClassSelfOrder::BindInitialization(input, raw, scope),
        Error::kOrder);
    const auto& family = input.families[0].family;
    const auto& function = family.members[0].function;
    const auto* phase = function.Phase();
    const auto& graph = function.Graph();
    check.failure.initializer = function.Method();
    ClassTreeInitialization initialization{{},
                                           scope.binding,
                                           {},
                                           {},
                                           scope.initializer_exception,
                                           family.first_owner,
                                           0};
    initialization.ports.reserve(scope.ports.size());
    for (const auto& port : scope.ports) {
      initialization.ports.push_back(port);
    }
    initialization.cleanup.reserve(scope.cleanup.size());
    for (const auto& cleanup : scope.cleanup) {
      initialization.cleanup.push_back(cleanup);
    }
    std::uint64_t next = family.first_owner.value;
    for (const auto& occurrence : input.families) {
      check.Require(occurrence.family.first_owner.value == next, Error::kScope);
      next += occurrence.family.members.size();
      check.Require(next <= std::uint64_t(UINT32_MAX) + 1, Error::kResourceLimit);
    }
    initialization.owner_end = next;
    layout.class_self.emplace(std::move(initialization));
    layout.initializer_site = raw.call;
    auto syntax = check.Take<ResolvedSyntax>(
        ResolveFunctionSyntax(input.file, input.header, input.index,
                              input.families[0].context, function.Body(),
                              graph, family.Owner({0})),
        Error::kName);
    if (const auto* classes = InitializerClasses(input)) {
      for (const auto& task : classes->tasks) {
        check.failure.location = OperationLocation(graph, task.operation, function.Method());
        check.Require(task.operation.value < syntax.operations.size(), Error::kOccurrence);
        syntax.operations[task.operation.value] = task.tree;
      }
    }
    std::optional<ModuleAliases> normal_aliases;
    const auto* aliases = phase ? phase->Phases().Modules() : nullptr;
    if (!phase && modules) {
      const auto& body = function.Normal();
      normal_aliases.emplace(check.Take<ModuleAliases>(
          BindModuleAliases(
              input.file, input.header, input.index, body.input, body.values,
              *modules, {},
              NameId{static_cast<std::uint32_t>(syntax.syntax.names.size())}),
          Error::kScope));
      aliases = &*normal_aliases;
    }
    if (aliases) {
      check.Require(syntax.syntax.names.size() <= UINT32_MAX &&
                    aliases->first_name.value <= syntax.syntax.names.size() &&
                    aliases->names.size() <= UINT32_MAX - syntax.syntax.names.size(),
                Error::kResourceLimit);
      const auto name_offset = static_cast<std::uint32_t>(syntax.syntax.names.size()) - aliases->first_name.value;
      syntax.syntax.modules.reserve(aliases->aliases.size());
      for (auto alias : aliases->aliases) {
        alias.name.value += name_offset;
        syntax.syntax.modules.push_back(alias);
      }
      for (const auto& write : aliases->writes) {
        check.Require(write.operation.value < syntax.operations.size() && !write.binding.initialize, Error::kScope);
        syntax.operations[write.operation.value] = write.binding;
      }
      const auto count = syntax.syntax.names.size() + aliases->names.size();
      syntax.syntax.names.reserve(count);
      for (const auto& name : aliases->names) {
        syntax.syntax.names.push_back(name);
      }
    }
    // The record has not assigned its private module symbols yet. Give each
    // checked slot a draft-local identity disjoint from the ordinary aliases.
    // Enclosure must link it to a verified store before publishing the tree.
    std::vector<GuardedRead> guarded;
    if (phase && family.sendable_slots && family.sendable_slots->class_storage) {
      const auto& slots = *family.sendable_slots;
      std::vector<OpId> guards;
      for (const auto& pair : phase->GuardedReads().reads) {
        const auto* load = std::get_if<SendableLoad>(&graph.ops[pair.read.value].operation);
        if (!load || InitializerReceiverLoad(&input.families[0].context, graph.ops[pair.read.value])) continue;
        check.Require(!load->address.depth.value && load->address.slot.value < slots.count &&
                      slots.record == phase->Record() && slots.identity == function.Identity(), Error::kScope);
        guarded.push_back(pair);
        guards.push_back(pair.guard);
      }
      if (!guards.empty()) {
        std::sort(guards.begin(), guards.end());
        check.Take<NamedTdzConstantsResolved>(ResolveNamedTdzConstants(input.file, input.header, input.index,
            function.Method(), graph, guards, syntax.operations, syntax.syntax.texts), Error::kGuard);
        std::uint64_t base = 0;
        for (const auto& alias : syntax.syntax.modules)
          base = std::max(base, std::uint64_t(alias.target.symbol.value) + 1);
        std::map<std::uint32_t, ModuleSyntax> pending;
        for (const auto& pair : guarded) {
          const auto slot = std::get<SendableLoad>(graph.ops[pair.read.value].operation).address.slot;
          const auto* name = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&syntax.operations[pair.guard.value]);
          check.Require(name && *name && (*name)->spelling, Error::kGuard);
          check.Require(base + slot.value <= UINT32_MAX && syntax.syntax.names.size() < UINT32_MAX, Error::kResourceLimit);
          const ModuleSymbol target{aliases ? aliases->owner : ModuleOwnerId{}, {static_cast<std::uint32_t>(base + slot.value)}};
          const NameId id{static_cast<std::uint32_t>(syntax.syntax.names.size())};
          auto [it, inserted] = pending.emplace(slot.value, ModuleSyntax{target, id, ModuleAccess::kReadOnly, NameEvidence::kMetadata});
          if (inserted) syntax.syntax.names.push_back(*(*name)->spelling);
          else check.Require(syntax.syntax.names[it->second.name.value] == *(*name)->spelling, Error::kGuard);
          syntax.operations[pair.read.value] = SendableModuleReadConstant{slot, target, phase->ModuleDomain()};
        }
        for (const auto& entry : pending) syntax.syntax.modules.push_back(entry.second);
      }
    }
    const NameId class_name{
        static_cast<std::uint32_t>(syntax.syntax.names.size())};
    syntax.syntax.names.reserve(syntax.syntax.names.size() + 1);
    syntax.syntax.names.push_back(layout.name);
    std::optional<ControlPlan> normal_control;
    if (!phase) {
      normal_control.emplace(check.Take<ControlPlan>(BuildControlPlan(graph), Error::kCorrespondence));
    }
    const auto& control = phase ? phase->Phases().TreeInput(phase->Body()).control.skeleton : *normal_control;
    const auto* storage = function.Cells();
    std::optional<ClassPrototypeReads> prototypes;
    if (!phase && InitializerClasses(input)) {
      prototypes.emplace(check.Take<ClassPrototypeReads>(
          FindClassPrototypeReads(graph), Error::kCorrespondence));
      std::erase_if(prototypes->reads, [&](const auto& read) {
        return !HasClassPrototypeKey(read, syntax.View(), syntax.syntax.names, syntax.syntax.texts);
      });
    }
    const auto module_evaluations = aliases ? std::span<const ModuleEvaluation>(aliases->evaluations)
                                            : std::span<const ModuleEvaluation>{};
    const auto cell_demands = storage ? std::span<const CellDemand>(storage->demands) : std::span<const CellDemand>{};
    const auto arrays = ArraySourceInput{function.Identity().contract, syntax.View(), syntax.syntax.names};
    const auto iteration = phase ? phase->Phases().ForOfInput() : std::nullopt;
    const ClassCreator phase_creator = phase ? ClassCreator{*phase} : ClassCreator{};
    auto evaluation = check.Take<EvaluationPlan>(
        phase ? BuildPhasedEvaluationPlan(graph, IncomingCells::kConditional,
            family.members[0].children, module_evaluations, cell_demands,
            phase_creator.Initializers(), phase->Locals().writes, arrays, guarded,
            iteration ? &*iteration : nullptr, phase->SelfOrder(), phase->Phases().Classes().definitions,
            {}, {}, {}, phase->Phases().ExceptionControlPlan(),
            EvaluationPlan::CellCoverage::kAccesses, ReceiverUses::kMemberReference,
            &phase->Phases().ExceptionLayout(), phase->Phases().SendableEnvironments(),
            ClassStorageSource::kExplicit, nullptr, {}, {},
            EvaluationClassInput{phase_creator.InitializerFacts()})
        : BuildEvaluationPlan(
            graph, IncomingCells::kConditional, family.members[0].children, module_evaluations, cell_demands,
            // Keep the same checked nested calls as normal family evaluation.
            function.Normal().values.initializers.calls, ClosureWrites::kLanguage,
            function.Normal().values.definitions.sites, {},
            storage ? std::span<const IncomingCell>(storage->entry_demands)
                    : std::span<const IncomingCell>{},
            nullptr, prototypes ? std::span<const ClassPrototypeRead>(prototypes->reads)
                                : std::span<const ClassPrototypeRead>{},
            arrays, nullptr, {}, {}, {}, EvaluationPlan::CellCoverage::kAccesses,
            ReceiverUses::kMemberReference,
            {&function.Normal().values.initializers, function.Normal().private_installations}),
        Error::kCorrespondence);
    const ClassInitializerTreeInput source{input, raw, scope, 0, 0, class_name};
    auto constants = syntax.View();
    constants.destination = family.destination;
    auto tree = check.Take<ClassInitializerTreeDraft>(
        BuildClassInitializerTreeDraft(graph, control, evaluation,
                                       std::move(syntax.syntax), constants,
                                       source),
        Error::kScope);
    check.Take<std::monostate>(
        VerifyClassSelfClassDraft(input, raw, scope, layout, evaluation, tree),
        Error::kCorrespondence);
    return ClassSelfClassDraft{std::move(tree), std::move(order),
                               std::move(evaluation)};
  } catch (const ClassSelfInitializationFailure& f) {
    return f;
  } catch (const std::bad_alloc&) {
    check.failure.kind = Error::kResourceLimit;
    return check.failure;
  } catch (const std::length_error&) {
    check.failure.kind = Error::kResourceLimit;
    return check.failure;
  }
}
}  // namespace abcd::source

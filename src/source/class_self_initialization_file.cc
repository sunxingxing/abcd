// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_self_initialization_file.h"

#include <algorithm>
#include <new>
#include <stdexcept>

#include "class_family_inputs.h"
#include "class_self_deferred.h"
#include "class_self_resource.h"
#include "class_self_scope.h"
#include "class_tree.h"
#include "creator_classes.h"
#include "method_timing.h"
#include "phased_function_file.h"
namespace abcd::source {
static ClassSelfInitializationDiagnostic PrepareClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, ClassCreator parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules,
    FileFunction* normal, FilePhasedFunction* phased) {
  const auto initial = budget;
  using Error = ClassSelfInitializationError;
  ClassSelfInitializationDiagnostic result;
  result.creator = parent.Method();
  result.creation = call.creation;
  ClassSelfInitializationFailure failure{Error::kOccurrence};
  failure.creator = result.creator;
  failure.creation = call.creation;
  failure.location =
      OperationLocation(parent.Graph(), call.call, result.creator);
  const auto require = [&](bool ok, Error error) {
    if (!ok) {
      failure.kind = error;
      throw failure;
    }
  };
  const auto admit = [&](std::size_t n, std::size_t width = 1) {
    require(width && n <= budget.bytes / width, Error::kResourceLimit);
    budget.bytes -= n * width;
  };
  const auto step = [&](std::uint64_t n) {
    require(n <= budget.work, Error::kWorkLimit);
    budget.work -= n;
  };
  try {
    admit(sizeof(result) + sizeof(failure));
    // After the Closed route refuses, rebuild storage and effect evidence
    // from all actual occurrences. Only a fresh scope seal can reach recovery.
    auto loaded = ResolveClassInitializerContext(
        file, header, index, lookup, roles, functions, parent, call, budget);
    const auto* initializer = std::get_if<FunctionContext>(&loaded);
    require(initializer,
            ClassSelfResource(loaded).value_or(Error::kOccurrence));
    admit(initializer->AllocatedBytes());
    step(initializer->Work());
    result.initializer = initializer->Target();
    failure.initializer = result.initializer;
    const auto& graph = parent.Graph();
    const auto site =
        graph.origins[graph.ops[call.method.value].origin.value].site;
    std::optional<ParentModuleInput> input_modules;
    if (parent.Normal())
      input_modules.emplace(ParentModuleInput{parent.Normal()->input, {site.value}});
    auto read = ReadFunctionFamily(
        file, header, index, lookup, roles, functions, initializer->Position(),
        parent.Identity(), budget, modules.context, initializer, modules.owner,
        FamilyClassMode::kRetainDescendants, input_modules ? &*input_modules : nullptr, {},
        parent.Phase() ? parent : ClassCreator{nullptr}, &classes,
        nullptr, ClassRootBinding::kRequirements, modules.destination, modules.iterator_surface,
        modules.lexical_bindings, modules.sendable_slots ? &*modules.sendable_slots : nullptr);
    auto* family = std::get_if<FileFamily>(&read);
    if (const auto* error = std::get_if<FamilyFileFailure>(&read))
      failure.input_failure = ClassSelfInputCause(*error);
    require(family, ClassSelfResource(read).value_or(Error::kScope));
    if (family->members.size() > 1) {
      // As in an ordinary family, install projected defaults and update any
      // stale capture edges before sealing the residual graphs.
      auto signatures = PrepareClassInitializerSignatures(file, header, index, lookup, *family, budget);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&signatures))
        failure.input_failure = ClassSelfInputCause(*error);
      const auto* cost = std::get_if<FamilyCellCost>(&signatures);
      require(cost, ClassSelfResource(signatures).value_or(Error::kScope));
      admit(cost->allocated_bytes);
      step(cost->work);
    }
    std::vector<ClassDefinitionSite> definitions;
    admit(parent.Definitions().size(), sizeof(ClassDefinitionSite));
    definitions.reserve(parent.Definitions().size());
    admit(definitions.capacity() - parent.Definitions().size(),
          sizeof(ClassDefinitionSite));
    for (const auto& definition : parent.Definitions()) {
      step(1);
      if (definition.creation == call.creation)
        definitions.push_back(definition);
    }
    // Member families are read for complete transitive WRITE evidence. This is
    // not admission of mixed accessor/static-field source placement.
    auto prepared = PrepareClassTree(
        file, header, index, lookup, roles, functions, classes, parent,
        call.creation, parent.Identity(), nullptr, budget, nullptr,
        definitions, {static_cast<std::uint32_t>(family->members.size())},
        RecoveryMode::kCompleteOnly, nullptr, ClassRootBinding::kRequirements,
        nullptr, modules, FamilyClassMode::kRetainDescendants);
    auto* members = std::get_if<ClassPreparation>(&prepared);
    if (const auto* error = std::get_if<ClassTreeFailure>(&prepared))
      failure.input_failure = ClassSelfInputCause(*error);
    require(members, ClassSelfResource(prepared).value_or(Error::kScope));
    admit(members->allocated_bytes);
    step(members->work);
    ClassFamilyInputs owned(file, header, index, lookup, roles, functions, classes, modules, budget, failure);
    const auto families = owned.Read(*family, *initializer, *members);
    const ClassSelfInitializationInput input{file,  header,  index,  lookup,
                                             roles, classes, parent, occurrence,
                                             call,  families, owned.Creators()};
    auto derived = ClassSelfInitializationProof::Build(input, budget);
    if (const auto* error =
            std::get_if<ClassSelfInitializationFailure>(&derived))
      throw *error;
    const auto& proof = std::get<ClassSelfInitializationProof>(derived);
    admit(proof.Cost().bytes);
    step(proof.Cost().work);
    auto verified =
        VerifyClassSelfInitialization(input, proof.Evidence(), budget);
    if (const auto* error =
            std::get_if<ClassSelfInitializationFailure>(&verified))
      throw *error;
    const auto verified_cost = std::get<ClassSelfInitializationCost>(verified);
    admit(verified_cost.bytes);
    step(verified_cost.work);
    const auto& evidence = proof.Evidence();
    require(evidence.reads.size() <= UINT32_MAX &&
                evidence.captures.size() <= UINT32_MAX &&
                evidence.cleanup.size() <= UINT32_MAX &&
                families.size() <= UINT32_MAX,
            Error::kResourceLimit);
    result.status = ClassSelfInitializationStatus::kVerified;
    result.allocation = evidence.allocation;
    result.store = evidence.store;
    result.slot = evidence.slot;
    result.reads = static_cast<std::uint32_t>(evidence.reads.size());
    result.captures = static_cast<std::uint32_t>(evidence.captures.size());
    result.cleanup = static_cast<std::uint32_t>(evidence.cleanup.size());
    result.families = static_cast<std::uint32_t>(families.size());
    // Retain the original Closed refusal. The scope view is a fresh consumer
    // of the raw seal, not permission to retry the reader or fabricate a tree.
    ClassSelfScopeDiagnostic scope;
    try {
      auto scoped = ClassSelfScopeProof::Build(input, evidence, budget);
      if (const auto* error =
              std::get_if<ClassSelfInitializationFailure>(&scoped)) {
        scope.failure = *error;
      } else {
        const auto& view = std::get<ClassSelfScopeProof>(scoped);
        admit(view.Cost().bytes);
        step(view.Cost().work);
        const auto checked =
            VerifyClassSelfScope(input, evidence, view.Evidence(), budget);
        if (const auto* error =
                std::get_if<ClassSelfInitializationFailure>(&checked)) {
          scope.failure = *error;
        } else {
          const auto checked_cost =
              std::get<ClassSelfInitializationCost>(checked);
          admit(checked_cost.bytes);
          step(checked_cost.work);
          const auto& prepared = view.Evidence();
          scope.status = ClassSelfInitializationStatus::kVerified;
          scope.owners = static_cast<std::uint32_t>(prepared.owners.size());
          scope.references =
              static_cast<std::uint32_t>(prepared.references.size());
          for (const auto& requirement : prepared.requirements) {
            step(1);
            if (requirement.kind == ClassSelfRequirementKind::kClassInner)
              ++scope.inner;
            else
              ++scope.outer;
          }
          for (const auto& port : prepared.ports) {
            step(1);
            scope.public_commits +=
                port.kind == ClassSelfPortKind::kPublicCommit;
          }
          if (normal || phased) {
            auto built = BuildClassSelfClassDraft(input, evidence, prepared,
                                                  members->layout, normal,
                                                  budget, modules.context);
            if (const auto* error =
                    std::get_if<ClassSelfInitializationFailure>(&built)) {
              auto recovery = *error;
              if (recovery.kind != Error::kResourceLimit &&
                  recovery.kind != Error::kWorkLimit) {
                recovery.projection =
                    recovery.kind == Error::kName
                        ? ClassSelfInitializationFailure::Projection::
                              kNameResolution
                    : recovery.kind == Error::kGuard
                        ? ClassSelfInitializationFailure::Projection::kGuard
                        : ClassSelfInitializationFailure::Projection::kSyntax;
                recovery.kind = Error::kRecoveryGate;
              }
              result.recovery = recovery;
            } else {
              auto& draft = std::get<ClassSelfClassDraft>(built);
              admit(draft.allocated_bytes);
              step(draft.work);
              const auto& tree = draft.initializer.tree;
              const bool nested = !evidence.nested_roots.empty();
              result.syntax_owners = nested ? 1 : static_cast<std::uint32_t>(members->next_owner);
              for (const auto& expression : tree.expressions) {
                step(1);
                const auto* ref =
                    std::get_if<SymbolExpr>(&expression.expression);
                if (ref && tree.symbols[ref->symbol.value].kind ==
                               BindingKind::kClassInner)
                  ++result.tree_references;
              }
              ClassSelfInitializationFailure recovery{Error::kRecoveryGate};
              recovery.creator = evidence.creator;
              recovery.initializer = evidence.initializer;
              recovery.creation = evidence.call.creation;
              recovery.allocation = evidence.allocation;
              recovery.store = evidence.store;
              recovery.slot = evidence.slot;
              recovery.location = OperationLocation(
                  parent.Graph(), evidence.call.call, evidence.creator);
              for (const auto& reference : prepared.references) {
                step(1);
                if (reference.owner.family || reference.owner.member) continue;
                const auto& function = family->members[0].function;
                recovery.read = reference.read;
                recovery.guard = reference.guard;
                recovery.location = OperationLocation(
                    function.Graph(), reference.guard, function.Method());
                break;
              }
              recovery.projection =
                  tree.capture_requirements.empty()
                      ? ClassSelfInitializationFailure::Projection::
                            kClassInitializationPorts
                      : ClassSelfInitializationFailure::Projection::
                            kCaptureEnclosure;
              if (nested) {
                const auto& edge = evidence.nested_roots.front().parent;
                const auto& function = families[edge.family].family.members[edge.member].function;
                recovery.projection = ClassSelfInitializationFailure::Projection::kClassCompletion;
                recovery.location = OperationLocation(function.Graph(), edge.owner, function.Method());
              }
              result.recovery = recovery;
              // A retained class is available after StaticInitialize even
              // when a different value (e.g. a method result) is exported. The
              // creator's joint recovery must still consume every such port.
              bool completed = false;
              for (const auto& port : prepared.ports) {
                step(1);
                completed |= port.kind == ClassSelfPortKind::kCompletedClass;
              }
              result.scope_view = scope;
              const bool retain = (scope.public_commits || completed) && !parent.Self(call.creation);
              if (retain) {
                auto& self = normal ? normal->class_self : phased->ClassSelf();
                require(call.creation.value < graph.ops.size(), Error::kOccurrence);
                // Deferred proofs belong to creation occurrences, even when
                // two occurrences execute the same static-initializer body.
                if (self.empty()) {
                  using Entry = decltype(normal->class_self)::value_type;
                  admit(graph.ops.size(), sizeof(Entry));
                  step(graph.ops.size());
                  self.resize(graph.ops.size());
                  admit(self.capacity() - self.size(), sizeof(Entry));
                }
                auto nested_families = owned.BindNested();
                auto deferred = std::allocate_shared<ClassSelfDeferred>(
                    class_family_detail::DeferredAllocator<ClassSelfDeferred>{budget},
                    std::move(std::get<FunctionContext>(loaded)),
                    std::move(std::get<FileFamily>(read)), std::move(*members),
                    std::move(std::get<ClassSelfInitializationProof>(derived)),
                    std::move(std::get<ClassSelfScopeProof>(scoped)),
                    std::move(draft.initializer), std::move(draft.evaluation),
                    result, std::move(nested_families), std::move(draft.order));
                deferred->allocated_bytes = initial.bytes - budget.bytes;
                deferred->work = initial.work - budget.work;
                deferred->read_input = modules;
                self[call.creation.value] = std::move(deferred);
              }
            }
          }
        }
      }
    } catch (const ClassSelfInitializationFailure& error) {
      scope.status = ClassSelfInitializationStatus::kMissing;
      scope.failure = error;
    }
    result.scope_view = scope;
    return result;
  } catch (const ClassSelfInitializationFailure& error) {
    result.failure = error;
    return result;
  } catch (const std::bad_alloc&) {
    failure.kind = Error::kResourceLimit;
    result.failure = failure;
    return result;
  } catch (const std::length_error&) {
    failure.kind = Error::kResourceLimit;
    result.failure = failure;
    return result;
  }
}
ClassSelfInitializationDiagnostic DiagnoseClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, const FileFunction& parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules) {
  return PrepareClassSelfInitialization(file, header, index, lookup, roles,
                                        functions, classes, parent, call,
                                        occurrence, budget, modules, nullptr, nullptr);
}
ClassSelfInitializationDiagnostic ConsumeClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, FileFunction& parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules) {
  return PrepareClassSelfInitialization(file, header, index, lookup, roles,
                                        functions, classes, parent, call,
                                        occurrence, budget, modules, &parent, nullptr);
}
ClassSelfInitializationDiagnostic ConsumeClassSelfInitialization(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, FilePhasedFunction& parent,
    const ClassInitializerCall& call, CreatorClassOccurrence occurrence,
    analysis::SemanticBudget budget, FamilyModuleInput modules) {
  return PrepareClassSelfInitialization(file, header, index, lookup, roles,
                                        functions, classes, ClassCreator{parent}, call,
                                        occurrence, budget, modules, nullptr, &parent);
}
}  // namespace abcd::source

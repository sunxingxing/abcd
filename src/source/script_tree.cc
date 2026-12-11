// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/memory_limit.h"
#include "script_tree.h"

#include <algorithm>
#include <new>

#include "creator_classes.h"
#include "descendant_classes.h"
#include "family_print.h"
#include "family_route_failure.h"
#include "family_tree.h"
#include "instruction_sources.h"
#include <sstream>
#include "record_host.h"
#include "script_scope.h"
#include "tree_globals.h"
namespace abcd::source {
RecordSourceResult BuildScriptTree(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, const HostOperationBindings* host) {
  using E = RecordProgramError;
  const auto fail = [](E error) { return RecordProgramFailure{error, {}}; };
  const auto script_fail = [&](ScriptScopeError error) {
    auto failure =
        fail(error == ScriptScopeError::kResourceLimit ? E::kResourceLimit
                                                       : E::kValue);
    AppendFailureCause(failure.causes, error);
    return failure;
  };
  try {
    if (!GlobalScripts(identity.contract))
      return script_fail(ScriptScopeError::kContract);
    if (!context.GlobalScriptOwner(file, record.offset))
      return script_fail(ScriptScopeError::kOwner);
    if (entry.value >= index.methods.size() ||
        index.methods[entry.value].owner_offset != record.offset ||
        !functions || !classes)
      return script_fail(ScriptScopeError::kEntry);
    const auto class_failure = [&](const CreatorClassFailure& error) -> RecordSourceResult {
      if (const auto* family = std::get_if<FamilyPrepareFailure>(&error.cause))
        return RouteRefusal{FamilyRouteFailure(*family)};
      auto result = fail(E::kClass);
      CollectFailureCauses(error.cause, result.causes);
      return result;
    };
    const auto retire = []<class T>(T& owner) { owner = T{}; };
    auto globals = RecordHostScope(host);
    globals.script_context = &context;
    globals.family_destination = FamilySourceDestination::kArkTsScript;
    auto read = ReadFunctionFamily(
        file, header, index, lookup, roles, *functions, entry, identity,
        {}, &context, nullptr, {record.offset.value},
        FamilyClassMode::kRetainRoot, nullptr, {}, nullptr, classes, nullptr,
        ClassRootBinding::kBind, globals.family_destination, SelectIteratorSurface(&globals));
    if (const auto* error = std::get_if<FamilyFileFailure>(&read))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    auto family = std::get<FileFamily>(std::move(read));
    if (family.members.empty() || family.members.front().function.Phase())
      return fail(E::kBody);
    MethodTiming timing(index.methods[entry.value].offset, family.members.front().function.Elapsed());
    MethodTiming::Checkpoint();
    auto& function = family.members.front().function.Normal();
    const auto& graph = function.values.graph;
    if (function.frame.parameters) return fail(E::kFrame);
    auto controlled = BuildControlPlan(graph, {});
    if (const auto* error = std::get_if<ControlError>(&controlled)) {
      auto failure = fail(E::kBody);
      AppendFailureCause(failure.causes, *error);
      return failure;
    }
    auto control = std::get<ControlPlan>(std::move(controlled));
    const auto& object_descriptors = family.members.front().object_descriptors;
    auto resolved = ResolveTreeConstants(file, header, index,
                                         index.methods[entry.value].offset,
                                         graph, {}, {}, {},
                                         object_descriptors ? &*object_descriptors : nullptr);
    if (!std::holds_alternative<TreeConstants>(resolved)) return fail(E::kRead);
    auto constants = std::get<TreeConstants>(std::move(resolved));
    auto derived = BuildScriptScope(graph, constants, record.offset,
                                    index.methods[entry.value].offset,
                                    identity.contract, {});
    if (const auto* error = std::get_if<ScriptScopeError>(&derived))
      return script_fail(*error);
    auto declarations = std::get<ScriptScope>(std::move(derived));
    auto checked =
        VerifyScriptScope(graph, constants, declarations, record.offset,
                          identity.contract, {});
    if (const auto* error = std::get_if<ScriptScopeError>(&checked))
      return script_fail(*error);
    auto prototypes_result = FindClassPrototypeReads(graph, {});
    if (!std::holds_alternative<ClassPrototypeReads>(prototypes_result))
      return fail(E::kClass);
    auto prototypes =
        std::get<ClassPrototypeReads>(std::move(prototypes_result));
    std::erase_if(prototypes.reads, [&](const auto& site) {
      return !HasClassPrototypeKey(site, constants.View(), constants.names,
                                   constants.texts);
    });
    FunctionSyntax syntax{};
    syntax.identity = identity;
    syntax.method = index.methods[entry.value].offset;
    syntax.owner = {0};
    syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict;
    syntax.script_record = record.offset;
    CreatorClassInput class_input{
        file,     header,
        index,    lookup,
        roles,    *functions,
        *classes, function,
        identity, {index.methods[entry.value].offset, family.first_owner, {0}}};
    CreatorClasses creator;
    if (!function.values.classes.classes.empty()) {
      if (!classes) return fail(E::kClass);
      auto discovered = DiscoverCreatorClasses(class_input, {});
      if (const auto* error = std::get_if<CreatorClassFailure>(&discovered))
        return class_failure(*error);
      creator = std::get<CreatorClasses>(std::move(discovered));
      for (const auto& task : creator.tasks)
        constants.operations[task.operation.value] = task.tree;
      auto prepared = PrepareCreatorClasses(
          class_input, creator, &globals,
          {static_cast<std::uint32_t>(family.members.size())},
          RecoveryMode::kCompleteOnly, {}, ClassRootBinding::kRequirements);
      if (const auto* error = std::get_if<CreatorClassFailure>(&prepared))
        return class_failure(*error);
    }
    timing.Finish();
    auto prepared = PrepareRecordFamilyTrees(file, header, index, family, {}, lookup,
        &globals, &class_input, creator.tasks.empty() ? nullptr : &creator);
    if (const auto* error = std::get_if<FamilyTreeFailure>(&prepared))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    if (const auto* error = std::get_if<CreatorClassFailure>(&prepared)) return class_failure(*error);
    auto& prepared_family = std::get<PreparedRecordFamily>(prepared);
    MethodTiming tree_timing(function.input.Method(), family.members.front().function.Elapsed());
    const auto* cells = family.members.front().function.Cells();
    const auto demands = cells ? std::span<const CellDemand>(cells->demands)
                               : std::span<const CellDemand>{};
    // A closure can capture the root cell before its first store. Preserve its
    // declaration and normal commit in the same plan used by module entry.
    auto requests = CollectRecordEntryDeferredCells(&family, creator, {});
    if (const auto* error = std::get_if<FamilyTreeError>(&requests)) {
      if (*error == FamilyTreeError::kResourceLimit) return script_fail(ScriptScopeError::kResourceLimit);
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{FamilyTreeFailure{FileFamily::kRoot, *error}})};
    }
    auto deferred = std::get<std::vector<DeferredCellInitialization>>(std::move(requests));
    const auto host_operations = AvailableHostOperations(&globals);
    auto evaluated = BuildEvaluationPlan(
        graph, {}, IncomingCells::kReject,
        family.members.front().children, {}, demands,
        function.values.initializers.calls,
        function.values.classes.classes.empty()
            ? analysis::ClosureWrites::kUnknown
            : analysis::ClosureWrites::kLanguage,
        function.values.definitions.sites, {}, {},
        function.self_order ? &*function.self_order : nullptr, prototypes.reads,
        {identity.contract, constants.View(), constants.names}, nullptr, deferred,
        object_descriptors ? std::span<const MemberDefinitionSite>(object_descriptors->sites)
                           : std::span<const MemberDefinitionSite>{},
        {}, EvaluationPlan::CellCoverage::kAccesses, SelectReceiverUses(host_operations));
    if (const auto* error = std::get_if<EvaluationFailure>(&evaluated))
      return RouteRefusal{FamilyRouteFailure(*error)};
    auto evaluation = std::get<EvaluationPlan>(std::move(evaluated));
    // The evaluation plan now owns any prototype and deferred-cell facts it
    // retains. The original input lists no longer participate in validation.
    retire(prototypes);
    retire(deferred);
    syntax.names = constants.names;
    syntax.texts = constants.texts;
    auto view = constants.View();
    view.host_operations = host_operations;
    view.destination = globals.family_destination;
    auto built =
        BuildFunctionTree(graph, control, evaluation, std::move(syntax),
                          view, {});
    if (const auto* error = std::get_if<FunctionTreeFailure>(&built))
      return RouteRefusal{FamilyRouteFailure(*error)};
    auto root = std::get<ConstructedFunction>(std::move(built));
    // The result already accounts for the moved syntax. Its construction
    // scratch and the caller's temporary admission end at this handoff.
    auto sealed = ScriptScopeProof::Verify(
        graph, constants, declarations, root,
        std::span(index.methods)
            .subspan(record.first_method, record.method_count),
        {});
    if (const auto* error = std::get_if<ScriptScopeError>(&sealed))
      return script_fail(*error);
    root.tree.script_scope =
        std::get<std::shared_ptr<const ScriptScopeProof>>(std::move(sealed));
    retire(declarations);
    globals.script_scope = root.tree.script_scope.get();
    if (!creator.tasks.empty()) {
      if (!root.flow) return fail(E::kValue);
      CaptureTree parent{root.tree, *root.flow};
      auto finished = FinishCreatorClasses(
          class_input, creator, &globals,
          {static_cast<std::uint32_t>(family.members.size())}, &parent,
          RecoveryMode::kCompleteOnly, {});
      if (const auto* error = std::get_if<CreatorClassFailure>(&finished))
        return class_failure(*error);
    }
    if (!creator.tasks.empty()) {
      // Class preparation has consumed the provisional correspondence.
      // The replacement check will admit its own tree and surviving flow.
      root.flow.reset();
      auto verified = VerifyTreeSemantics(graph, control, evaluation, root.tree,
                                          view, {});
      if (const auto* error = std::get_if<TreeSemanticError>(&verified)) {
        auto result = fail(E::kValue);
        AppendFailureCause(result.causes, *error);
        return result;
      }
      auto proof = std::get<TreeSemantics>(std::move(verified));
      root.flow = std::move(proof.flow);
    }
    if (!root.flow) return fail(E::kValue);
    std::optional<InstructionSources> instruction_sources;
    std::vector<EnvironmentCleanupSite> cleanup_sites;
    if (function.cleanup) {
      auto sources = BuildInstructionSources(function.input, graph, root.tree,
          {}, function.cleanup.get());
      if (const auto* error = std::get_if<InstructionSourceError>(&sources)) {
        auto failure = fail(*error == InstructionSourceError::kResourceLimit ? E::kResourceLimit : E::kValue);
        AppendFailureCause(failure.causes, *error);
        return failure;
      }
      instruction_sources = std::get<InstructionSources>(std::move(sources));
      auto sites = function.cleanup->Sites(kProcessMemoryBytes);
      if (std::holds_alternative<CleanupError>(sites)) return fail(E::kResourceLimit);
      cleanup_sites = std::get<std::vector<EnvironmentCleanupSite>>(std::move(sites));
    }
    // Construction and correspondence have consumed the entry plans. The
    // tree owns the syntax and its original flow independently, including
    // any shared evidence the correspondence verifier explicitly admitted.
    retire(control);
    retire(evaluation);
    retire(constants);
    FamilyMember seed{std::move(root.tree), std::move(*root.flow), {}, {}, std::move(instruction_sources),
                      record.offset};
    tree_timing.Finish();
    auto assembled = BuildRecordFamilyTrees(
        file, header, index, std::move(family), std::move(seed), prepared_family.classes, {},
        &context, {record.offset.value}, &lookup, &globals);
    if (const auto* error = std::get_if<FamilyTreeFailure>(&assembled))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    auto tree = std::get<ConstructedFamily>(std::move(assembled));
    auto destination = VerifyFamilyDestination(tree, &globals, {});
    if (const auto* error = std::get_if<FamilyEnclosureFailure>(&destination))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    std::ostringstream output;
    auto result = PrintScriptFamilyDraft(tree, output, {}, {}, &globals);
    if (const auto* error = std::get_if<TreePrintFailure>(&result)) throw *error;
    const auto& printed = std::get<PrintedFamilyDraft>(result);
    PrintedSource source;
    bool javascript_only = false;
    for (const auto& member : printed.members) {
      source.incomplete |= member.incomplete;
      source.arkts |= member.arkts;
      javascript_only |= member.javascript_only;
    }
    if (source.arkts && javascript_only) throw TreePrintFailure{TreePrintError::kUnsupportedContext};
    if (!output || output.view().size() != printed.bytes) return fail(E::kWrite);
    if (file.CheckUnchanged()) return fail(E::kFileChanged);
    source.contract = identity.contract;
    source.host_operations = RecordHostRequirements(printed.host_operations, globals);
    source.text = SourceText(std::move(output).str());
    source.environment_cleanup = std::move(cleanup_sites);
    return source;
  } catch (const RecordProgramFailure& failure) {
    return failure;
  } catch (const TreePrintFailure& failure) {
    auto result =
        fail(failure.kind == TreePrintError::kResourceLimit ? E::kResourceLimit
                                                            : E::kValue);
    AppendFailureCause(result.causes, failure.kind);
    result.printing = failure;
    return result;
  } catch (const std::bad_alloc&) {
    return fail(E::kAllocationFailure);
  } catch (const std::length_error&) {
    return fail(E::kAllocationFailure);
  }
}
}  // namespace abcd::source

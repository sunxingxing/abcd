#include "script_tree.h"

#include <algorithm>
#include <new>

#include "abcd/source/counting_sink.h"
#include "creator_classes.h"
#include "descendant_classes.h"
#include "family_print.h"
#include "family_route_failure.h"
#include "family_tree.h"
#include "instruction_sources.h"
#include "record_print_sink.h"
#include "record_host.h"
#include "script_scope.h"
#include "tree_globals.h"
namespace abcd::source {
RecordSourceResult BuildScriptTree(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity, RecordProgramBudget budget,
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
    const auto retain = [&](std::size_t bytes) {
      if (bytes > budget.bytes)
        throw script_fail(ScriptScopeError::kResourceLimit);
      budget.bytes -= bytes;
    };
    const auto retire = [&]<class T>(T& owner, std::size_t bytes) {
      owner = T{};
      budget.bytes += bytes;
    };
    auto globals = RecordHostScope(host);
    globals.script_context = &context;
    globals.family_destination = FamilySourceDestination::kArkTsScript;
    auto read = ReadFunctionFamily(
        file, header, index, lookup, roles, *functions, entry, identity,
        {budget.bytes}, &context, nullptr, {record.offset.value},
        FamilyClassMode::kRetainRoot, nullptr, {}, nullptr, classes, nullptr,
        ClassRootBinding::kBind, globals.family_destination, SelectIteratorSurface(&globals));
    if (const auto* error = std::get_if<FamilyFileFailure>(&read))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    auto family = std::get<FileFamily>(std::move(read));
    retain(family.allocated_bytes);
    if (family.members.empty() || family.members.front().function.Phase())
      return fail(E::kBody);
    MethodTiming timing(index.methods[entry.value].offset, family.members.front().function.Elapsed());
    MethodTiming::Checkpoint();
    auto& function = family.members.front().function.Normal();
    const auto& graph = function.values.graph;
    if (function.frame.parameters) return fail(E::kFrame);
    auto controlled = BuildControlPlan(graph, {budget.bytes});
    if (const auto* error = std::get_if<ControlError>(&controlled)) {
      auto failure = fail(E::kBody);
      AppendFailureCause(failure.causes, *error);
      return failure;
    }
    auto control = std::get<ControlPlan>(std::move(controlled));
    retain(control.allocated_bytes);
    const auto& object_descriptors = family.members.front().object_descriptors;
    auto resolved = ResolveTreeConstants(file, header, index,
                                         index.methods[entry.value].offset,
                                         graph, {budget.bytes}, {}, {},
                                         object_descriptors ? &*object_descriptors : nullptr);
    if (!std::holds_alternative<TreeConstants>(resolved)) return fail(E::kRead);
    auto constants = std::get<TreeConstants>(std::move(resolved));
    retain(constants.allocated_bytes);
    auto derived = BuildScriptScope(graph, constants, record.offset,
                                    index.methods[entry.value].offset,
                                    identity.contract, {budget.bytes});
    if (const auto* error = std::get_if<ScriptScopeError>(&derived))
      return script_fail(*error);
    auto declarations = std::get<ScriptScope>(std::move(derived));
    retain(declarations.allocated_bytes);
    auto checked =
        VerifyScriptScope(graph, constants, declarations, record.offset,
                          identity.contract, {budget.bytes});
    if (const auto* error = std::get_if<ScriptScopeError>(&checked))
      return script_fail(*error);
    auto prototypes_result = FindClassPrototypeReads(graph, {budget.bytes});
    if (!std::holds_alternative<ClassPrototypeReads>(prototypes_result))
      return fail(E::kClass);
    auto prototypes =
        std::get<ClassPrototypeReads>(std::move(prototypes_result));
    retain(prototypes.allocated_bytes);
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
    std::size_t class_preparation_bytes = 0;
    if (!function.values.classes.classes.empty()) {
      if (!classes) return fail(E::kClass);
      auto discovered = DiscoverCreatorClasses(class_input, {budget.bytes});
      if (const auto* error = std::get_if<CreatorClassFailure>(&discovered))
        return class_failure(*error);
      creator = std::get<CreatorClasses>(std::move(discovered));
      retain(creator.allocated_bytes);
      for (const auto& task : creator.tasks)
        constants.operations[task.operation.value] = task.tree;
      auto prepared = PrepareCreatorClasses(
          class_input, creator, &globals,
          {static_cast<std::uint32_t>(family.members.size())},
          RecoveryMode::kCompleteOnly, {budget.bytes}, ClassRootBinding::kRequirements);
      if (const auto* error = std::get_if<CreatorClassFailure>(&prepared))
        return class_failure(*error);
      class_preparation_bytes = std::get<CreatorClassCost>(prepared).allocated_bytes;
      retain(class_preparation_bytes);
    }
    timing.Finish();
    auto prepared = PrepareRecordFamilyTrees(file, header, index, family, {budget.bytes}, lookup,
        &globals, &class_input, creator.tasks.empty() ? nullptr : &creator);
    if (const auto* error = std::get_if<FamilyTreeFailure>(&prepared))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    if (const auto* error = std::get_if<CreatorClassFailure>(&prepared)) return class_failure(*error);
    auto& prepared_family = std::get<PreparedRecordFamily>(prepared);
    retain(prepared_family.cost.allocated_bytes);
    class_preparation_bytes += prepared_family.entry_class_bytes;
    MethodTiming tree_timing(function.input.Method(), family.members.front().function.Elapsed());
    const auto* cells = family.members.front().function.Cells();
    const auto demands = cells ? std::span<const CellDemand>(cells->demands)
                               : std::span<const CellDemand>{};
    // A closure can capture the root cell before its first store. Preserve its
    // declaration and normal commit in the same plan used by module entry.
    auto requests = CollectRecordEntryDeferredCells(&family, creator, {budget.bytes});
    if (const auto* error = std::get_if<FamilyTreeError>(&requests)) {
      if (*error == FamilyTreeError::kResourceLimit) return script_fail(ScriptScopeError::kResourceLimit);
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{FamilyTreeFailure{FileFamily::kRoot, *error}})};
    }
    auto deferred = std::get<std::vector<DeferredCellInitialization>>(std::move(requests));
    retain(deferred.capacity() * sizeof(DeferredCellInitialization));
    const auto host_operations = AvailableHostOperations(&globals);
    auto evaluated = BuildEvaluationPlan(
        graph, {budget.bytes}, IncomingCells::kReject,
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
    retain(evaluation.allocated_bytes);
    // The evaluation plan now owns any prototype and deferred-cell facts it
    // retains. The original input lists no longer participate in validation.
    retire(prototypes, prototypes.allocated_bytes);
    retire(deferred, deferred.capacity() * sizeof(DeferredCellInitialization));
    const auto before_syntax = budget.bytes;
    retain(constants.names.size() * sizeof(std::u16string) +
           constants.texts.size() * sizeof(std::u16string));
    for (const auto& name : constants.names) {
      if (name.size() >= budget.bytes / (2 * sizeof(char16_t)))
        throw script_fail(ScriptScopeError::kResourceLimit);
      retain((name.size() + 1) * 2 * sizeof(char16_t));
    }
    for (const auto& text : constants.texts) {
      if (text.size() >= budget.bytes / (2 * sizeof(char16_t)))
        throw script_fail(ScriptScopeError::kResourceLimit);
      retain((text.size() + 1) * 2 * sizeof(char16_t));
    }
    syntax.names = constants.names;
    syntax.texts = constants.texts;
    const auto syntax_bytes = before_syntax - budget.bytes;
    auto view = constants.View();
    view.host_operations = host_operations;
    view.destination = globals.family_destination;
    auto built =
        BuildFunctionTree(graph, control, evaluation, std::move(syntax),
                          view, {budget.bytes});
    if (const auto* error = std::get_if<FunctionTreeFailure>(&built))
      return RouteRefusal{FamilyRouteFailure(*error)};
    auto root = std::get<ConstructedFunction>(std::move(built));
    // The result already accounts for the moved syntax. Its construction
    // scratch and the caller's temporary admission end at this handoff.
    budget.bytes += syntax_bytes;
    retain(root.RetainedBytes());
    auto sealed = ScriptScopeProof::Verify(
        graph, constants, declarations, root,
        std::span(index.methods)
            .subspan(record.first_method, record.method_count),
        {budget.bytes});
    if (const auto* error = std::get_if<ScriptScopeError>(&sealed))
      return script_fail(*error);
    root.tree.script_scope =
        std::get<std::shared_ptr<const ScriptScopeProof>>(std::move(sealed));
    retain(root.tree.script_scope->AllocatedBytes());
    retire(declarations, declarations.allocated_bytes);
    globals.script_scope = root.tree.script_scope.get();
    if (!creator.tasks.empty()) {
      if (!root.flow) return fail(E::kValue);
      CaptureTree parent{root.tree, *root.flow};
      auto finished = FinishCreatorClasses(
          class_input, creator, &globals,
          {static_cast<std::uint32_t>(family.members.size())}, &parent,
          RecoveryMode::kCompleteOnly, {budget.bytes});
      if (const auto* error = std::get_if<CreatorClassFailure>(&finished))
        return class_failure(*error);
      const auto& cost = std::get<CreatorClassCost>(finished);
      if (cost.released_input_bytes > class_preparation_bytes) return fail(E::kRecordBudget);
      budget.bytes += cost.released_input_bytes;
      retain(cost.allocated_bytes);
    }
    if (!creator.tasks.empty()) {
      // Class preparation has consumed the provisional correspondence.
      // The replacement check will admit its own tree and surviving flow.
      budget.bytes += root.flow->RetainedBytes();
      root.flow.reset();
      auto verified = VerifyTreeSemantics(graph, control, evaluation, root.tree,
                                          view, {budget.bytes});
      if (const auto* error = std::get_if<TreeSemanticError>(&verified)) {
        auto result = fail(E::kValue);
        AppendFailureCause(result.causes, *error);
        return result;
      }
      auto proof = std::get<TreeSemantics>(std::move(verified));
      retain(proof.flow.RetainedBytes());
      root.flow = std::move(proof.flow);
    }
    if (!root.flow) return fail(E::kValue);
    std::optional<InstructionSources> instruction_sources;
    std::vector<EnvironmentCleanupSite> cleanup_sites;
    if (function.cleanup) {
      auto sources = BuildInstructionSources(function.input, graph, root.tree,
          {budget.bytes}, function.cleanup.get());
      if (const auto* error = std::get_if<InstructionSourceError>(&sources)) {
        auto failure = fail(*error == InstructionSourceError::kResourceLimit ? E::kResourceLimit : E::kValue);
        AppendFailureCause(failure.causes, *error);
        return failure;
      }
      instruction_sources = std::get<InstructionSources>(std::move(sources));
      retain(instruction_sources->RetainedBytes());
      auto sites = function.cleanup->Sites(budget.bytes);
      if (std::holds_alternative<CleanupError>(sites)) return fail(E::kResourceLimit);
      cleanup_sites = std::get<std::vector<EnvironmentCleanupSite>>(std::move(sites));
      retain(cleanup_sites.capacity() * sizeof(EnvironmentCleanupSite));
    }
    // Construction and correspondence have consumed the entry plans. The
    // tree owns the syntax and its original flow independently, including
    // any shared evidence the correspondence verifier explicitly admitted.
    retire(control, control.allocated_bytes);
    retire(evaluation, evaluation.allocated_bytes);
    retire(constants, constants.allocated_bytes);
    FamilyMember seed{std::move(root.tree), std::move(*root.flow), {}, {}, std::move(instruction_sources),
                      record.offset};
    tree_timing.Finish();
    const auto reader_bytes = family.released_bytes;
    auto assembled = BuildRecordFamilyTrees(
        file, header, index, std::move(family), std::move(seed), prepared_family.classes, {budget.bytes},
        &context, {record.offset.value}, &lookup, &globals);
    if (const auto* error = std::get_if<FamilyTreeFailure>(&assembled))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    auto tree = std::get<ConstructedFamily>(std::move(assembled));
    // The by-value reader has released its private arenas. Moved captures
    // and shared proofs remain charged by their original owners.
    budget.bytes += reader_bytes;
    retain(tree.allocated_bytes);
    auto destination = VerifyFamilyDestination(tree, &globals, {budget.bytes});
    if (const auto* error = std::get_if<FamilyEnclosureFailure>(&destination))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    struct PrintPass {
      std::size_t bytes, allocated_bytes;
      bool incomplete, arkts;
      HostOperationSet host_operations;
    };
    const auto write = [&](std::ostream& output, std::size_t scratch) {
      auto printed = PrintScriptFamilyDraft(tree, output, budget.output,
                                            {scratch}, &globals);
      if (const auto* error = std::get_if<TreePrintFailure>(&printed))
        throw *error;
      const auto& result = std::get<PrintedFamilyDraft>(printed);
      auto pass = PrintPass{result.bytes, result.allocated_bytes, false, false, result.host_operations};
      bool javascript_only = false;
      for (const auto& member : result.members) {
        pass.incomplete |= member.incomplete;
        pass.arkts |= member.arkts;
        javascript_only |= member.javascript_only;
      }
      if (pass.arkts && javascript_only)
        throw TreePrintFailure{TreePrintError::kUnsupportedContext};
      return pass;
    };
    CountingSink count;
    std::ostream counting(&count);
    const auto measure = write(counting, budget.bytes);
    PrintMemory memory(budget.bytes);
    memory.Observe(measure.allocated_bytes);
    RecordPrintSink sink(memory, count.Bytes());
    std::ostream output(&sink);
    const auto printed = write(output, memory.Remaining());
    if (printed.bytes != measure.bytes || file.CheckUnchanged())
      return fail(E::kFileChanged);
    if (printed.incomplete != measure.incomplete || printed.arkts != measure.arkts ||
        printed.host_operations != measure.host_operations) return fail(E::kValue);
    PrintedSource source;
    source.contract = identity.contract;
    source.host_operations = RecordHostRequirements(printed.host_operations, globals, memory.Remaining());
    source.text = sink.Finish();
    source.incomplete = printed.incomplete;
    source.arkts = printed.arkts;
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

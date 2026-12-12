// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "parameter_recovery.h"
#include "default_functions.h"
#include "cell_parameter_default.h"
#include "family_tree.h"
#include "admitted_tree_environments.h"
#include "original_flow.h"
#include "sendable_module_binding.h"
#include "receiver_cell.h"
#include "close_frame_selection.h"
#include "statement_children.h"
#include "concurrent_boundary.h"
#include "descendant_classes.h"
#include "family_cells.h"
#include "class_inner_scope.h"
#include "class_self_deferred.h"
#include "class_stack.h"
#include "deferred_failure.h"
#include "derived_projection.h"
#include "derived_native_protocol.h"
#include "phased_derived_projection.h"
#include "normal_plan_checks.h"
#include "phased_evaluation_check.h"
#include "effect_order.h"
#include "abcd/analysis/dominators.h"
#include "../analysis/phased_availability_scope.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_use_topology.h"

#include <limits>
#include <bit>
#include <new>
#include <stdexcept>
#include <utility>
#include "phased_capture_evaluation.h"

namespace abcd::source {
namespace {
class FamilyTrees {
 public:
  FamilyTrees(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, analysis::SemanticBudget budget,
      const RecordModuleContext* modules, ModuleOwnerId owner, const abc::MethodLookup* lookup,
      RecoveryMode recovery)
      : file_(file), header_(header), index_(index), initial_(budget), left_(budget),
        modules_(modules), module_owner_(owner), lookup_(lookup), recovery_(recovery) {}
  FamilyCellCost Cost() const { return {initial_.bytes-left_.bytes, initial_.work-left_.work}; }
  FamilyCellCost RebindRequirements(FileFamily& family, std::span<const FamilyCellDemand> demands) {
    Require(!family.root_capture && !family.members.empty(), FamilyTreeError::kContext);
    Rebind(family, demands);
    return Cost();
  }
  FamilyCellCost PrepareInitializerSignatures(FileFamily& family) try {
    if (ProjectDefaults(family, nullptr)) Rebind(family);
    return Cost();
  } catch (const MethodTimeout& timeout) { Fail(timeout); }
  void Prepare(FileFamily& family, const FunctionContext* root, ClassCreator creator,
      const CaptureStorage* creator_storage, const GlobalScope* globals, bool entry,
      FamilyClassMode class_mode = FamilyClassMode::kReject,
      ClassRootBinding root_binding = ClassRootBinding::kBind,
      const CreatorClassInput* entry_class = nullptr, const CreatorClasses* entry_plan = nullptr) try {
    // Keep the original family-stage resource gate before any nested pass.
    Admit(1, sizeof(FamilyTrees));
    Require(!family.members.empty(), FamilyTreeError::kContext);
    Require(!family.root_capture || (creator && root && root->HasClassCaptureRoot() && lookup_), FamilyTreeError::kContext);
    ProjectDefaults(family, root);
    member_ = FileFamily::kRoot;
    std::vector<FamilyCellDemand> demands;
    if (entry_plan) {
      Require(entry_class && entry, FamilyTreeError::kContext);
      auto collected = CollectCreatorClassDemands(*entry_class, *entry_plan, FileFamily::kRoot, demands, left_);
      if (const auto* error = std::get_if<CreatorClassFailure>(&collected)) throw *error;
      Account(std::get<CreatorClassCost>(collected));
    }
    const auto entry_demand_bytes = demands.capacity() * sizeof(FamilyCellDemand);
    const bool has_classes = std::any_of(family.members.begin() + (entry ? 1 : 0), family.members.end(),
        [&](const auto& member) { Step(1); return !member.classes.empty(); });
    deferred_classes_ = has_classes && class_mode == FamilyClassMode::kRetainDescendants;
    if (has_classes && !deferred_classes_) {
      Require(lookup_ != nullptr, FamilyTreeError::kContext);
      auto prepared = PrepareDescendantClasses(file_, header_, index_, *lookup_, family, entry,
          globals, recovery_, demands, left_);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&prepared)) throw *error;
      classes_ = std::get<DescendantClasses>(std::move(prepared));
      Account(classes_);
    }
    // Classes and ordinary closures may need the same cell even if the
    // creator never reads it. Commit storage once for the residual revision.
    Rebind(family, demands);
    const bool has_class_demands = !demands.empty();
    const auto demand_bytes = demands.capacity() * sizeof(FamilyCellDemand);
    std::vector<FamilyCellDemand>{}.swap(demands);
    if (demand_bytes != entry_demand_bytes) {
      classes_.allocated_bytes -= demand_bytes;
      left_.bytes += demand_bytes;
    }
    left_.bytes += entry_demand_bytes;
    const bool bind_root = family.root_capture || (has_class_demands &&
        !family.members.front().function.Capture().Input().Captures().empty());
    if (bind_root && root_binding == ClassRootBinding::kBind) {
      Require(creator && root && root->HasClassCaptureRoot() && lookup_, FamilyTreeError::kContext);
      auto cells = Take<CaptureCells, CaptureCellFailure>(
          BindClassRootCaptureCells(file_, header_, index_, *lookup_, creator,
                                    family.members.front().function.Capture(),
                                    *root, left_, creator_storage));
      Account(cells);
      for (const auto& target : cells.targets) {
        Step(1);
        if (!std::holds_alternative<ParentCell>(target.target))
          throw FamilyTreeFailure{FileFamily::kRoot, CaptureEvaluationFailure{CaptureEvaluationError::kOuterCapture}};
      }
      Step(Take<std::uint64_t, CaptureCellFailure>(
          VerifyClassRootCaptureCells(file_, header_, index_, *lookup_, creator,
                                      family.members.front().function.Capture(),
                                      *root, cells, left_, creator_storage)));
      family.root_capture = std::move(cells);
    }
    if (!classes_.creators.empty()) {
      auto bound = BindDescendantClasses(file_, header_, index_, *lookup_, family, classes_, left_);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&bound)) throw *error;
      const auto cost = std::get<CreatorClassCost>(bound);
      Account(cost);
      classes_.allocated_bytes += cost.allocated_bytes;
      classes_.work += cost.work;
    }
  } catch (const MethodTimeout& timeout) { Fail(timeout); }
  bool DeferredClasses() const { return deferred_classes_; }
  DescendantClasses ReleaseClasses() { return std::move(classes_); }
  std::unique_ptr<DescendantClasses> TakeClasses() {
    if (classes_.creators.empty()) return {};
    Admit(1, sizeof(DescendantClasses));
    return std::make_unique<DescendantClasses>(std::move(classes_));
  }
  ConstructedFamily Build(FileFamily& family, const FunctionContext* root, std::optional<FamilyMember> entry = {},
      const ExternalFamilyCapture* external = nullptr, const GlobalScope* globals = nullptr,
      DescendantClasses* prepared_classes = nullptr, const ClassInitializerFamilyRoot* initializer = nullptr,
      std::u16string_view sendable_class_name = {}, bool retire_inputs = false) try {
    Require(!family.members.empty() && (root != nullptr) != entry.has_value(), FamilyTreeError::kContext);
    Require(!family.root_capture || (external && root && root->HasClassCaptureRoot() && lookup_), FamilyTreeError::kContext);
    Require(family.members.size() < std::numeric_limits<std::uint32_t>::max(), FamilyTreeError::kResourceLimit);
    Require(family.members.size() - 1 <= std::numeric_limits<std::uint32_t>::max() - family.first_owner.value,
        FamilyTreeError::kResourceLimit);
    std::optional<SendableClassBinding> sendable_class;
    std::vector<std::optional<analysis::CapturedDepth>> sendable_entries;
    if (root && !sendable_class_name.empty()) {
      const auto bind = [&](const auto* site) {
        if (site && site->creation.kind == abc::ClassKind::kSendable)
          sendable_class = SendableClassBinding{site->creator, [&] {
            if constexpr (requires { site->original_pc; }) return site->original_pc.value_or(site->pc);
            else return site->pc;
          }(), site->creation.constructor, site->creation.literal};
      };
      bind(root->ConstructorSite());
      bind(root->ClassSite());
    }
    if (sendable_class) {
      // The pinned runtime installs SFunctionEnv on the constructor and its
      // buffered members. Only an ordinary creation retains that frame chain.
      Reserve(sendable_entries, family.members.size());
      sendable_entries.resize(family.members.size());
      sendable_entries.front() = analysis::CapturedDepth{};
      for (std::size_t i = 1; i < family.members.size(); ++i) {
        Step(1);
        const auto& incoming = family.members[i].incoming;
        Require(incoming && incoming->parent.value < i, FamilyTreeError::kContext);
        const auto depth = sendable_entries[incoming->parent.value];
        const auto* capture = std::get_if<analysis::OrdinaryCapture>(&incoming->creation.capture);
        if (!depth || !capture) continue;
        const auto& parent = family.members[incoming->parent.value].function;
        const auto& env = parent.Phase()
            ? parent.Phase()->Phases().TreeInput(parent.Body()).input.environments
            : parent.Normal().input.Proof().environments;
        if (env.renewal || (env.demand && !env.demand->alternative_arrivals.empty())) continue;
        const auto chain = env.environments.Chain(capture->environment);
        if (!chain || chain->outer.value > depth->value) continue;
        const auto total = std::uint64_t{depth->value - chain->outer.value} + chain->locals;
        if (total <= UINT32_MAX) sendable_entries[i] = analysis::CapturedDepth{static_cast<std::uint32_t>(total)};
      }
    }
    auto& class_plans = prepared_classes ? *prepared_classes : classes_;
    const bool has_descendant_classes = initializer && prepared_classes
        ? std::any_of(family.members.begin() + (entry ? 1 : 0), family.members.end(),
              [&](const auto& member) { Step(1); return !member.classes.empty(); })
        : !class_plans.creators.empty();
    // Prebuilt initializer graphs enter without Prepare. Their class plans
    // must come from the initializer's enclosing discovery and binding pass.
    if (initializer && !prepared_classes) {
      for (const auto& member : std::span{family.members}.subspan(1)) {
        Step(1);
        Require(member.classes.empty(), FamilyTreeError::kContext);
      }
    }
    Reserve(syntaxes_, family.members.size()); syntaxes_.resize(family.members.size());
    Reserve(normal_aliases_, family.members.size()); normal_aliases_.resize(family.members.size());
    for (std::size_t i = entry ? 1 : 0; i < family.members.size(); ++i) {
      member_ = FamilyId{static_cast<std::uint32_t>(i)};
      auto& member = family.members[i];
      MethodTiming timing(member.function.Method(), member.function.Elapsed());
      Require(i ? member.context.has_value() && member.incoming.has_value() :
          root && !member.incoming && !member.context, FamilyTreeError::kContext);
      const auto& context = i ? *member.context : *root;
      const auto& function = member.function;
      const auto* phase = function.Phase();
      const auto& graph = function.Graph();
      if(context.Concurrent()) {
        auto checked=VerifyConcurrentBoundary(graph,function.Cells(),left_);
        if(const auto* error=std::get_if<ConcurrentFailure>(&checked)) {
          auto failure=context.Concurrent()->location;failure.kind=error->kind;
          failure.operation=error->operation;failure.pc=error->pc;failure.working_pc=error->working_pc;
          throw FamilyTreeFailure{member_,failure};
        }
        Step(std::get<std::uint64_t>(checked));
      }
      auto syntax =
          Take<ResolvedSyntax, SyntaxResolutionFailure>(ResolveFunctionSyntax(
              file_, header_, index_, context,
              phase ? phase->OriginalBody() : function.Body(), graph,
              family.Owner(member_), left_,
              phase && phase->ParameterDefaults() ? phase->ParameterDefaults()->SignatureConstants() :
              function.Defaults() ? function.Defaults()->SignatureConstants()
                                  : std::span<const SignatureConstant>{},
              function.Cells(),
              phase ? phase->Phases().CellEnvironments()
                    : (function.Normal().values.environments
                           ? &*function.Normal().values.environments
                           : nullptr),
              member.object_descriptors ? &*member.object_descriptors : nullptr, phase));
      const auto record = index_.methods[context.Position().value].owner_offset;
      const auto* attributes = modules_ ? modules_->Attributes(file_, record) : nullptr;
      if (attributes && !attributes->module && !attributes->common_js.value_or(false) &&
          GlobalScripts(context.Identity().contract))
        syntax.syntax.script_record = record;
      Account(syntax);
      auto& normal_aliases = normal_aliases_[i];
      const ModuleAliases* aliases = phase ? phase->Phases().Modules() : nullptr;
      const auto* expression_defaults =
          function.Defaults() ? function.Defaults()->Expressions() : nullptr;
      if (expression_defaults)
        syntax.syntax.signature_uses_self = expression_defaults->Evidence().callable_entry.has_value();
      if (aliases || expression_defaults ||
          (!phase &&
           (!function.Normal().values.modules.pairs.empty() ||
            std::any_of(
                graph.ops.begin(), graph.ops.end(), [&](const auto& op) {
                  Step(1);
                  return op.life == analysis::ValueLife::kLive &&
                         std::holds_alternative<analysis::ValueModuleWrite>(
                             op.operation);
                })))) {
        Require(modules_ != nullptr, FamilyTreeError::kModules);
        Require(syntax.syntax.names.size() < std::numeric_limits<std::uint32_t>::max(), FamilyTreeError::kResourceLimit);
        const auto first_name = static_cast<std::uint32_t>(syntax.syntax.names.size());
        if (!phase) {
          if (expression_defaults) {
            const auto& raw = *function.Defaults()->CellParameterOriginal();
            Admit(function.Defaults()->AllocatedBytes(),
                  1);  // raw binding view copy + its guards
            analysis::SemanticBudget allowance = left_;
            FunctionValues original;
            original.identity = function.Normal().values.identity;
            original.method = function.Normal().values.method;
            original.record = function.Normal().values.record;
            original.capture_mode = function.Normal().values.capture_mode;
            original.graph = raw;
            original.modules = Take<ModuleGuards, ModuleGuardError>(
                BuildModuleGuards(function.Normal().input, raw, allowance));
            Account(original.modules);
            normal_aliases =
                Take<ModuleAliases, ModuleAliasFailure>(BindModuleAliases(
                    file_, header_, index_, function.Normal().input, original,
                    *modules_, module_owner_, {first_name}, left_,
                    ModuleAccess::kMutable));
            std::vector<std::uint8_t> moved;
            Reserve(moved, raw.ops.size());
            moved.resize(raw.ops.size());
            for (const auto& e : expression_defaults->Operations()) {
              Step(1);
              moved[e.operation.value] = 1;
            }
            Reserve(normal_aliases->signature_evaluations,
                    normal_aliases->evaluations.size());
            auto out = normal_aliases->evaluations.begin();
            for (const auto& e : normal_aliases->evaluations) {
              Step(1);
              if (moved[e.pair.read.value])
                normal_aliases->signature_evaluations.push_back(e);
              else
                *out++ = e;
            }
            normal_aliases->evaluations.erase(
                out, normal_aliases->evaluations.end());
            normal_aliases->revision = graph.revision;
            normal_aliases->cfg_revision = graph.cfg_revision;
          } else {
            normal_aliases =
                Take<ModuleAliases, ModuleAliasFailure>(BindModuleAliases(
                    file_, header_, index_, function.Normal().input,
                    function.Normal().values, *modules_, module_owner_,
                    {first_name}, left_, ModuleAccess::kMutable));
          }
          Account(*normal_aliases); aliases = &*normal_aliases;
        }
        Require(aliases && aliases->record == modules_->record() && aliases->owner == module_owner_ &&
            aliases->first_name.value <= first_name, FamilyTreeError::kModules);
        Require(aliases->names.size() <= std::numeric_limits<std::uint32_t>::max() - syntax.syntax.names.size(),
            FamilyTreeError::kResourceLimit);
        Reserve(syntax.syntax.names, syntax.syntax.names.size() + aliases->names.size());
        // Keep aliases unchanged for independent actual-tree verification.
        for (const auto& name : aliases->names) {
          Step(name.size()); Admit(name.size() + 1, sizeof(char16_t));
          syntax.syntax.names.push_back(name);
          Admit(syntax.syntax.names.back().capacity() - name.size(), sizeof(char16_t));
        }
        Reserve(syntax.syntax.modules, aliases->aliases.size());
        for (auto alias : aliases->aliases) {
          Step(1); alias.name.value += first_name - aliases->first_name.value;
          syntax.syntax.modules.push_back(alias);
        }
      }
      // A phased module entry initializes its own record bindings. Mirror the
      // record first-store adapter: the first store of each slot in the root
      // statement sequence declares it; every other store must be dominated by
      // that declaration. Ordinary members only ever assign.
      std::vector<std::uint8_t> declares;
      if (aliases && phase && i == 0 && context.IsModuleEntry()) declares = EntryDeclarations(*phase, graph, *aliases);
      if (aliases) for (const auto& write : aliases->writes) {
        Step(1); Require(write.operation.value < syntax.operations.size() && !write.binding.initialize,
            FamilyTreeError::kModules);
        auto binding = write.binding;
        binding.initialize = !declares.empty() && declares[write.operation.value];
        syntax.operations[write.operation.value] = binding;
      }
      if (phase && globals && !globals->sendable_module_bindings.empty() && family.sendable_slots &&
          phase->Record() == family.sendable_slots->record) {
        if (!context.IsModuleEntry())
          BindSendableModuleReads(*phase, graph, globals->sendable_module_bindings, syntax, context);
        else if (const auto& storage = family.sendable_slots->readers->functions)
          BindSendableModuleFunctions(graph, storage, globals->sendable_module_bindings, syntax);
      }
      if(!class_plans.creators.empty() && class_plans.creators[i])
        for(const auto& task:class_plans.creators[i]->tasks){
          Step(1);Require(task.operation.value<syntax.operations.size(),FamilyTreeError::kContext);
          syntax.operations[task.operation.value]=task.tree;
        }
      syntaxes_[i] = std::move(syntax);
      timing.Finish();
    }
    ReferenceNames(family, entry.has_value(), class_plans.references);
    Reserve(receiver_cells_, family.members.size()); receiver_cells_.resize(family.members.size());
    Reserve(receiver_scopes_, family.members.size()); receiver_scopes_.resize(family.members.size());
    std::vector<CapturedReceiverIdentity> receiver_captures;
    // External requests were collected before the creator AST was frozen. The
    // checked creator declaration, not preparation alone, discharges them here.
    std::vector<std::vector<DeferredCellInitialization>> deferred;
    Reserve(deferred, family.members.size()); deferred.resize(family.members.size());
    if (family.root_capture && !family.root_capture->deferred.empty()) {
      std::optional<std::size_t> rejected;
      auto checked = VerifyDeferredCaptureTree(*family.root_capture, external->source.tree, left_, &rejected);
      if (const auto* error = std::get_if<CaptureTreeError>(&checked)) {
        if (*error == CaptureTreeError::kResourceLimit) Fail(FamilyTreeError::kResourceLimit);
        if (*error == CaptureTreeError::kWorkLimit) Fail(FamilyTreeError::kWorkLimit);
        auto failure = FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kDeferredCell};
        failure.deferred = DescribeDeferredFailure(
            DeferredCellError::kExternalRoot, external->creator.Graph(),
            external->storage ? &external->storage->cells
                              : external->creator.Cells(),
            *family.root_capture,
            rejected ? &family.root_capture->deferred[*rejected] : nullptr,
            family.members.front().function.Capture().Input().Captures());
        failure.method = failure.deferred->creator;
        throw failure;
      }
      Step(std::get<std::uint64_t>(checked));
    }
    std::vector<std::size_t> counts;
    Reserve(counts, family.members.size()); counts.resize(family.members.size());
    for (std::size_t i = 1; i < family.members.size(); ++i) {
      Step(1);
      const auto& member = family.members[i];
      if (!member.incoming || member.incoming->cells.deferred.empty()) continue;
      const auto parent = member.incoming->parent.value;
      if (!(parent < i)) DeferredFailure(family, parent, DeferredCellError::kBinding, &member.incoming->cells.deferred.front());
      counts[parent] += member.incoming->cells.deferred.size();
    }
    // Class bodies created by a member capture its cells the same way (e.g.
    // methods reading the class's own binding, stored after creation); the
    // creator declares those cells, exactly as the record root does.
    const auto class_captures = [&](std::size_t i, const auto& visit) {
      if (class_plans.creators.empty() || !class_plans.creators[i]) return;
      for (const auto& task : class_plans.creators[i]->tasks) {
        if (!task.preparation) continue;
        if (const auto* shared = task.preparation->shared_members)
          if (const auto& capture = shared->initializer_family.root_capture) visit(*capture);
        for (const auto& body : task.preparation->MemberBodies())
          if (const auto* prepared = std::get_if<FamilyPreparation>(&body))
            if (const auto* captures = prepared->RootCapture()) visit(*captures);
      }
    };
    for (std::size_t i = 0; i < family.members.size(); ++i)
      class_captures(i, [&](const CaptureCells& captures) { Step(1); counts[i] += captures.deferred.size(); });
    const auto defer = [&](std::size_t parent, const DeferredCellInitialization& request) {
      Step(1);
      if (!CarriedDeferredCandidate(family, parent, request))
        deferred[parent].push_back(request);
    };
    // Reserve once per parent, then fill: linear in the total demand.
    for (std::size_t i = 0; i < family.members.size(); ++i) {
      Step(1); if (counts[i]) Reserve(deferred[i], counts[i]);
    }
    for (std::size_t i = 1; i < family.members.size(); ++i) {
      const auto& member = family.members[i];
      if (!member.incoming) continue;
      for (const auto& cell : member.incoming->cells.deferred)
        defer(member.incoming->parent.value, cell);
    }
    for (std::size_t i = 0; i < family.members.size(); ++i)
      class_captures(i, [&](const CaptureCells& captures) {
        for (const auto& cell : captures.deferred) defer(i, cell);
      });
    std::vector<std::vector<CellId>> guarded_slots;
    const auto gather_guarded = [&](std::size_t parent, const CaptureCells& capture) {
      Step(1);
      if (capture.guarded_slots.empty()) return;
      Require(IsModuleFamilyDestination(family.destination) && parent < family.members.size() &&
          family.members[parent].function.Phase(), FamilyTreeError::kContext);
      if (guarded_slots.empty()) {
        Reserve(guarded_slots, family.members.size());
        guarded_slots.resize(family.members.size());
      }
      auto& slots = guarded_slots[parent];
      Require(capture.guarded_slots.size() <= slots.max_size() - slots.size(), FamilyTreeError::kResourceLimit);
      const auto total = slots.size() + capture.guarded_slots.size();
      if (total > slots.capacity()) {
        const auto capacity = slots.capacity();
        const auto doubled = capacity <= slots.max_size() / 2 ? capacity * 2 : slots.max_size();
        Reserve(slots, std::max(total, doubled));
        left_.bytes += capacity * sizeof(CellId);
      }
      Step(capture.guarded_slots.size());
      slots.insert(slots.end(), capture.guarded_slots.begin(), capture.guarded_slots.end());
    };
    for (const auto& member : family.members)
      if (member.incoming) gather_guarded(member.incoming->parent.value, member.incoming->cells);
    for (std::size_t i = 0; i < family.members.size(); ++i)
      class_captures(i, [&](const CaptureCells& capture) { gather_guarded(i, capture); });
    for (auto& slots : guarded_slots) {
      Step(1);
      std::sort(slots.begin(), slots.end(), [&](auto a, auto b) { Step(1); return a < b; });
      slots.erase(std::unique(slots.begin(), slots.end(), [&](auto a, auto b) {
        Step(1); return a == b;
      }), slots.end());
    }
    Require(!entry || guarded_slots.empty() || guarded_slots.front().empty(), FamilyTreeError::kContext);
    std::vector<std::vector<std::uint8_t>> tdz;
    Reserve(tdz, family.members.size()); tdz.resize(family.members.size());
    for (std::size_t i = 0; i < family.members.size(); ++i) {
      Step(1); const auto& member = family.members[i]; const auto* cells = member.function.Cells();
      if (!cells) continue;
      Reserve(tdz[i], cells->cells.size()); tdz[i].resize(cells->cells.size());
      for (const auto& cell : deferred[i]) { Step(1); tdz[i][cell.cell.value] = 1; }
      if (i == 0 && family.root_capture) for (const auto& binding : family.root_capture->targets) {
        Step(1);
        const auto* parent = std::get_if<ParentCell>(&binding.target);
        Require(parent && binding.child.value < tdz[i].size(), FamilyTreeError::kContext);
        tdz[i][binding.child.value] = HasDeferredDeclaration(external->source.tree, parent->cell);
      }
      if (member.incoming) for (const auto& binding : member.incoming->cells.targets) {
        Step(1); const auto parent = member.incoming->parent.value;
        if (!(parent < i && binding.child.value < tdz[i].size())) DeferredFailure(family, parent, DeferredCellError::kBinding, nullptr);
        if (const auto* cell = std::get_if<ParentCell>(&binding.target)) {
          if (!(cell->cell.value < tdz[parent].size())) DeferredFailure(family, parent, DeferredCellError::kBinding, nullptr);
          tdz[i][binding.child.value] = tdz[parent][cell->cell.value];
        }
      }
    }
    std::vector<FamilyMember> trees;
    struct CaptureGap {
      FamilyId member;
      StmtId exit;
      RecoveryIssue issue;
      std::optional<ExprId> retained_exit;
    };
    std::vector<CaptureGap> capture_gaps;
    bool incomplete = false;
    bool carrying = false;
    Reserve(trees, family.members.size());
    std::optional<ClassRootWriteInput> root_writes;
    if (external && (family.root_capture || (root && root->InitializerSite())))
      root_writes.emplace(ClassRootWriteInput{
          file_, header_, *lookup_, external->creator, *root, external->source, external->storage});
    std::optional<FamilyWriteCheck> write_check;
    std::optional<FamilyWriteFailure> write_failure;
    std::vector<FamilyId> close_order;
    std::size_t next_close = 0;
    const auto fail_writes = [&](FamilyWriteFailure failure) {
      member_ = failure.member;
      if (recovery_ == RecoveryMode::kCompleteOnly) Fail(failure);
      // A later incomplete leaf can make this a draft with no write receipt.
      // Keep the original refusal for a complete family, and stop retiring.
      write_failure = failure;
      write_check.reset();
    };
    if (retire_inputs) {
      Require(!initializer, FamilyTreeError::kContext);
      Reserve(close_order, family.members.size());
      for (std::size_t i = 0; i < family.members.size(); ++i) {
        Step(1);
        close_order.push_back({static_cast<std::uint32_t>(i)});
      }
      std::sort(close_order.begin(), close_order.end(), [&](FamilyId a, FamilyId b) {
        Step(1);
        const auto end_a = subtree_end_[a.value], end_b = subtree_end_[b.value];
        return end_a != end_b ? end_a < end_b : a.value > b.value;
      });
      try {
        write_check.emplace(index_, family, trees, left_, lookup_,
                            root_writes ? &*root_writes : nullptr);
      } catch (const FamilyWriteFailure& failure) { fail_writes(failure); }
    }
    const auto check_completed = [&](std::size_t i) {
      if (!write_check) return;
      if (!trees[i].tree.recovery_issues.empty()) {
        write_check.reset();
        return;
      }
      try {
        member_ = {static_cast<std::uint32_t>(i)};
        auto& current = family.members[i].function;
        {
          MethodTiming timing(current.Method(), current.Elapsed());
          write_check->Check(member_);
          timing.Finish();
        }
        // Run after the member's construction scope has destroyed all
        // borrowed views. Descendants have now checked every edge and the
        // raw creation barriers can be discharged before releasing inputs.
        while (next_close < close_order.size() &&
               subtree_end_[close_order[next_close].value] == i + 1) {
          member_ = close_order[next_close++];
          auto& closed = family.members[member_.value].function;
          MethodTiming timing(closed.Method(), closed.Elapsed());
          write_check->Close(member_);
          timing.Finish();
          closed.RetirePrivateInput();
        }
      } catch (const FamilyWriteFailure& failure) { fail_writes(failure); }
    };
    if (entry) {
      if (!class_plans.creators.empty() && class_plans.creators.front()) {
        member_ = FileFamily::kRoot;
        Require(initializer && lookup_, FamilyTreeError::kContext);
        Require(ClassStackAvailable(), FamilyTreeError::kResourceLimit);
        const CaptureTree parent{entry->tree, entry->flow};
        auto finished = FinishDescendantClasses(
            file_, header_, index_, *lookup_, family, member_, *class_plans.creators.front(),
            globals, parent, recovery_, left_);
        if (auto* error = std::get_if<FamilyTreeFailure>(&finished)) throw *error;
        Account(std::get<CreatorClassCost>(finished));
      }
      const auto& function = family.members.front().function;
      Require((initializer || !function.Phase()) && !family.members.front().incoming && !entry->incoming &&
          entry->tree.owner == family.Owner(FileFamily::kRoot) &&
          entry->tree.identity == function.Identity() && entry->tree.method == function.Method() &&
          entry->record == function.Record(), FamilyTreeError::kContext);
      const auto creator = function.Phase() ? ClassCreator{*function.Phase()} : ClassCreator{function.Normal()};
      if (!creator.Classes().empty()) PreserveCaptureScopes(entry->tree, entry->flow, creator);
      trees.push_back(std::move(*entry));
    }
    // Per occurrence. Only a phased constructor with capture demands keeps
    // these facts beyond its own tree construction.
    std::vector<std::optional<PhasedDerivedProjection>> phased_receivers;
    for (std::size_t i = entry ? 1 : 0; i < family.members.size(); ++i) {
      if (i && retire_inputs) check_completed(i - 1);
      member_ = {static_cast<std::uint32_t>(i)};
      default_candidates_.reset();
      defaults_proved_ = false;
      if (family.members[i].function.Defaults() && family.members[i].function.Defaults()->Storage() == DefaultStorage::kCell) {
        default_candidates_ = family.members[i].function.Defaults()->Signature().Defaults().size();
        defaults_proved_ = true;
      }
      Step(1);
      auto& member = family.members[i];
      if (i != 0) {
        Require(member.context.has_value() && member.incoming.has_value(), FamilyTreeError::kContext);
      } else Require(!member.incoming && !member.context, FamilyTreeError::kContext);
      const auto& context = i ? *member.context : *root;
      auto& function = member.function;
      MethodTiming timing(function.Method(), function.Elapsed());
      MethodTiming::Checkpoint();
      auto* phase = function.Phase();
      if (!phase) {
        const auto& input = function.Normal().input;
        Require(!input.HasOwner() || input.MatchesOwner(context), FamilyTreeError::kContext);
        Require(input.Proof().receiver == analysis::FrameReceiver::kUnknown || input.MatchesOwner(context), FamilyTreeError::kContext);
      } else Require(lookup_ && phase->MatchesOwner(context), FamilyTreeError::kContext);
      const auto& graph = function.Graph();
      const analysis::ScopedValueUseTopology value_uses(graph);
      const bool has_carried_topology = graph.environment_renewal && graph.environment_renewal->CarriedTopology();
      Require(!has_carried_topology || IsModuleFamilyDestination(family.destination),
          FamilyTreeError::kContext);
      carrying |= has_carried_topology;
      Require(context.Identity() == function.Identity() && context.Target() == function.Method(), FamilyTreeError::kContext);
      // The family retains the admitted tree and its correspondence. The
      // member's original syntax inputs and control/alias plans die here.
      struct MemberCharge {
        std::size_t& available;
        std::size_t bytes = 0;
        ~MemberCharge() { available += bytes; }
      } inputs_charge{left_.bytes, syntaxes_[i].allocated_bytes};
      MemberCharge effect_order_charge{left_.bytes};
      std::optional<ScopedEffectOrder> effect_order;
      if (phase) KeepEffectOrder(graph, effect_order, effect_order_charge.bytes);
      auto local_aliases = std::move(normal_aliases_[i]);
      normal_aliases_[i].reset();
      if (local_aliases) inputs_charge.bytes += local_aliases->allocated_bytes;
      auto syntax = std::move(syntaxes_[i]);
      // Pinned DEFINEFUNC copies the current function's home. Only an actual
      // arrow inherits it in source; the family checker proves receiver identity.
      if (member.incoming && IsArrowCallable(context.Callable())) {
        const auto parent = member.incoming->parent.value;
        Require(parent < trees.size(), FamilyTreeError::kParent);
        const auto* creation = context.CreationSite();
        Require(creation && creation->creator == trees[parent].tree.method &&
            creation->target == function.Method() &&
            creation->creation.home_object == analysis::HomeObjectInput::kCurrentFunction,
            FamilyTreeError::kContext);
        if (trees[parent].tree.home_object == HomeObjectBinding::kClass ||
            trees[parent].tree.home_object == HomeObjectBinding::kLexicalClass)
          syntax.syntax.home_object = HomeObjectBinding::kLexicalClass;
      }
      const ModuleAliases* aliases = phase ? phase->Phases().Modules() :
          (local_aliases ? &*local_aliases : nullptr);
      std::vector<ModuleSyntax> additional_aliases;
      if (phase && aliases && syntax.syntax.modules.size() > aliases->aliases.size()) {
        const auto additional = std::span(syntax.syntax.modules).subspan(aliases->aliases.size());
        Reserve(additional_aliases, additional.size());
        Step(additional.size());
        additional_aliases.assign(additional.begin(), additional.end());
      }
      MemberCharge availability_charge{left_.bytes};
      std::optional<analysis::PhasedAvailabilityScope> phase_availability;
      const auto ensure_availability = [&] {
        if (!phase || phase_availability) return;
        const bool guarded_member = member.object_descriptors && member.object_descriptors->projection.guarded_operands;
        phase_availability.emplace(graph, left_, guarded_member ? &phase->GuardedReads() : nullptr);
        const auto bytes = phase_availability->Bytes();
        Admit(bytes, 1);
        availability_charge.bytes = bytes;
        Step(phase_availability->Work());
      };
      std::optional<DerivedProjection> derived;
      std::optional<PhasedDerivedProjection> phased_derived;
      std::optional<DerivedCaptureInput> derived_captures;
      if (context.Callable() == CallableKind::kDerivedConstructor) {
        // Reuse the existing same-file transitive preservation proof. A child
        // write or unsupported descendant never becomes an immutable cell.
        if (lookup_) derived_captures.emplace(DerivedCaptureInput{file_, header_, index_, *lookup_});
        const auto* captures = derived_captures ? &*derived_captures : nullptr;
        if (phase) {
          ensure_availability();
          auto proof = PhasedDerivedProjection::Prove(*phase, context, left_, captures,
              function.Cells(), member.children);
          if (const auto* error = std::get_if<DerivedProjectionError>(&proof))
            throw FamilyTreeFailure{member_, *error};
          phased_derived.emplace(std::get<PhasedDerivedProjection>(std::move(proof)));
          Admit(phased_derived->AllocatedBytes(), 1);
          Step(phased_derived->Work());
        } else {
          const auto& defaults = function.Defaults();
          std::optional<analysis::DerivedConstructorError> protocol_failure;
          auto projection = ProjectDerivedConstructor(function.Normal(), context, left_, captures,
              defaults ? &*defaults : nullptr, &protocol_failure);
          if (const auto* error = std::get_if<DerivedProjectionError>(&projection)) {
            if (protocol_failure) throw FamilyTreeFailure{member_, DerivedProtocolFailure{*error, *protocol_failure}};
            throw FamilyTreeFailure{member_, *error};
          }
          derived.emplace(std::get<DerivedProjection>(std::move(projection)));
          Admit(
            sizeof(DerivedProjection) +
                derived->guards.capacity() * sizeof(analysis::OpId) +
                derived->forwarding_calls.capacity() * sizeof(analysis::OpId) +
                derived->calls.capacity() * sizeof(analysis::OpId) +
                (derived->native ? derived->native->AllocatedBytes() : 0) +
                derived->receiver_cells.capacity() * sizeof(CellId) +
                derived->receiver_initializations.capacity() *
                    sizeof(ReceiverInitialization) +
                (derived->property_receivers ? derived->property_receivers->AllocatedBytes() : 0),
            1);
        }
      }
      std::vector<analysis::OpId> lexical_receiver_checks;
      auto receiver_guards = ReceiverGuards(family, i, context.Callable(),
          derived ? &*derived : nullptr, phased_receivers, effect_order,
          effect_order_charge.bytes, lexical_receiver_checks);
      inputs_charge.bytes += lexical_receiver_checks.capacity() * sizeof(analysis::OpId);
      const auto guards = phased_derived ? phased_derived->Guards() :
          std::span<const analysis::OpId>(derived ? derived->guards : receiver_guards);
      std::optional<CheckedNormalControl> normal_control;
      if (!phase) {
        auto built = [&] {
          std::vector<ControlScopeDemand> scopes;
          if (!deferred[i].empty() && (!graph.environment_renewal || !graph.environment_renewal->CarriedTopology())) {
            Reserve(scopes, counts[i]);
            const auto retain_scope = [&](const CaptureCells& capture) {
              Step(1);
              if (capture.parent != function.Method() || capture.parent_revision != graph.revision ||
                  capture.parent_cfg != graph.cfg_revision) return;
              for (const auto& declaration : capture.deferred) {
                Step(1);
                Require(capture.creation.value < graph.ops.size() && declaration.store.value < graph.ops.size(),
                    FamilyTreeError::kContext);
                const auto created = graph.ops[capture.creation.value].block;
                const auto stored = graph.ops[declaration.store.value].block;
                if (created != stored) scopes.push_back({stored, created});
              }
            };
            for (const auto& child : member.children) {
              Step(1);
              Require(child.child.value >= family.first_owner.value, FamilyTreeError::kParent);
              const auto index = child.child.value - family.first_owner.value;
              Require(index < family.members.size(), FamilyTreeError::kParent);
              const auto& incoming = family.members[index].incoming;
              if (incoming && incoming->parent.value == i) retain_scope(incoming->cells);
            }
            class_captures(i, retain_scope);
          }
          auto checked = CheckedNormalControl::Build(graph, left_, scopes);
          left_.bytes += scopes.capacity() * sizeof(ControlScopeDemand);
          return checked;
        }();
        if (const auto* failure = std::get_if<ControlFailure>(&built)) throw FamilyTreeFailure{member_, *failure};
        if (const auto* error = std::get_if<ControlError>(&built)) throw FamilyTreeFailure{member_, *error};
        normal_control.emplace(std::get<CheckedNormalControl>(std::move(built)));
        Account(normal_control->Plan());
        inputs_charge.bytes += normal_control->Plan().allocated_bytes;
      }
      const auto& control = phase ? phase->Phases().Control() : normal_control->Plan();
      const auto module_evaluations = aliases ? std::span<const ModuleEvaluation>(aliases->evaluations) : std::span<const ModuleEvaluation>{};
      const auto bindings = member.function.Cells() ? std::span<const CellStorage>(member.function.Cells()->binding_demands) : std::span<const CellStorage>{};
      const auto entries = member.function.Cells() ? std::span<const IncomingCell>(member.function.Cells()->entry_demands) : std::span<const IncomingCell>{};
      const auto demands = member.function.Cells() ? std::span<const CellDemand>(member.function.Cells()->demands) : std::span<const CellDemand>{};
      // Preserve the phased file input's conditional write domain. The complete
      // family below still discharges every original store and capture barrier.
      std::optional<IncomingCaptureTree> incoming;
      if (member.incoming) {
        const auto parent = member.incoming->parent.value;
        Require(parent < trees.size(), FamilyTreeError::kParent);
        const auto& outer = trees[parent];
        incoming.emplace(IncomingCaptureTree{member.incoming->cells,
            {outer.tree, outer.flow, outer.carried, outer.source_carried}});
        const auto& owner = family.members[parent].function.Graph().environment_renewal;
        if (owner && owner->CarriedTopology() && !incoming->cells.deferred.empty()) {
          std::optional<std::size_t> rejected;
          const auto checked = VerifyDeferredCaptureTree(incoming->cells, incoming->parent, left_, &rejected);
          if (const auto* error = std::get_if<CaptureTreeError>(&checked)) {
            if (*error == CaptureTreeError::kResourceLimit) Fail(FamilyTreeError::kResourceLimit);
            if (*error == CaptureTreeError::kWorkLimit) Fail(FamilyTreeError::kWorkLimit);
            DeferredFailure(family, parent, DeferredCellError::kPlacement,
                rejected ? &incoming->cells.deferred[*rejected] : nullptr);
          }
          Step(std::get<std::uint64_t>(checked));
        }
      } else if (i == 0 && family.root_capture) {
        incoming.emplace(IncomingCaptureTree{*family.root_capture, external->source.tree,
            ClassCaptureAnchor{external->source.creation, *root}});
      }
      CarriedCaptures carried;
      if (incoming) {
        auto projected = ProjectCarriedCaptures(incoming->cells, incoming->parent,
            family.Owner(member_), left_, incoming->class_anchor ? &*incoming->class_anchor : nullptr);
        if (const auto* error = std::get_if<CaptureTreeError>(&projected)) {
          if (*error == CaptureTreeError::kResourceLimit) Fail(FamilyTreeError::kResourceLimit);
          if (*error == CaptureTreeError::kWorkLimit) Fail(FamilyTreeError::kWorkLimit);
          Fail(FamilyTreeError::kContext);
        }
        carried = std::get<CarriedCaptures>(std::move(projected));
        Account(carried);
        incoming->carried = carried.rows;
      }
      std::vector<CarriedCapture> source_carried;
      std::vector<CellId> carried_cells;
      const auto local_slots = guarded_slots.empty() ? std::span<const CellId>{}
          : std::span<const CellId>{guarded_slots[i]};
      std::optional<NameId> carried_value_key;
      if (incoming && !incoming->carried.empty()) {
        for (const auto& capture : incoming->carried) {
          Step(1);
          if (!PhysicalCarrier(*incoming, capture)) continue;
          Require(IsModuleFamilyDestination(family.destination), FamilyTreeError::kContext);
          carrying = true;
          if (source_carried.empty()) {
            Reserve(source_carried, incoming->carried.size());
            Reserve(carried_cells, incoming->carried.size());
          }
          source_carried.push_back(capture);
          carried_cells.push_back(capture.cell);
        }
      }
      if (!carried_cells.empty() || !local_slots.empty()) {
        // The wrapper owns this fixed array index.
        auto& names = syntax.syntax.names;
        const auto found = std::find_if(names.begin(), names.end(), [&](const auto& name) {
          Step(1); return name == u"0";
        });
        Require(names.size() < std::numeric_limits<std::uint32_t>::max(), FamilyTreeError::kResourceLimit);
        carried_value_key = NameId{static_cast<std::uint32_t>(found - names.begin())};
        if (found == names.end()) {
          if (names.size() == names.capacity()) {
            Reserve(names, names.size() + 1);
            Step(names.size());
          }
          const auto& key = names.emplace_back(u"0");
          Admit(key.capacity() + 1, sizeof(char16_t));
        }
      }
      std::vector<analysis::GuardedRead> guarded;
      std::vector<analysis::OpId> named_guards;
      // Only the phase path retains a captured guard's original throw port.
      Require(phase || carried_cells.empty(), FamilyTreeError::kContext);
      if (phase) {
        Reserve(guarded, phase->GuardedReads().reads.size());
        std::size_t occurrence = 0;
        const auto accesses = phase->CaptureAccesses();
        const auto uses = phase->Captures();
        for (const auto& pair : phase->GuardedReads().reads) {
          Step(1);
          if (InitializerReceiverLoad(&context, graph.ops[pair.read.value]) ||
              std::holds_alternative<SendableModuleReadConstant>(syntax.operations[pair.read.value])) {
            guarded.push_back(pair);
            continue;
          }
          if (!function.Cells()) continue;
          const analysis::InstructionId site{graph.origins[graph.ops[pair.read.value].origin.value].site.value};
          while (occurrence < accesses.size() && accesses[occurrence].instruction < site) { Step(1); ++occurrence; }
          const auto cell = function.Cells()->operations[pair.read.value];
          if (occurrence >= accesses.size() || accesses[occurrence].instruction != site || !cell) continue;
          const bool explicit_guard = std::binary_search(carried_cells.begin(), carried_cells.end(), *cell,
              [&](CellId left, CellId right) { Step(1); return left < right; });
          if (explicit_guard) {
            // A private wrapper has no native TDZ. Even kSourceAccess, which
            // previously used a native lexical guard, needs the raw checked
            // read's own exception here.
            if (named_guards.empty()) Reserve(named_guards, phase->GuardedReads().reads.size());
            named_guards.push_back(pair.guard);
            guarded.push_back(pair);
          } else if (uses[occurrence].domain == analysis::CaptureDomain::kGuarded && tdz[i][cell->value]) {
            guarded.push_back(pair);
          }
        }
      }
      if (!named_guards.empty()) {
        std::sort(named_guards.begin(), named_guards.end(),
            [&](analysis::OpId left, analysis::OpId right) { Step(1); return left < right; });
        auto resolved = ResolveNamedTdzConstants(file_, header_, index_, function.Method(), graph,
            named_guards, syntax.operations, syntax.syntax.texts, left_);
        if (const auto* error = std::get_if<TreeConstantError>(&resolved)) Fail(SyntaxResolutionFailure{*error});
        if (const auto* error = std::get_if<abc::MetadataError>(&resolved)) Fail(SyntaxResolutionFailure{*error});
        Account(std::get<NamedTdzConstantCost>(resolved));
      }
      std::optional<ClassPrototypeReads> named_prototypes;
      bool property_naming = false;
      if (!phase) for (const auto& op : graph.ops) {
        Step(1); const auto* own = std::get_if<analysis::ValueOwnWrite>(&op.operation);
        property_naming |= op.life == analysis::ValueLife::kLive && own &&
            own->name_setting == analysis::PropertyNameSetting::kPropertyKey;
      }
      if (property_naming) {
        auto found = FindClassPrototypeReads(graph, left_);
        if (const auto* error = std::get_if<ClassPrototypeError>(&found)) {
          if (*error == ClassPrototypeError::kResourceLimit) Fail(FamilyTreeError::kResourceLimit);
          if (*error == ClassPrototypeError::kWorkLimit) Fail(FamilyTreeError::kWorkLimit);
          Fail(FamilyTreeError::kContext);
        }
        named_prototypes.emplace(std::get<ClassPrototypeReads>(std::move(found)));
        Account(*named_prototypes);
        std::erase_if(named_prototypes->reads, [&](const auto& site) {
          Step(1); return !HasClassPrototypeKey(site, syntax.View(), syntax.syntax.names, syntax.syntax.texts);
        });
      }
      const auto object_definitions = member.object_descriptors ?
          std::span<const MemberDefinitionSite>(member.object_descriptors->sites) :
          std::span<const MemberDefinitionSite>{};
      auto for_of=phase?phase->Phases().ForOfInput():std::optional<ForOfEvaluationInput>{};
      std::optional<DefaultFunctions> default_functions;
      std::span<const FunctionBinding> body_functions = member.children;
      if (function.Defaults() && !function.Defaults()->SignatureCreations().empty()) {
        default_functions.emplace(Take<DefaultFunctions, DefaultSignatureError>(
            PartitionDefaultFunctions(*function.Defaults(), member.children, left_)));
        Account(*default_functions);
        Step(Take<std::uint64_t, DefaultSignatureError>(VerifyDefaultFunctions(
            *function.Defaults(), member.children, *default_functions, left_)));
        body_functions = default_functions->body;
      }
      // Rebind has fixed ordinary and signature demands. Prepared classes
      // contribute their external demands before syntax is constructed.
      const auto cell_coverage = !has_descendant_classes || recovery_ == RecoveryMode::kCompleteOnly
          ? EvaluationPlan::CellCoverage::kFamily : EvaluationPlan::CellCoverage::kAccesses;
      const auto class_storage = i == 0 && context.IsModuleEntry() && globals &&
          IsModuleFamilyDestination(globals->family_destination)
          ? ClassStorageSource::kModulePrologue : ClassStorageSource::kExplicit;
      auto host_operations = AvailableHostOperations(globals);
      const auto required_receivers = phase ? phase->Phases().InvocationReceiverUses() : ReceiverUses::kMemberReference;
      auto receiver_uses = SelectReceiverUses(host_operations, required_receivers);
      ensure_availability();
      using EvaluationResult = std::variant<CheckedPhasedEvaluation, CheckedNormalEvaluation, EvaluationFailure>;
      const auto evaluation_result = [](auto built) {
        return std::visit([](auto& value) -> EvaluationResult { return std::move(value); }, built);
      };
      // Destroy the evaluation before its temporary charge is refunded.
      MemberCharge evaluation_charge{left_.bytes};
      // Captured loop cells can grow the name table, and draft retries
      // restore moved syntax. Borrow the current storage for each solve.
      const auto array_source = [&] {
        return ArraySourceInput{context.Identity().contract, syntax.View(), syntax.syntax.names};
      };
      const auto build_phased_evaluation = [&] {
        return CheckedPhasedEvaluation::Build(graph, left_,
            i == 0 && !family.root_capture
                ? IncomingCells::kReject
                : IncomingCells::kConditional,
            body_functions, module_evaluations,
            demands, phase->Phases().Classes().initializers,
            phase->Locals().writes,
            array_source(), guarded,
            for_of ? &*for_of : nullptr,
            phase->SelfOrder(),
            phase->Phases().Classes().definitions, deferred[i], object_definitions, guards,
            PhaseSelectionDomain{phase->Phases().ExceptionControlPlan(), phase->Phases().GeneratorInvocationEnd()},
            cell_coverage, receiver_uses,
            &phase->Phases().ExceptionLayout(), phase->Phases().SendableEnvironments(), class_storage,
            phased_derived ? phased_derived->Native() : nullptr, lexical_receiver_checks, entries);
      };
      const auto build_evaluation = [&] {
        if (phase) return evaluation_result(build_phased_evaluation());
        const ScopedNormalPlans selection_control(nullptr, &*normal_control);
        return evaluation_result(CheckedNormalEvaluation::Build(
            graph, left_,
            i == 0 && !family.root_capture ? IncomingCells::kReject : IncomingCells::kConditional,
            body_functions, module_evaluations, demands,
            function.Normal().values.initializers.calls,
            analysis::ClosureWrites::kLanguage,
            function.Normal().values.definitions.sites, guards, entries,
            function.Normal().self_order ? &*function.Normal().self_order : nullptr,
            named_prototypes ? std::span<const ClassPrototypeRead>(named_prototypes->reads)
                             : std::span<const ClassPrototypeRead>{},
            array_source(),
            derived && derived->native ? &*derived->native : nullptr, deferred[i], object_definitions, bindings,
            cell_coverage, receiver_uses, EvaluationClassInput{}, lexical_receiver_checks));
      };
      auto evaluated = [&]() -> EvaluationResult {
        auto attempted = build_evaluation();
        MethodTiming::Checkpoint();
        const auto* refused = std::get_if<EvaluationFailure>(&attempted);
        if (!refused || receiver_uses == required_receivers ||
            refused->evaluation.input_check != EvaluationInputCheck::kArrayOperandNesting ||
            !refused->evaluation.use || refused->evaluation.use->value >= graph.uses.size()) return attempted;
        const auto role = graph.uses[refused->evaluation.use->value].role;
        if (role != analysis::OperandRole::kBase && role != analysis::OperandRole::kReceiver) return attempted;
        // A hosted call keeps both receiver wires. The native member proof
        // can consume a late receiver once inside the array's operand. Only
        // the verified native plan can publish this method. A neighbor that
        // needs raw iteration keeps its host binding.
        receiver_uses = required_receivers;
        auto native = build_evaluation();
        MethodTiming::Checkpoint();
        if (!std::holds_alternative<EvaluationFailure>(native)) {
          host_operations.Remove(HostOperation::kCallReceiver);
          return native;
        }
        if (const auto& failed = std::get<EvaluationFailure>(native);
            failed.kind == EvaluationError::kWorkLimit || failed.kind == EvaluationError::kResourceLimit)
          return native;
        return attempted;
      }();
      if(auto* error=std::get_if<EvaluationFailure>(&evaluated);error&&error->evaluation.concurrent&&context.Concurrent()) {
        const auto detail=*error->evaluation.concurrent;auto located=context.Concurrent()->location;
        located.kind=detail.kind;located.operation=detail.operation;located.returned=detail.returned;located.use=detail.use;located.pc=detail.pc;located.working_pc=detail.working_pc;
        error->evaluation.concurrent=located;error->evaluation.location.method=context.Target();
      }
      if (const auto* error = std::get_if<EvaluationFailure>(&evaluated)) Fail(*error);
      const auto* normal = std::get_if<CheckedNormalEvaluation>(&evaluated);
      auto* checked_phased = std::get_if<CheckedPhasedEvaluation>(&evaluated);
      const auto& evaluation = normal ? normal->Plan() : checked_phased->Plan();
      std::optional<ScopedNormalPlans> normal_plans;
      std::optional<ScopedPhasedEvaluationCheck> phased_check;
      if (normal) normal_plans.emplace(normal, &*normal_control);
      else phased_check.emplace(*checked_phased, for_of ? &*for_of : nullptr);
      Account(evaluation);
      evaluation_charge.bytes = evaluation.allocated_bytes;
      const auto admitted_environments = [&] {
        return evaluation.cells ? evaluation.cells->environments.get() : nullptr;
      };
      const auto verify_deferred = [&] {
        if (!deferred[i].empty()) {
          if (!evaluation.cells)
            DeferredFailure(family, i, DeferredCellError::kBinding, &deferred[i].front());
          for (const auto& declaration : deferred[i]) {
            Step(1);
            if (declaration.cell.value >= evaluation.cells->deferred.size() ||
                evaluation.cells->deferred[declaration.cell.value] != declaration.store)
              DeferredFailure(family, i, DeferredCellError::kPlacement, &declaration);
          }
          const auto verified = VerifyDeferredCells(graph, *evaluation.cells, left_);
          if (!verified) DeferredFailure(family, i, DeferredCellError::kPlacement, &deferred[i].front());
          Step(*verified);
        }
      };
      verify_deferred();
      if (incoming && ((external && external->class_inner) || initializer) && function.Cells()) {
        TreeCheckBudget q(left_);
        const auto& defaults = function.Defaults();
        auto selected = ClassInnerScopeProof::Select(
            initializer ? trees.front().tree.class_scope : external->class_inner,
            initializer ? 0 : external->class_family, static_cast<std::uint32_t>(i), graph, q,
            &evaluation, defaults ? &*defaults : nullptr);
        if (const auto* error = std::get_if<TreeStructureError>(&selected)) {
          if (*error == TreeStructureError::kResourceLimit) Fail(FamilyTreeError::kResourceLimit);
          if (*error == TreeStructureError::kWorkLimit) Fail(FamilyTreeError::kWorkLimit);
          Fail(FamilyTreeError::kContext);
        }
        incoming->class_inner = std::get<std::shared_ptr<const ClassInnerScopeProof>>(std::move(selected));
        incoming->class_name = initializer ? initializer->name : external->class_name;
        Admit(q.Bytes(), 1); Step(q.Work());
      }
      auto constants = syntax.View();
      if (sendable_class && sendable_entries[i]) {
        TreeCheckBudget q(left_);
        auto scope = ClassInnerScopeProof::SelectSendable(*sendable_class, function, *sendable_entries[i], q);
        if (const auto* error = std::get_if<TreeStructureError>(&scope)) {
          if (*error == TreeStructureError::kWorkLimit) Fail(FamilyTreeError::kWorkLimit);
          if (*error == TreeStructureError::kResourceLimit) Fail(FamilyTreeError::kResourceLimit);
          Fail(FamilyTreeError::kContext);
        }
        constants.sendable_class_scope = std::get<std::shared_ptr<const ClassInnerScopeProof>>(std::move(scope));
        constants.sendable_class_name = sendable_class_name;
        Admit(q.Bytes(), 1); Step(q.Work());
      }
      constants.host_operations = host_operations;
      constants.destination = family.destination;
      if (carried_value_key) constants.carried_cells.emplace(CarriedExpressionCells{
          family.Owner(member_), graph.revision, graph.cfg_revision,
          carried_cells, *carried_value_key, source_carried, local_slots});
      const NameReservations reserved{references_, family.Owner(member_), subtree_end_[i] - i,
          class_plans.ambient_names ? std::span<const std::u16string>{*class_plans.ambient_names}
                                    : std::span<const std::u16string>{}};
      constants.name_reservations = &reserved;
      constants.receiver_guards = guards;
      constants.lexical_receiver_checks = lexical_receiver_checks;
      if (context.InitializerSite() && context.InitializerSite()->sendable_receiver)
        constants.invocation_owner = &context;
      if (phase) {
        constants.class_creator = *phase;
        if (incoming) constants.incoming_capture_cells = &incoming->cells;
      }
      if (derived && derived->native) {
        constants.derived_protocol = &*derived->native;
        constants.invocation_owner = &context;
        constants.forwarding_captures =
            derived_captures ? &*derived_captures : nullptr;
      }
      if (phased_derived) {
        constants.phased_derived = &*phased_derived;
        constants.derived_protocol = phased_derived->Native();
      }
      if (derived) {
        constants.derived_constructor = &function.Normal();
        if (derived->property_receivers) constants.derived_property_receivers = &*derived->property_receivers;
        if (const auto& defaults = function.Defaults()) constants.derived_defaults = &*defaults;
      }
      if (derived && derived->form == DerivedConstructorForm::kImplicit) constants.implicit_constructor = &function.Normal();
      if ((derived && derived->form == DerivedConstructorForm::kInvocationRest) ||
          (phased_derived && phased_derived->Form() == DerivedConstructorForm::kInvocationRest)) {
        if (function.Defaults()) throw FamilyTreeFailure{member_, DerivedProjectionError::kForwardingParameters};
        syntax.syntax.parameter_form = ParameterForm::kInvocationRest;
        constants.invocation_owner = &context;
        constants.forwarding_captures = derived_captures ? &*derived_captures : nullptr;
      }
      const bool prepares_classes = !class_plans.creators.empty() && class_plans.creators[i].has_value();
      const bool defer_iteration_check = phase && prepares_classes &&
          ((evaluation.for_of && !evaluation.for_of->identity.loops.empty()) ||
           (evaluation.for_in && !evaluation.for_in->loops.empty()));
      auto constructed = [&]() -> ConstructedFunction {
        if (phase) {
          const auto build_draft = [&](FunctionSyntax* failed) {
            return BuildExceptionFunctionDraft(graph, phase->TreeInput(),
                evaluation, std::move(syntax.syntax), constants, left_, incoming ? &*incoming : nullptr,
                failed, admitted_environments(),
                defer_iteration_check ? InitialIterationCheck::kAfterDescendantClasses : InitialIterationCheck::kInDraft);
          };
          auto result = build_draft(&syntax.syntax);
          if (const auto* failure = std::get_if<FunctionTreeFailure>(&result);
              failure && failure->cell_scope_escape && !for_of) {
            MemberCharge capture_charge{left_.bytes};
            const auto scope = std::visit([&](const auto& escape) -> LexicalScopeDemand {
              using Escape = std::decay_t<decltype(escape)>;
              if constexpr (std::is_same_v<Escape, DeferredCaptureScopeEscape>) {
                const auto bytes = escape.captures.capacity() * sizeof(analysis::WorkBlockId);
                Admit(bytes, 1);
                capture_charge.bytes = bytes;
                return ForwardCaptureScopeDemand{graph.ops[escape.declaration.value].block, escape.captures};
              } else {
                return ControlLoopScopeDemand{escape.loop_header, graph.ops[escape.access.value].block};
              }
            }, *failure->cell_scope_escape);
            auto budget = left_;
            if (failure->work <= budget.work) {
              budget.work -= failure->work;
              MethodTiming::Checkpoint();
              const auto before = phase->Phases().AllocatedBytes();
              const auto retried = phase->RetryLexicalScope(scope, budget);
              if (const auto* work = std::get_if<std::uint64_t>(&retried)) {
                Step(failure->work); Step(*work);
                Admit(phase->Phases().AllocatedBytes() - before, 1);
                phased_check.reset();
                auto replacement = Take<CheckedPhasedEvaluation, EvaluationFailure>(build_phased_evaluation());
                Account(replacement.Plan());
                *checked_phased = std::move(replacement);
                phased_check.emplace(*checked_phased, nullptr);
                left_.bytes += evaluation_charge.bytes;
                evaluation_charge.bytes = evaluation.allocated_bytes;
                verify_deferred();
                result = build_draft(nullptr);
              }
            }
          }
          if (const auto* failure = std::get_if<FunctionTreeFailure>(&result);
              failure && failure->tree && failure->tree->census &&
              failure->tree->census->kind == TreeCensusError::kOrphanExpression) {
            // A census failure never authorizes deletion. The control owner must
            // first prove that its certified exhaustion suffix was misplaced.
            Admit(failure->allocated_bytes,1); Step(failure->work);
            phased_check.reset();
            const auto before = phase->Phases().AllocatedBytes();
            auto retried = phase->RetryIteratorContinuation(*failure->tree->census,left_);
            if (const auto* error = std::get_if<ForOfPlacementFailure>(&retried)) {
              if (error->kind != ForOfPlacementError::kActivation) {
                auto rejected = *failure; rejected.placement = *error;
                if (error->kind == ForOfPlacementError::kResourceLimit) rejected.kind = FunctionTreeError::kResourceLimit;
                if (error->kind == ForOfPlacementError::kWorkLimit) rejected.kind = FunctionTreeError::kWorkLimit;
                throw FamilyTreeFailure{member_,rejected};
              }
            } else {
              Admit(phase->Phases().AllocatedBytes()-before,1); Step(std::get<std::uint64_t>(retried));
              for_of.reset();
              if (auto fresh = phase->Phases().ForOfInput()) for_of.emplace(*fresh);
              auto rebuilt = CheckedPhasedEvaluation::Build(graph,left_,
                  i == 0 && !family.root_capture ? IncomingCells::kReject : IncomingCells::kConditional,
                  body_functions,module_evaluations,demands,std::span<const ClassInitializerCall>{},
                  phase->Locals().writes,array_source(),guarded,
                  for_of ? &*for_of : nullptr, nullptr, std::span<const ClassDefinitionSite>{},
                  deferred[i], std::span<const MemberDefinitionSite>{}, guards,
                  PhaseSelectionDomain{phase->Phases().ExceptionControlPlan(), phase->Phases().GeneratorInvocationEnd()},
                  EvaluationPlan::CellCoverage::kAccesses, receiver_uses,
                  &phase->Phases().ExceptionLayout(), phase->Phases().SendableEnvironments(), class_storage,
                  nullptr, lexical_receiver_checks, entries);
              auto replacement = Take<CheckedPhasedEvaluation, EvaluationFailure>(std::move(rebuilt));
              Account(replacement.Plan());
              *checked_phased = std::move(replacement);
              phased_check.emplace(*checked_phased, for_of ? &*for_of : nullptr);
              left_.bytes += evaluation_charge.bytes;
              evaluation_charge.bytes = evaluation.allocated_bytes;
              verify_deferred();
              // Names and captures return from the rejected draft intact.
              result = build_draft(nullptr);
            }
          }
          auto draft = Take<ExceptionFunctionDraft,FunctionTreeFailure>(std::move(result));
          return {std::move(draft.tree), draft.allocated_bytes, draft.work,
                  std::move(draft.flow), draft.released_bytes};
        }
        return Take<ConstructedFunction, FunctionTreeFailure>(BuildFunctionTree(graph, control,
            evaluation, std::move(syntax.syntax), constants, left_, incoming ? &*incoming : nullptr,
            member.children.empty() && !family.members[i].function.Defaults() ? recovery_ : RecoveryMode::kCompleteOnly,
            admitted_environments()));
      }();
      Admit(constructed.RetainedBytes(), 1); Step(constructed.work);
      if (prepares_classes) {
        Require(constructed.flow.has_value(), FamilyTreeError::kContext);
        Require(ClassStackAvailable(), FamilyTreeError::kResourceLimit);
        const CaptureTree parent{constructed.tree, *constructed.flow, carried.rows, source_carried,
            context.IsModuleEntry()};
        auto finished=FinishDescendantClasses(file_,header_,index_,*lookup_,family,member_,*class_plans.creators[i],globals,parent,recovery_,left_);
        if(const auto* error=std::get_if<FamilyTreeFailure>(&finished))throw *error;
        Account(std::get<CreatorClassCost>(finished));
        if (evaluation.class_projection.sendable_allocation) {
          if (context.IsModuleEntry() && globals && !globals->sendable_module_bindings.empty())
            BindSendableModuleDeclarations(constructed.tree, *constructed.flow,
                globals->sendable_module_bindings, evaluation.class_projection, *class_plans.creators[i]);
          // Construction reserved the original storage effects. Now require
          // that each is provided by the actual emitted native class name.
          std::size_t native_names = 0;
          for (const auto& task : class_plans.creators[i]->tasks) {
            Step(1);
            if (task.tree && (task.tree->sendable_needs_name || task.tree->sendable_module_declaration)) ++native_names;
          }
          const auto& stores = evaluation.class_projection.sendable_stores;
          const auto* census = family.sendable_slots ? family.sendable_slots->readers.get() : nullptr;
          std::size_t native_classes = 0;
          std::optional<analysis::OpId> current;
          bool observed = false;
          for (const auto& store : stores) {
            Step(1);
            const bool read = census && store.slot.value < census->slots.size() && census->slots[store.slot.value];
            if (current == store.creation) {
              // Consecutive writes of the same class may provide one source
              // binding only when the complete module census establishes
              // that at most one of the slots can be read.
              Require(census && store.slot.value < census->slots.size() && !(observed && read),
                  FamilyTreeError::kContext);
              observed |= read;
              continue;
            }
            current = store.creation;
            observed = read;
            ++native_classes;
            const auto* definition = std::get_if<std::shared_ptr<const ClassTree>>(&constants.operations[store.creation.value]);
            Require(definition && *definition && ((*definition)->sendable_needs_name || (*definition)->sendable_module_declaration) &&
                (*definition)->BodiesPrepared(), FamilyTreeError::kContext);
          }
          Require(native_names == native_classes, FamilyTreeError::kContext);
        }
        RetireTreeProof(constructed);
        auto checked = Take<TreeSemantics, TreeSemanticError>(
            phase ? VerifyExceptionTreeSemantics(
                        graph, phase->TreeInput(),
                        evaluation, constructed.tree, constants, left_, TreeControlCheck::kFresh,
                        nullptr, nullptr, admitted_environments())
                  : VerifyTreeSemantics(graph, control, evaluation, constructed.tree, constants,
                        left_, nullptr, TreeControlCheck::kFresh, nullptr, admitted_environments()));
        Admit(checked.flow.RetainedBytes(), 1); Step(checked.work);
        constructed.flow = std::move(checked.flow);
        if (defer_iteration_check) {
          // The original tree proof is refreshed after class bodies fill their
          // capture bindings. Verify the previously deferred iterator check
          // against that same original flow before the creator can publish.
          const auto iteration = Take<TreeStorage, FunctionTreeFailure>(CheckInitialIterationRecovery(
              graph, evaluation, constructed.tree, *constructed.flow->original, left_));
          Step(iteration.work);
        }
      } else Require(!evaluation.class_projection.sendable_allocation, FamilyTreeError::kContext);
      // Naming evidence is creation-specific and must survive arena growth and
      // capture/module alias insertion. The runtime name stays creation-proven
      // even when a private self binding has a distinct synthetic spelling.
      if (context.CreationSite() && (context.ObjectDefinition() || !IsMethodCallable(context.Callable()) ||
          context.CreationSite()->property != analysis::kNoLiteralProperty)) {
        const auto name = constructed.tree.inferred_name;
        Require(name && name->value < constructed.tree.names.size(), FamilyTreeError::kContext);
        Step(context.Name().size());
        Require(constructed.tree.names[name->value] == context.Name(),
            FamilyTreeError::kContext);
      } else Require(!constructed.tree.inferred_name, FamilyTreeError::kContext);
      if (!constructed.tree.recovery_issues.empty()) {
        // The tree carries a readable omission, not whole-input flow/ABI/source
        // evidence. Keep the original file identity and do not forge those products.
        Require(member.children.empty() && !family.members[i].function.Defaults() &&
            (!member.incoming || member.incoming->cells.targets.empty()), FamilyTreeError::kContext);
        timing.Finish();
        incomplete = true;
        std::optional<CaptureCells> cells;
        if (member.incoming) cells.emplace(std::move(member.incoming->cells));
        trees.push_back({std::move(constructed.tree), {}, std::move(cells), {}, {}, function.Record()});
        continue;
      }
      if (phase && phase->ParameterDefaults()) {
        TreeCheckBudget q(left_);
        try {
          BuildPhasedDefaultSignature(phase->ParameterDefaults(), graph,
                                     constructed.tree, constants, q);
        } catch (TreeStructureError error) {
          if (error == TreeStructureError::kResourceLimit) Fail(PhasedParameterError::kResourceLimit);
          if (error == TreeStructureError::kWorkLimit) Fail(PhasedParameterError::kWorkLimit);
          Fail(PhasedParameterError::kCorrespondence);
        }
        Step(q.Work());
        RetireTreeProof(constructed);
        auto semantics = Take<TreeSemantics, TreeSemanticError>(VerifyExceptionTreeSemantics(
            graph, phase->TreeInput(), evaluation,
            constructed.tree, constants, left_, TreeControlCheck::kFresh, nullptr, nullptr,
            admitted_environments()));
        Admit(semantics.flow.RetainedBytes(), 1); Step(semantics.work);
        constructed.flow = std::move(semantics.flow);
      }
      if (family.members[i].function.Defaults()) {
        const DefaultSignatureContext capture{control, evaluation, &constants,
                                              aliases, default_functions ?
            std::span<const SignatureFunctionBinding>(default_functions->signature) :
            std::span<const SignatureFunctionBinding>{}};
        RetireTreeProof(constructed);
        auto signature = Take<DefaultSignatureProof, DefaultSignatureError>(
            BuildDefaultSignature(*family.members[i].function.Defaults(), constructed.tree, left_, &capture));
        Step(signature.work);
        auto semantics = Take<TreeSemantics, TreeSemanticError>(VerifyTreeSemantics(
            graph, control, evaluation, constructed.tree, constants, left_, nullptr,
            TreeControlCheck::kFresh, nullptr, admitted_environments()));
        Admit(semantics.flow.RetainedBytes(), 1); Step(semantics.work);
        constructed.flow = std::move(semantics.flow);
        if(family.members[i].function.Defaults()->CellParameters()) {
          auto retained=Take<DefaultSignatureProof,DefaultSignatureError>(RetainParameterDefaults(
              *family.members[i].function.Defaults(),constructed.tree,*constructed.flow,capture,left_));
          Account(retained);
        }
      }
      // No tree mutation follows the final semantic check. Reuse its actual
      // correspondence; a default-signature rewrite above replaces the proof.
      Require(constructed.flow.has_value(), FamilyTreeError::kContext);
      phase_availability.reset();
      left_.bytes += std::exchange(availability_charge.bytes, 0);
      auto flow = std::move(*constructed.flow);
      const auto* prefix = phase ? nullptr : function.Normal().record_prefix_gap.get();
      const auto* phased_gap = phase ? phase->CaptureGap() : nullptr;
      if (phased_gap || (prefix && prefix->kind == PrefixGapKind::kCaptureSlot)) {
        const bool module_class_gap = phased_gap &&
            (phased_gap->kind == PhasedCaptureGapKind::kModuleChain ||
             phased_gap->kind == PhasedCaptureGapKind::kFrameSelection) &&
            i == 0 && context.ClassContext() && !context.ClassContext()->Constructor();
        const auto require_gap = [&](bool valid) {
          if (valid) return;
          if (module_class_gap) {
            FunctionTreeFailure failure{FunctionTreeError::kSemantics};
            failure.tree = TreeFailureEvidence{TreeObligation::kSemantics,
                TreeLocation{.method = context.Target(), .pc = phased_gap->pc, .working_pc = phased_gap->working_pc}};
            Fail(std::move(failure));
          }
          Fail(FamilyTreeError::kContext);
        };
        require_gap((entry || recovery_ == RecoveryMode::kAllowPartial) &&
            (member.incoming || module_class_gap) && (phased_gap || member.children.empty()) &&
            !function.Defaults() &&
            (!constructed.tree.class_scope || module_class_gap));
        const auto pc = phased_gap ? phased_gap->pc : prefix->begin;
        std::optional<StmtId> exit;
        std::optional<ExprId> retained_exit;
        for (const auto& placement : constructed.tree.operations) {
          Step(1);
          const auto* statement = std::get_if<StmtId>(&placement.node);
          if (!statement) continue;
          const auto& node = constructed.tree.statements[statement->value];
          const auto* origin = std::get_if<OriginalSite>(&constructed.tree.origins[node.origin.value]);
          if (!origin || origin->original.value_or(origin->pc) != pc ||
              (phased_gap && origin->pc != phased_gap->working_pc)) continue;
          const auto* returned = std::get_if<ReturnStmt>(&node.statement);
          require_gap(returned && returned->value && !exit && flow.statements[placement.operation.value] == *statement &&
              flow.expressions[placement.operation.value] == returned->value &&
              returned->value->value < constructed.tree.expressions.size() &&
              (phased_gap || returned->value->value + 1 == constructed.tree.expressions.size()));
          const auto& value = constructed.tree.expressions[returned->value->value];
          const auto* literal = std::get_if<TreeLiteral>(&value.expression);
          require_gap(literal && std::holds_alternative<UndefinedLiteral>(*literal));
          if (phased_gap) retained_exit = returned->value;
          exit = *statement;
        }
        require_gap(exit.has_value());
        if (capture_gaps.size() == capture_gaps.capacity())
          Reserve(capture_gaps, capture_gaps.capacity() * 2 + 1);
        capture_gaps.push_back({member_, *exit, {RecoveryReason::kUnresolvedBinding, pc,
            prefix ? std::optional{prefix->end} : std::nullopt,
            phased_gap ? phased_gap->slot_range : std::nullopt}, retained_exit});
      }
      if (phased_derived && !member.children.empty()) {
        if (phased_receivers.empty()) {
          Reserve(phased_receivers, family.members.size());
          phased_receivers.resize(family.members.size());
        }
        phased_receivers[i] = std::move(phased_derived);
      }
      if (aliases) Step(Take<std::uint64_t, ModuleAliasTreeError>(
          VerifyModuleAliasTree(*aliases, evaluation, constructed.tree, left_, additional_aliases)));
      const RestAbiInput rest_input{phase ? phase->OriginalBody() : function.Body(),
          phase ? phase->Phases().CellEnvironments() :
          (function.Normal().values.environments ? &*function.Normal().values.environments : nullptr),
          phase ? &phase->GuardedReads() : nullptr};
      auto abi_result = phase ? BuildPhasedFunctionAbi(graph, evaluation, constructed.tree,
          context.Frame(), context.Length(), left_, for_of ? &*for_of : nullptr, &rest_input, lexical_receiver_checks) :
          BuildFunctionAbi(graph, constructed.tree, context.Frame(), context.Length(), left_, &rest_input,
              &evaluation, lexical_receiver_checks);
      // Evidence only, after the original refusal. Never spend analysis budget
      // or change the plan of a successful function; never replace its first cause.
      if (const auto* error = std::get_if<FunctionAbiError>(&abi_result);
          error && *error == FunctionAbiError::kLength) {
        FamilyTreeFailure failure{member_,*error,default_candidates_,defaults_proved_};
        std::uint32_t signature =
            static_cast<std::uint32_t>(constructed.tree.parameters.size());
        for (std::uint32_t n = 0; n < constructed.tree.parameters.size(); ++n) {
          Step(1);
          const auto& parameter = constructed.tree.parameters[n];
          if (parameter.initializer || parameter.rest) {
            signature = n;
            break;
          }
        }
        failure.abi_lengths =
            FamilyTreeFailure::AbiLengths{context.Length(), signature};
        failure.method = function.Method();
        if (!phase && !function.Defaults() && function.Normal().values.cells &&
            function.Normal().values.environments) {
          auto parameters =
              BuildParameterPlan(graph, context.Frame().parameters, left_);
          if (const auto* plan = std::get_if<ParameterPlan>(&parameters)) {
            auto diagnostic_budget = left_;
            diagnostic_budget.bytes -= plan->allocated_bytes;
            diagnostic_budget.work -= plan->work;
            failure.cell_parameter_default = DiagnoseCellParameterDefaults(
                graph, *function.Normal().values.environments,
                *function.Normal().values.cells, *plan, context.Length(),
                function.Method(), diagnostic_budget);
          }
        }
        throw failure;
      }
      auto abi = Take<ConstructedAbi, FunctionAbiError>(std::move(abi_result));
      Account(abi);
      auto sources = Take<InstructionSources, InstructionSourceError>(phase ?
          BuildInstructionSources(phase->Phases(), phase->Body(), constructed.tree, left_) :
          BuildInstructionSources(function.Normal().input, graph, constructed.tree, left_,
              function.Normal().cleanup.get()));
      Admit(sources.RetainedBytes(), 1); Step(sources.work);
      std::optional<CaptureCells> cells;
      if (member.incoming) {
        const auto& proved = receiver_cells_[i];
        if (constructed.tree.home_object == HomeObjectBinding::kLexicalClass) {
          for (const auto& target : member.incoming->cells.targets) {
            Step(1);
            if (target.child.value >= proved.size() || !proved[target.child.value] ||
                proved[target.child.value]->fact != ReceiverFact::kInitialized) continue;
            Require(target.child.value < flow.cells.size() && flow.cells[target.child.value],
                FamilyTreeError::kContext);
            if (receiver_captures.size() == receiver_captures.capacity())
              Reserve(receiver_captures, receiver_captures.capacity() * 2 + 1);
            receiver_captures.push_back({constructed.tree.owner,
                *flow.cells[target.child.value], proved[target.child.value]->owner});
          }
        }
        cells.emplace(std::move(member.incoming->cells));
      }
      if (!class_plans.creators.empty() && class_plans.creators[i])
        PreserveCaptureScopes(constructed.tree, flow, phase ? ClassCreator{*phase} : ClassCreator{function.Normal()});
      if (phase) constructed.tree.conditional_binding_join = phase->Phases().ConditionalBindingJoin();
      if (constructed.tree.conditional_binding_join && external && i == family.kRoot.value &&
          VerifyTerminalCloseFrame(*constructed.tree.conditional_binding_join, flow, *external))
        constructed.tree.conditional_binding_join.reset();
      const auto certify_close_frames = [&](ClassCreator creator, const ClassCaptureParent& parent,
                                            analysis::EntryFrameCount frames) {
        TreeCheckBudget budget(left_);
        try {
          constructed.tree.close_frame_selection = ProveCloseFrameSelection(
              *phase, constructed.tree, flow, evaluation.cells ? &evaluation.cells->cells : nullptr,
              creator, parent, frames, cells ? &*cells : family.root_capture ? &*family.root_capture : nullptr,
              constructed.tree.close_frame_entry_access, budget);
        } catch (TreeStructureError failure) {
          if (failure != TreeStructureError::kWorkLimit && failure != TreeStructureError::kResourceLimit) throw;
        }
        Step(budget.Work());
        if (const auto& proof = constructed.tree.close_frame_selection) Admit(proof->RetainedBytes(), 1);
      };
      if (constructed.tree.conditional_binding_join) {
        if (external && i == family.kRoot.value) {
          const auto creator = external->creator;
          const auto& parent = external->source;
          const auto frames = parent.tree.module_entry && parent.tree.tree.method == creator.Method()
              ? creator.AsModuleEntry().EntryFramesAt(parent.creation) : analysis::EntryFrameCount{};
          certify_close_frames(creator, parent, frames);
        } else if (entry && !initializer && member.incoming && member.incoming->parent == family.kRoot &&
                   modules_ && modules_->OrdinarySynchronous(file_, function.Record())) {
          // The record loader has verified this entry. The already-bound
          // creation supplies the ordinary lexical chain of the child.
          const auto& binding = *member.incoming;
          const auto* ordinary = std::get_if<analysis::OrdinaryCapture>(&binding.creation.capture);
          const auto& parent_input = family.members.front().function;
          const auto creator = parent_input.Phase() ? ClassCreator{*parent_input.Phase()} : ClassCreator{parent_input.Normal()};
          const auto sites = creator.Graph().input.sites;
          if (ordinary && binding.site.value < sites.size() && sites[binding.site.value]) {
            const auto creation = *sites[binding.site.value];
            const auto& outer = trees.front();
            const auto frames = creator.AsModuleEntry().EntryFramesAt(creation, *ordinary);
            if (frames.coverage == analysis::EntryFrameCoverage::kModuleChain)
              certify_close_frames(creator, {{outer.tree, outer.flow, {}, {}, true}, creation}, frames);
          }
        }
      }
      PublishOrdinaryFrameApproximation(constructed.tree);
      timing.Finish();
      // All consumers of the working plan have finished. The published flow
      // keeps the exact environment owner, so transfer its charge before the
      // rest of the evaluation is refunded. A retired trial never owns it.
      if (const auto* topology = admitted_environments()) {
        Require(flow.original && flow.original->environments.get() == topology &&
            topology->allocated_bytes <= evaluation_charge.bytes, FamilyTreeError::kContext);
        evaluation_charge.bytes -= topology->allocated_bytes;
        flow.allocated_bytes += topology->allocated_bytes;
      }
      trees.push_back({std::move(constructed.tree), std::move(flow), std::move(cells),
                       std::move(abi.abi), std::move(sources), function.Record(),
                       std::move(carried.rows), std::move(source_carried)});
    }
    std::optional<FamilyWriteFacts> checked_incrementally;
    if (retire_inputs) {
      check_completed(family.members.size() - 1);
      if (write_check) {
        try {
          checked_incrementally = write_check->Finish();
        } catch (const FamilyWriteFailure& failure) { fail_writes(failure); }
      }
      write_check.reset();
      const auto bytes = close_order.capacity() * sizeof(FamilyId);
      std::vector<FamilyId>().swap(close_order);
      left_.bytes += bytes;
    }
    std::sort(receiver_captures.begin(), receiver_captures.end(), [&](const auto& a, const auto& b) {
      Step(1); return a.Key() < b.Key();
    });
    auto result = Take<ConstructedFamily, FamilyError>(BuildFunctionFamily(
        std::move(trees), family.Owner(FileFamily::kRoot), left_, receiver_captures));
    Account(result);
    result.owner_count = std::max(std::uint64_t{family.members.size()}, class_plans.owner_end > family.first_owner.value ? class_plans.owner_end-family.first_owner.value : 0);
    result.root_capture = std::move(family.root_capture);
    family.root_capture.reset();
    const auto verify_writes = [&] {
      if (write_failure) { member_ = write_failure->member; Fail(*write_failure); }
      if (checked_incrementally) {
        // The write pass sees the original creation order before a complete AST
        // exists. Verify that the independently built layout has the same owners.
        Require(result.root == FileFamily::kRoot && !result.parents.front(),
                FamilyTreeError::kParent);
        for (std::size_t i = 1; i < family.members.size(); ++i) {
          Step(1); member_ = {static_cast<std::uint32_t>(i)};
          Require(family.members[i].incoming && result.parents[i] &&
                  family.members[i].incoming->parent == result.parents[i]->function,
                  FamilyTreeError::kParent);
        }
        result.writes = *checked_incrementally;
      } else {
        const auto writes = VerifyFamilyWrites(index_, family, result, left_, lookup_,
            root_writes ? &*root_writes : nullptr, initializer);
        if (const auto* failure = std::get_if<FamilyWriteFailure>(&writes)) {
          member_ = failure->member; Fail(*failure);
        }
        const auto& checked_writes = std::get<FamilyWrites>(writes);
        Step(checked_writes.work); result.writes = checked_writes.facts;
      }
    };
    // A prefix with carried loop cells needs the same family write proof as
    // a complete body. Check the provisional terminal before replacing it by
    // a gap, then discard the receipt: it does not certify the missing suffix.
    bool prefix_writes = false;
    if (carrying && !capture_gaps.empty() && !incomplete) {
      verify_writes();
      prefix_writes = true;
      result.writes.reset();
    }
    // Family construction just checked the retained capture mapping against
    // the actual parent syntax. The working prefix's terminal stands for one
    // missing instruction and cannot escape as a return or full-body proof.
    for (const auto& gap : capture_gaps) {
      auto& child = result.members[gap.member.value];
      Admit(1, sizeof(RecoveryIssue));
      if (!gap.retained_exit) child.tree.expressions.pop_back();
      child.tree.recovery_issues.push_back(gap.issue);
      child.tree.statements[gap.exit.value].statement = UnrecoveredStmt{{0}, gap.retained_exit};
      child.flow = {};
      child.abi.reset();
      child.sources.reset();
      incomplete = true;
    }
    if (!capture_gaps.empty()) {
      const auto known_gap = [&](FunctionOwnerId owner) {
        const auto first = family.first_owner.value;
        if (owner.value < first) return false;
        const FamilyId id{owner.value - first};
        Step(std::bit_width(capture_gaps.size()) + 1);
        return std::ranges::binary_search(capture_gaps,id,{},&CaptureGap::member);
      };
      MarkCaptureDependents(result, known_gap);
    }
    const auto enclosure = VerifyFamilyEnclosure(result, left_);
    if (const auto* failure = std::get_if<FamilyEnclosureFailure>(&enclosure)) {
      member_ = failure->member; Fail(*failure);
    }
    // These verifiers have already admitted their scratch against left_.
    // The reports own only scalar facts. The input trees and capture products
    // remain charged to their owners, including when the family is partial.
    Step(std::get<FamilyEnclosure>(enclosure).work);
    if (incomplete) {
      // Closing the original writes and capture edges is part of the carrier
      // proof, including siblings that otherwise qualify for partial syntax.
      Require(!carrying || prefix_writes, FamilyTreeError::kContext);
      result.allocated_bytes = initial_.bytes - left_.bytes;
      result.work = initial_.work - left_.work;
      return result;
    }
    verify_writes();
    result.allocated_bytes = initial_.bytes - left_.bytes;
    result.work = initial_.work - left_.work;
    return result;
  } catch (const MethodTimeout& timeout) { Fail(timeout); }
 private:
  template <class KnownGap>
  void MarkCaptureDependents(ConstructedFamily& family, KnownGap known_gap) {
    // The verified creation and capture identities already provide a parent-
    // first order. Follow those bindings only on the draft path. A direct read
    // can depend on the initial incomplete closure even if its cell may later
    // be overwritten. Keep the original caller syntax and mark its contract.
    std::vector<std::vector<SymbolId>> bindings;
    Reserve(bindings,family.members.size());
    bindings.resize(family.members.size());
    for (const auto id : family.order) {
      auto& tree = family.members[id.value].tree;
      auto& symbols = bindings[id.value];
      const auto mark = [&](SymbolId symbol) {
        if (symbols.size() == symbols.capacity()) Reserve(symbols,symbols.capacity() * 2 + 1);
        symbols.push_back(symbol);
      };
      if (const auto& parent = family.parents[id.value]) {
        const auto& outer = bindings[parent->function.value];
        const auto owner = family.members[parent->function.value].tree.owner;
        if (!outer.empty()) for (const auto& capture : tree.captures) {
          Step(std::bit_width(outer.size()) + 1);
          if (capture.target.owner == owner && std::ranges::binary_search(outer,capture.target.symbol))
            mark(capture.symbol);
        }
      }
      const auto mark_creation = [&](SymbolId symbol, ExprId value) {
        const auto* closure = std::get_if<FunctionExpr>(&tree.expressions[value.value].expression);
        if (closure && known_gap(closure->child)) mark(symbol);
      };
      for (const auto& node : tree.statements) {
        Step(1);
        const auto* declaration = std::get_if<DeclarationStmt>(&node.statement);
        if (declaration && declaration->initializer)
          mark_creation(declaration->symbol,*declaration->initializer);
      }
      for (const auto& node : tree.expressions) {
        Step(1);
        if (const auto* assigned = std::get_if<AssignmentExpr>(&node.expression))
          if (const auto* target = std::get_if<SymbolTarget>(&assigned->target))
            mark_creation(target->symbol,assigned->value);
      }
      std::sort(symbols.begin(),symbols.end(),[&](auto a, auto b) { Step(1); return a < b; });
      if (symbols.empty() || !tree.recovery_issues.empty()) continue;
      for (const auto& node : tree.expressions) {
        Step(1);
        const auto* call = std::get_if<CallExpr>(&node.expression);
        const auto* callee = call && call->reference == CallReference::kValue
            ? std::get_if<SymbolExpr>(&tree.expressions[call->callee.value].expression) : nullptr;
        if (!callee) continue;
        Step(std::bit_width(symbols.size()) + 1);
        if (!std::ranges::binary_search(symbols,callee->symbol)) continue;
        const auto* original = std::get_if<OriginalSite>(&tree.origins[node.origin.value]);
        Admit(1,sizeof(RecoveryIssue));
        tree.recovery_issues.push_back({RecoveryReason::kIncompleteChild,
            original ? std::optional{original->original.value_or(original->pc)} : std::nullopt,{}});
        break;
      }
    }
    std::size_t released = bindings.capacity() * sizeof(std::vector<SymbolId>);
    for (const auto& symbols : bindings) released += symbols.capacity() * sizeof(SymbolId);
    std::vector<std::vector<SymbolId>>().swap(bindings);
    left_.bytes += released;
  }
  void BindSendableModuleDeclarations(const FunctionTree& tree, const TreeFlow& flow,
      std::span<const SendableModuleBinding> slots, const ClassProjection& projection, CreatorClasses& classes) {
    // Keep the class declaration at the original module execution owner.
    // A standalone write to a private local can retain that owner: the
    // class initializes first and the local takes its value on success.
    const auto* body = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
    Require(body, FamilyTreeError::kModules);
    std::vector<std::uint8_t> declarations;
    Reserve(declarations, tree.expressions.size()); declarations.resize(tree.expressions.size());
    for (std::size_t i = 0; i < body->child_count; ++i) {
      Step(1);
      const auto id = tree.children[body->first_child + i];
      const auto& node = tree.statements[id.value].statement;
      if (const auto* effect = std::get_if<ExpressionStmt>(&node)) {
        auto value = effect->expression;
        if (const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[value.value].expression)) {
          const auto* target = std::get_if<SymbolTarget>(&assignment->target);
          if (!target) continue;
          const auto& storage = tree.symbols[target->symbol.value];
          if (storage.kind != BindingKind::kCompilerTemporary || storage.scope != tree.body_scope ||
              storage.declaration != DeclarationKind::kLet) continue;
          value = assignment->value;
        }
        if (std::holds_alternative<ClassExpr>(tree.expressions[value.value].expression))
          declarations[value.value] = 1;
      }
    }
    std::vector<std::u16string_view> body_names;
    Reserve(body_names, tree.symbols.size());
    for (const auto& symbol : tree.symbols) {
      Step(1);
      if (symbol.scope == tree.body_scope) body_names.push_back(tree.names[symbol.name.value]);
    }
    const auto less = [&](std::u16string_view a, std::u16string_view b) { Step(1 + std::min(a.size(), b.size())); return a < b; };
    std::sort(body_names.begin(), body_names.end(), less);
    for (std::size_t index = 0; index < slots.size(); ++index) {
      Step(1);
      const auto& slot = slots[index];
      if (!slot.target) continue;
      const auto store = std::lower_bound(projection.sendable_stores.begin(), projection.sendable_stores.end(), slot.store,
          [&](const auto& item, auto operation) { Step(1); return item.store < operation; });
      Require(store != projection.sendable_stores.end() && store->store == slot.store &&
          store->creation == slot.creation && store->slot.value == index, FamilyTreeError::kModules);
      Require(slot.creation.value < flow.expressions.size() && flow.expressions[slot.creation.value], FamilyTreeError::kModules);
      const auto expr = *flow.expressions[slot.creation.value];
      Require(declarations[expr.value] && !std::binary_search(body_names.begin(), body_names.end(), slot.name, less),
          FamilyTreeError::kModules);
      const auto& actual = std::get<ClassExpr>(tree.expressions[expr.value].expression);
      const auto task = std::lower_bound(classes.tasks.begin(), classes.tasks.end(), slot.creation,
          [&](const auto& task, auto operation) { Step(1); return task.operation < operation; });
      Require(task != classes.tasks.end() && task->operation == slot.creation && task->tree &&
          task->tree == actual.definition && task->tree->name == slot.name, FamilyTreeError::kModules);
      task->tree->sendable_module_declaration = true;
    }
  }
  void AppendSendableAlias(const SendableModuleBinding& binding, ResolvedSyntax& syntax, bool local) {
    Require(binding.target && binding.target->owner == module_owner_, FamilyTreeError::kModules);
    Require(syntax.syntax.names.size() < UINT32_MAX, FamilyTreeError::kResourceLimit);
    const NameId name{static_cast<std::uint32_t>(syntax.syntax.names.size())};
    Step(binding.name.size()); Admit(binding.name.size() + 1, sizeof(char16_t));
    syntax.syntax.names.emplace_back(binding.name);
    Admit(syntax.syntax.names.back().capacity() - binding.name.size(), sizeof(char16_t));
    syntax.syntax.modules.push_back({*binding.target, name, local ? ModuleAccess::kMutable : ModuleAccess::kReadOnly,
                                     NameEvidence::kMetadata, local});
  }
  void BindSendableModuleFunctions(const analysis::ValueProgram& graph,
      const std::shared_ptr<const SendableFunctionStorage>& storage, std::span<const SendableModuleBinding> slots,
      ResolvedSyntax& syntax) {
    Require(storage->Matches(graph), FamilyTreeError::kModules);
    const auto& head = graph.ops[storage->head.value];
    const auto& allocation = std::get<analysis::PushSendableEnvironment>(head.operation);
    Require(allocation.slots == storage->stores.size() && head.life == analysis::ValueLife::kLive &&
        head.result && head.result->value < graph.values.size() && !graph.values[head.result->value].first_use,
        FamilyTreeError::kModules);
    const auto before = left_.bytes;
    Reserve(syntax.syntax.modules, syntax.syntax.modules.size() + storage->stores.size());
    Reserve(syntax.syntax.names, syntax.syntax.names.size() + storage->stores.size());
    for (const auto& store : storage->stores) {
      Step(1);
      Require(store.slot.value < slots.size() && store.store.value < syntax.operations.size(), FamilyTreeError::kModules);
      const auto& binding = slots[store.slot.value];
      Require(binding.kind == SendableModuleBinding::Kind::kFunction && binding.target &&
          binding.creation == store.creation && binding.store == store.store, FamilyTreeError::kModules);
      syntax.operations[store.store.value] = SendableModuleStoreConstant{store.slot, *binding.target, store.creation};
      AppendSendableAlias(binding, syntax, true);
    }
    syntax.sendable_function_storage = storage;
    syntax.allocated_bytes += before - left_.bytes;
  }
  void BindSendableModuleReads(const FilePhasedFunction& phase, const analysis::ValueProgram& graph,
      std::span<const SendableModuleBinding> slots, ResolvedSyntax& syntax, const FunctionContext& context) {
    const auto before = left_.bytes;
    std::vector<analysis::OpId> names;
    for (const auto& pair : phase.GuardedReads().reads) {
      Step(1);
      if (InitializerReceiverLoad(&context, graph.ops[pair.read.value])) continue;
      const auto* load = std::get_if<analysis::SendableLoad>(&graph.ops[pair.read.value].operation);
      if (!load || load->address.depth.value || load->address.slot.value >= slots.size()) continue;
      const auto& slot = slots[load->address.slot.value];
      if (!slot.target) continue;
      if (names.empty()) Reserve(names, phase.GuardedReads().reads.size());
      names.push_back(pair.guard);
    }
    std::sort(names.begin(), names.end(), [&](auto a, auto b) { Step(1); return a < b; });
    if (!names.empty()) {
      auto resolved = ResolveNamedTdzConstants(file_, header_, index_, syntax.syntax.method, graph,
          names, syntax.operations, syntax.syntax.texts, left_);
      if (const auto* error = std::get_if<TreeConstantError>(&resolved)) Fail(SyntaxResolutionFailure{*error});
      if (const auto* error = std::get_if<abc::MetadataError>(&resolved)) Fail(SyntaxResolutionFailure{*error});
      Account(std::get<NamedTdzConstantCost>(resolved));
    }
    std::vector<const SendableModuleBinding*> additional;
    const auto initialized = phase.Phases().InitializedSendableLoads();
    Reserve(additional, names.size() + initialized.size());
    for (const auto& pair : phase.GuardedReads().reads) {
      Step(1);
      if (InitializerReceiverLoad(&context, graph.ops[pair.read.value])) continue;
      const auto* load = std::get_if<analysis::SendableLoad>(&graph.ops[pair.read.value].operation);
      if (!load || load->address.depth.value || load->address.slot.value >= slots.size()) continue;
      const auto& slot = slots[load->address.slot.value];
      if (!slot.target) continue;
      const auto* name = std::get_if<std::shared_ptr<const NamedTdzConstant>>(&syntax.operations[pair.guard.value]);
      Step(slot.name.size());
      Require(name && *name && (*name)->spelling && *(*name)->spelling == slot.name,
          FamilyTreeError::kModules);
      Require(slot.target->owner == module_owner_, FamilyTreeError::kModules);
      syntax.operations[pair.read.value] = SendableModuleReadConstant{load->address.slot, *slot.target, phase.ModuleDomain()};
      additional.push_back(&slot);
    }
    for (const auto site : initialized) {
      Step(1);
      Require(site.value < graph.input.sites.size() && graph.input.sites[site.value], FamilyTreeError::kModules);
      const auto id = *graph.input.sites[site.value];
      const auto& op = graph.ops[id.value];
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto* load = std::get_if<analysis::SendableLoad>(&op.operation);
      Require(load && !load->address.depth.value && load->address.slot.value < slots.size(), FamilyTreeError::kModules);
      const auto& slot = slots[load->address.slot.value];
      Require(slot.target && slot.kind == SendableModuleBinding::Kind::kFunction, FamilyTreeError::kModules);
      if (std::holds_alternative<SendableModuleReadConstant>(syntax.operations[id.value])) continue;
      syntax.operations[id.value] = SendableModuleReadConstant{
          load->address.slot, *slot.target, phase.ModuleDomain(), SendableModuleReadConstant::Form::kInitialized};
      additional.push_back(&slot);
    }
    const auto less = [&](const auto* a, const auto* b) { Step(1); return a->target < b->target; };
    std::sort(additional.begin(), additional.end(), less);
    additional.erase(std::unique(additional.begin(), additional.end()), additional.end());
    Reserve(syntax.syntax.modules, syntax.syntax.modules.size() + additional.size());
    Reserve(syntax.syntax.names, syntax.syntax.names.size() + additional.size());
    for (const auto* slot : additional) {
      Step(1);
      AppendSendableAlias(*slot, syntax, false);
    }
    syntax.allocated_bytes += before - left_.bytes;
  }
  void PreserveCaptureScopes(FunctionTree& tree, const TreeFlow& flow, ClassCreator creator) {
    const auto* environments = creator.Environments();
    const auto* cells = creator.Cells();
    if (!environments || !cells) return;
    // A caught close can re-enter a method with a different physical parent.
    // Preserve the creator's entire chain, including slots that have no
    // nominal source reads. Each original allocation needs its own scope.
    std::vector<bool> required;
    for (const auto& expression : tree.expressions) {
      Step(1);
      const auto* cls = std::get_if<ClassExpr>(&expression.expression);
      if (!cls || !cls->definition) continue;
      const auto conditional = [&](const auto& member) {
        Step(1);
        if (!member) return false;
        const auto& family = member->Family();
        const auto& binding = family.members[family.root.value].tree.conditional_binding_join;
        return binding && binding->preserve_ancestry;
      };
      const auto& def = *cls->definition;
      bool preserve = std::ranges::any_of(def.members, conditional);
      for (const auto& property : def.definitions) {
        Step(1);
        preserve |= std::ranges::any_of(property.bodies, conditional);
      }
      if (!preserve) continue;
      if (required.empty()) {
        Admit(cells->allocations.size(), sizeof(bool));
        required.resize(cells->allocations.size());
      }
      if (def.operation.value >= environments->flow.before.size()) return;
      auto ref = environments->flow.before[def.operation.value];
      if (!ref) return;
      while (const auto* id = std::get_if<analysis::EnvironmentId>(&*ref)) {
        Step(1);
        if (id->value >= required.size()) return;
        if (required[id->value]) break;
        required[id->value] = true;
        const auto* frame = environments->flow.environments.Find(*id);
        if (!frame) return;
        ref = frame->parent;
      }
    }
    if (required.empty()) return;
    using Slots = std::vector<SymbolId>;
    std::vector<Slots> frames, blocks;
    Reserve(frames, required.size()); frames.resize(required.size());
    Reserve(blocks, tree.statements.size()); blocks.resize(tree.statements.size());
    std::vector<std::optional<analysis::EnvironmentId>> allocations;
    Reserve(allocations, creator.Graph().ops.size()); allocations.resize(creator.Graph().ops.size());
    const SymbolId absent{UINT32_MAX};
    for (std::uint32_t i = 0; i < required.size(); ++i) {
      Step(1);
      if (!required[i]) continue;
      const analysis::EnvironmentId id{i};
      const auto* frame = environments->flow.environments.Find(id);
      if (!frame || !frame->allocation.slots || cells->allocations[i].value >= allocations.size()) return;
      allocations[cells->allocations[i].value] = id;
      Reserve(frames[i], frame->allocation.slots);
      frames[i].resize(frame->allocation.slots, absent);
    }
    if (flow.cells.size() != cells->cells.size()) return;
    for (std::size_t i = 0; i < cells->cells.size(); ++i) {
      Step(1);
      const auto* local = std::get_if<AllocatedCell>(&cells->cells[i].storage);
      if (!local) continue;
      if (local->allocation.value >= allocations.size()) return;
      if (!allocations[local->allocation.value]) continue;
      auto& slots = frames[allocations[local->allocation.value]->value];
      if (local->slot.value >= slots.size() || !flow.cells[i] || slots[local->slot.value] != absent) return;
      slots[local->slot.value] = *flow.cells[i];
    }
    std::vector<std::optional<StmtId>> declarations;
    Reserve(declarations, tree.symbols.size()); declarations.resize(tree.symbols.size());
    for (std::uint32_t i = 0; i < tree.statements.size(); ++i) {
      Step(1);
      const auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement);
      if (!block) continue;
      for (const auto id : std::span(tree.children).subspan(block->first_child, block->child_count)) {
        Step(1);
        if (const auto* decl = std::get_if<DeclarationStmt>(&tree.statements[id.value].statement))
          declarations[decl->symbol.value] = StmtId{i};
      }
    }
    for (auto& slots : frames) {
      Step(1);
      if (slots.empty()) continue;
      std::optional<StmtId> owner;
      for (const auto symbol : slots) {
        Step(1);
        if (symbol.value >= declarations.size() || !declarations[symbol.value]) return;
        const auto block = *declarations[symbol.value];
        if (owner && *owner != block) return;
        owner = block;
      }
      if (!blocks[owner->value].empty()) return;
      blocks[owner->value] = std::move(slots);
    }
    // An extra native loop must never retarget an existing unlabelled jump.
    // Count enclosing isolated scopes on the tree's actual statement path.
    std::vector<unsigned> depth;
    Reserve(depth, tree.statements.size()); depth.resize(tree.statements.size());
    std::vector<StmtId> pending;
    Reserve(pending, tree.statements.size()); pending.push_back(tree.body);
    for (std::size_t i = 0; i < pending.size(); ++i) {
      Step(1);
      const auto id = pending[i];
      const auto inside = depth[id.value] + (id != tree.body && !blocks[id.value].empty());
      StatementChildren(tree, id, [&](StmtId child) { Step(1); depth[child.value] = inside; pending.push_back(child); });
    }
    for (const auto id : pending) {
      Step(1);
      const auto& stmt = tree.statements[id.value].statement;
      const auto crosses = [&](const auto* jump) {
        return jump && !jump->label && depth[id.value] != depth[jump->target.value];
      };
      if (crosses(std::get_if<BreakStmt>(&stmt)) || crosses(std::get_if<ContinueStmt>(&stmt))) return;
    }
    tree.native_capture_slots = std::move(blocks);
  }

  void RetireTreeProof(ConstructedFunction& function) {
    // Finalizing descendants or moving a default into the signature requires
    // a fresh correspondence check. After the old owner's last use, retire
    // its charge. Both checks borrow the same syntax.
    Require(function.flow.has_value(), FamilyTreeError::kContext);
    const auto bytes = function.flow->RetainedBytes();
    function.flow.reset();
    left_.bytes += bytes;
  }
  bool CarriedDeferredCandidate(const FileFamily& family, std::size_t parent,
                                const DeferredCellInitialization& request) {
    if (!IsModuleFamilyDestination(family.destination)) return false;
    const auto& function = family.members[parent].function;
    const auto& owner = function.Graph().environment_renewal;
    const auto* cells = function.Cells();
    if (!owner || !owner->CarriedTopology() || !cells) return false;
    Step(1 + std::bit_width(cells->renewals.size()));
    const auto* binding = FindRenewedCell(*cells, request.cell);
    if (!binding || !std::holds_alternative<CarriedCellBinding>(binding->binding)) return false;
    if (request.store.value >= cells->operations.size() ||
        cells->operations[request.store.value] != request.cell)
      DeferredFailure(family, parent, DeferredCellError::kBinding, &request);
    // This only changes the requested source representation. Each child
    // retains its original request and must check the finished parent store.
    return true;
  }
  bool PhysicalCarrier(const IncomingCaptureTree& incoming, const CarriedCapture& capture) {
    const auto& parent = incoming.parent;
    const auto cells = std::span(incoming.cells.targets);
    const auto edge = std::lower_bound(cells.begin(), cells.end(), capture.cell, [&](const auto& row, CellId cell) {
      Step(1); return row.child < cell;
    });
    const auto* target = edge != cells.end() && edge->child == capture.cell
        ? std::get_if<ParentCell>(&edge->target) : nullptr;
    Require(target && capture.target.owner == parent.tree.owner &&
        capture.target.symbol.value < parent.tree.symbols.size(), FamilyTreeError::kContext);
    const auto& symbol = parent.tree.symbols[capture.target.symbol.value];
    if (capture.target != capture.origin.binding) {
      const auto forwarded = parent.source_carried;
      const auto checked = std::lower_bound(forwarded.begin(), forwarded.end(), target->cell,
          [&](const CarriedCapture& row, CellId cell) { Step(1); return row.cell < cell; });
      if (checked == forwarded.end() || checked->cell != target->cell) return false;
      Require(checked->origin == capture.origin && symbol.kind == BindingKind::kCapture &&
          symbol.declaration == DeclarationKind::kLet, FamilyTreeError::kContext);
      return true;
    }
    const auto& original = parent.flow.original;
    if (capture.origin.lifetime == CaptureSlotLifetime::kAllocated) {
      Require(original && original->cells && target->cell == capture.origin.cell &&
          target->cell.value < original->cells->bindings.size(), FamilyTreeError::kContext);
      Step(1 + std::bit_width(original->guarded_local_slots.size()));
      const auto& binding = original->cells->bindings[target->cell.value];
      const auto* environment = std::get_if<analysis::EnvironmentId>(&binding.storage.environment);
      Require(std::ranges::binary_search(original->guarded_local_slots, target->cell) &&
          environment && *environment == capture.origin.family && binding.storage.slot.value == capture.origin.slot.value &&
          binding.binding == capture.target.symbol && binding.activation && binding.activation->marker &&
          symbol.kind == BindingKind::kLocal && symbol.declaration == DeclarationKind::kLet,
          FamilyTreeError::kContext);
      return true;
    }
    if (!original || original->carried_slots.empty()) return false;
    const auto checked = std::lower_bound(original->carried_slots.begin(), original->carried_slots.end(),
        target->cell, [&](const auto& row, CellId cell) { Step(1); return row.cell < cell; });
    if (checked == original->carried_slots.end() || checked->cell != target->cell) return false;
    Require(original->identity == parent.tree.identity && original->method == parent.tree.method &&
        original->value_revision == parent.tree.value_revision && original->cfg_revision == parent.tree.cfg_revision &&
        original->cells && target->cell == capture.origin.cell && target->cell.value < original->cells->bindings.size() &&
        checked->loop.value < parent.tree.statements.size() && checked->declaration.value < parent.tree.statements.size() &&
        checked->pending.value < parent.tree.symbols.size() && checked->pending != capture.target.symbol,
        FamilyTreeError::kContext);
    const auto& binding = original->cells->bindings[target->cell.value];
    const auto* family = std::get_if<analysis::EnvironmentId>(&binding.storage.environment);
    const auto* declaration = std::get_if<DeclarationStmt>(&parent.tree.statements[checked->declaration.value].statement);
    Require(declaration && declaration->symbol == capture.target.symbol &&
        binding.binding == capture.target.symbol && binding.scope == symbol.scope &&
        family && *family == capture.origin.family && binding.storage.slot.value == capture.origin.slot.value &&
        symbol.kind == BindingKind::kLocal && symbol.declaration == DeclarationKind::kLet,
        FamilyTreeError::kContext);
    return true;
  }
  void ReferenceNames(const FileFamily& family, bool entry, std::span<const NameReference> classes) {
    Reserve(subtree_end_, family.members.size()); subtree_end_.resize(family.members.size());
    for (std::size_t i = 0; i < family.members.size(); ++i) { Step(1); subtree_end_[i] = i + 1; }
    // FileFamily owns preorder occurrences and explicit incoming parent edges.
    // Reverse subtree maxima use those identities, never PCs or CFG edge order.
    for (std::size_t i = family.members.size(); i-- > 1;) {
      Step(1); Require(family.members[i].incoming.has_value(), FamilyTreeError::kParent);
      const auto parent = family.members[i].incoming->parent.value;
      Require(parent < i, FamilyTreeError::kParent);
      subtree_end_[parent] = std::max(subtree_end_[parent], subtree_end_[i]);
    }
    std::size_t count = 0;
    for (std::size_t i = entry ? 1 : 0; i < family.members.size(); ++i) {
      for (const auto& op : family.members[i].function.Graph().ops) {
        Step(1); if (op.life == analysis::ValueLife::kLive &&
            std::holds_alternative<analysis::ValueGlobalRead>(op.operation)) ++count;
      }
      Step(syntaxes_[i].syntax.modules.size());
      Require(syntaxes_[i].syntax.modules.size() <= std::numeric_limits<std::size_t>::max() - count,
          FamilyTreeError::kResourceLimit); count += syntaxes_[i].syntax.modules.size();
    }
    Require(classes.size()<=SIZE_MAX-count,FamilyTreeError::kResourceLimit);
    Reserve(references_, count+classes.size());
    for(const auto& reference:classes){Step(reference.name.size()+1);Admit(reference.name.size()+1,sizeof(char16_t));
      references_.push_back(reference);Admit(references_.back().name.capacity()-reference.name.size(),sizeof(char16_t));}
    for (std::size_t i = entry ? 1 : 0; i < family.members.size(); ++i) {
      member_ = FamilyId{static_cast<std::uint32_t>(i)};
      const auto& syntax = syntaxes_[i];
      const auto& graph = family.members[i].function.Graph();
      const auto append = [&](NameId id) {
        Require(id.value < syntax.syntax.names.size(), FamilyTreeError::kContext);
        const auto& name = syntax.syntax.names[id.value]; Step(name.size());
        Admit(name.size() + 1, sizeof(char16_t));
        references_.push_back({name, family.Owner(member_)});
        Admit(references_.back().name.capacity() - name.size(), sizeof(char16_t));
      };
      for (std::size_t op = 0; op < graph.ops.size(); ++op) {
        Step(1); if (graph.ops[op].life != analysis::ValueLife::kLive ||
            !std::holds_alternative<analysis::ValueGlobalRead>(graph.ops[op].operation)) continue;
        Require(op < syntax.operations.size() && std::holds_alternative<NameId>(syntax.operations[op]),
            FamilyTreeError::kContext); append(std::get<NameId>(syntax.operations[op]));
      }
      for (const auto& alias : syntax.syntax.modules) { Step(1); append(alias.name); }
    }
    std::sort(references_.begin(), references_.end(), [&](const auto& a, const auto& b) {
      Step(std::min(a.name.size(), b.name.size()) + 1);
      return a.name < b.name || (a.name == b.name && a.owner < b.owner);
    });
    const auto end = std::unique(references_.begin(), references_.end(), [&](const auto& a, const auto& b) {
      Step(std::min(a.name.size(), b.name.size()) + 1); return a.owner == b.owner && a.name == b.name;
    });
    references_.erase(end, references_.end());
  }
  std::vector<ResolvedSyntax> syntaxes_;
  std::vector<std::optional<ModuleAliases>> normal_aliases_;
  std::vector<NameReference> references_;
  std::vector<std::size_t> subtree_end_;
  struct ReceiverScope {
    ReceiverInitialization initialized;
    analysis::BlockId block;
    std::uint32_t begin, end;
    bool Contains(analysis::BlockId creation_block, std::uint32_t entry,
                  analysis::InstructionId creation) const {
      return (block != creation_block || initialized.store < creation) &&
          begin <= entry && entry < end;
    }
  };
  struct ReceiverScopes {
    std::vector<std::uint32_t> entries;
    std::vector<ReceiverScope> cells;
  };
  enum class ReceiverFact { kInitialized, kTracksCommit };
  struct ReceiverCell {
    FunctionOwnerId owner;
    ReceiverFact fact;
  };
  void KeepEffectOrder(const analysis::ValueProgram& graph,
      std::optional<ScopedEffectOrder>& scope, std::size_t& charged) {
    if (scope) return;
    scope.emplace(graph, left_.bytes);
    charged = scope->Bytes();
    Admit(charged, 1);
  }
  analysis::BlockId ReceiverBlock(std::span<const analysis::FlowBlock> blocks,
      analysis::InstructionId site) {
    Step(1 + std::bit_width(blocks.size()));
    const auto block = std::upper_bound(blocks.begin(), blocks.end(), site.value,
        [](auto pc, const auto& owned) { return pc < owned.first_instruction; });
    Require(block != blocks.begin(), FamilyTreeError::kContext);
    return {static_cast<std::uint32_t>(block - blocks.begin() - 1)};
  }
  const ReceiverScope* FindReceiverScope(const ReceiverScopes& scopes, CellId cell) {
    Step(1 + std::bit_width(scopes.cells.size()));
    const auto scope = std::lower_bound(scopes.cells.begin(), scopes.cells.end(), cell,
        [](const auto& row, auto id) { return row.initialized.cell < id; });
    return scope != scopes.cells.end() && scope->initialized.cell == cell ? &*scope : nullptr;
  }
  struct LexicalReceiverCheck {
    CellId cell;
    analysis::OpId load, guard;
  };
  void DischargeRepeatedReceiverChecks(const analysis::ValueProgram& graph,
      const EffectOrder& order, std::span<const LexicalReceiverCheck> checks,
      std::vector<analysis::OpId>& guards, std::vector<analysis::OpId>& lexical_checks) {
    if (checks.size() < 2) return;
    enum class Boundary { kSuccess, kLoad };
    struct Event {
      CellId cell;
      analysis::OpId guard;
      std::uint32_t begin, end;
      std::uint64_t position;
      Boundary boundary;
    };
    std::vector<Event> events;
    Reserve(events, 2 * checks.size());
    const auto& dom = order->Dominators().nodes;
    const bool phased = !order->completions.empty();
    for (const auto [cell, load, guard] : checks) {
      Step(1);
      const auto& read = graph.ops[load.value];
      const auto& check = graph.ops[guard.value];
      const auto& at = dom[read.block.value];
      if (at.begin) events.push_back({cell, guard, at.begin, at.end, read.order, Boundary::kLoad});
      const auto success = phased ? order->completions[guard.value] : std::optional{check.block};
      if (!success) continue;
      const auto& done = dom[success->value];
      const auto position = *success == check.block ? std::uint64_t{check.order} + 1 : 0;
      if (done.begin) events.push_back({cell, guard, done.begin, done.end, position, Boundary::kSuccess});
    }
    std::ranges::sort(events, [&](const Event& a, const Event& b) {
      Step(1);
      return std::tuple{a.cell, a.begin, a.position, a.boundary} <
             std::tuple{b.cell, b.begin, b.position, b.boundary};
    });
    // A proved receiver carrier can only transition from its initial marker
    // to the one published receiver. A successful check therefore covers
    // later loads in its full-flow dominator subtree, including reentry.
    // Catch paths that bypass Commit never inherit the success.
    std::optional<CellId> cell;
    std::uint32_t covered_until = 0;
    const auto first = guards.size();
    for (const auto& event : events) {
      Step(1);
      if (cell != event.cell) { cell = event.cell; covered_until = 0; }
      if (event.boundary == Boundary::kSuccess) covered_until = std::max(covered_until, event.end);
      else if (event.begin < covered_until) guards.push_back(event.guard);
    }
    left_.bytes += events.capacity() * sizeof(Event);
    if (guards.size() == first) return;
    auto discharged = std::span(guards).subspan(first);
    const auto in_order = [&](analysis::OpId a, analysis::OpId b) { Step(1); return a < b; };
    std::ranges::sort(discharged, in_order);
    std::erase_if(lexical_checks, [&](analysis::OpId guard) {
      Step(1 + std::bit_width(discharged.size()));
      return std::ranges::binary_search(discharged, guard);
    });
    std::ranges::sort(guards, in_order);
  }
  std::vector<analysis::OpId> ReceiverGuards(const FileFamily& family, std::size_t owner,
      CallableKind callable,
      const DerivedProjection* derived,
      std::span<const std::optional<PhasedDerivedProjection>> phased_receivers,
      std::optional<ScopedEffectOrder>& effect_order, std::size_t& effect_bytes,
      std::vector<analysis::OpId>& lexical_checks) {
    const auto& member = family.members[owner];
    const auto* cells = member.function.Cells();
    const auto* phase = member.function.Phase();
    const bool base = callable == CallableKind::kBaseConstructor;
    if (callable == CallableKind::kDerivedConstructor && phase) return {};
    if (!cells && !base) return {};
    auto& receivers = receiver_cells_[owner];
    if (cells) {
      Reserve(receivers, cells->cells.size()); receivers.resize(cells->cells.size());
    }
    if (derived) for (const auto cell : derived->receiver_cells) {
      Step(1); Require(cell.value < receivers.size(), FamilyTreeError::kContext);
      receivers[cell.value] = ReceiverCell{family.Owner(FamilyId{static_cast<std::uint32_t>(owner)}), ReceiverFact::kInitialized};
    }
    if (derived && !derived->receiver_initializations.empty()) {
      const auto& input = member.function.Normal().input.Input();
      auto built = analysis::BuildNormalDominators(input.flow, {}, {left_.bytes, left_.work});
      if (const auto* error = std::get_if<analysis::DominatorError>(&built))
        Fail(*error == analysis::DominatorError::kResourceLimit ? FamilyTreeError::kResourceLimit :
            *error == analysis::DominatorError::kWorkLimit ? FamilyTreeError::kWorkLimit : FamilyTreeError::kContext);
      auto dom = std::get<analysis::DominatorTree>(std::move(built));
      // Dominator scratch is local to this parent, not retained per creation.
      Admit(dom.work.allocated_bytes, 1); Step(dom.work.steps);
      auto& scopes = receiver_scopes_[owner];
      Reserve(scopes.entries, dom.nodes.size());
      for (const auto& node : dom.nodes) { Step(1); scopes.entries.push_back(node.begin); }
      Reserve(scopes.cells, derived->receiver_initializations.size());
      for (const auto initialized : derived->receiver_initializations) {
        const auto block = ReceiverBlock(input.flow.blocks, initialized.store);
        const auto& node = dom.nodes[block.value];
        Require(node.begin != 0, FamilyTreeError::kContext);
        scopes.cells.push_back({initialized, block, node.begin, node.end});
      }
      const auto& graph = member.function.Graph();
      std::vector<CellId> requested;
      for (const auto& child : member.children) {
        Step(1);
        if (child.captures.empty() || child.child.value < family.first_owner.value) continue;
        const auto child_index = child.child.value - family.first_owner.value;
        if (child_index >= family.members.size()) continue;
        const auto& target = family.members[child_index];
        if (!target.context || !IsArrowCallable(target.context->Callable())) continue;
        Require(child.creation.value < graph.ops.size(), FamilyTreeError::kContext);
        const auto& origin = graph.origins[graph.ops[child.creation.value].origin.value];
        Require(origin.site.value < graph.input.sites.size() &&
            graph.input.sites[origin.site.value] == child.creation, FamilyTreeError::kContext);
        const analysis::InstructionId site{origin.site.value};
        const auto block = ReceiverBlock(input.flow.blocks, site);
        const auto entry = scopes.entries[block.value];
        for (const auto cell : child.captures) {
          const auto* candidate = FindReceiverScope(scopes, cell);
          if (!candidate || !candidate->initialized.carrier_candidate ||
              candidate->Contains(block, entry, site) || receivers[cell.value]) continue;
          if (requested.size() == requested.capacity())
            Reserve(requested, requested.capacity() * 2 + 1);
          requested.push_back(cell);
        }
      }
      if (!requested.empty()) {
        std::ranges::sort(requested, [&](CellId a, CellId b) { Step(1); return a < b; });
        const auto duplicates = std::ranges::unique(requested,
            [&](CellId a, CellId b) { Step(1); return a == b; });
        requested.erase(duplicates.begin(), duplicates.end());
        KeepEffectOrder(graph, effect_order, effect_bytes);
        const auto proof = ProveReceiverPublications(member.function.Normal(), *derived, requested, left_);
        if (const auto* error = std::get_if<DerivedProjectionError>(&proof))
          throw FamilyTreeFailure{member_, *error};
        const auto& publications = std::get<ReceiverPublications>(proof);
        Account(publications);
        for (const auto cell : publications.cells) {
          Step(1);
          receivers[cell.value] = ReceiverCell{family.Owner(FamilyId{static_cast<std::uint32_t>(owner)}), ReceiverFact::kTracksCommit};
        }
        left_.bytes += publications.allocated_bytes;
      }
      left_.bytes += requested.capacity() * sizeof(CellId);
    }
    // Rebind freshly checks original creation initialization and current cell
    // identity. The derived protocol proves stores are super, either throughout
    // the cell's initialized lifetime or after a store dominating this creation,
    // and all descendants preserve incoming cells. Thus
    // these edges convey a receiver value, not generic Language/constness.
    if (cells && member.incoming) {
      const auto& edge = *member.incoming;
      Require(edge.parent.value < owner, FamilyTreeError::kParent);
      const auto& parent = receiver_cells_[edge.parent.value];
      const auto& scopes = receiver_scopes_[edge.parent.value];
      const auto* phased_parent = phased_receivers.empty() || !phased_receivers[edge.parent.value] ?
          nullptr : &*phased_receivers[edge.parent.value];
      std::optional<std::uint32_t> entry;
      std::optional<analysis::BlockId> creation_block;
      if (!scopes.cells.empty()) {
        const auto& blocks = family.members[edge.parent.value].function.Normal().input.Input().flow.blocks;
        creation_block = ReceiverBlock(blocks, edge.site);
        Require(creation_block->value < scopes.entries.size(), FamilyTreeError::kContext);
        entry = scopes.entries[creation_block->value];
      }
      for (const auto& target : edge.cells.targets) {
        Step(1); Require(target.child.value < receivers.size(), FamilyTreeError::kContext);
        const auto* source = std::get_if<ParentCell>(&target.target);
        if (source && source->cell.value < parent.size()) {
          const auto& binding = parent[source->cell.value];
          if (binding && (binding->fact == ReceiverFact::kInitialized || IsArrowCallable(callable)))
            receivers[target.child.value] = binding;
        }
        if (source && phased_parent) {
          const auto& parent_function = family.members[edge.parent.value].function;
          Require(parent_function.Phase() && edge.phase_operation &&
              edge.cells.creation == *edge.phase_operation &&
              phased_parent->Matches(*parent_function.Phase(), parent_function.Graph()),
              FamilyTreeError::kContext);
          if (phased_parent->CapturesReceiver({*edge.phase_operation, source->cell}))
            receivers[target.child.value] = ReceiverCell{family.Owner(edge.parent), ReceiverFact::kInitialized};
        }
        if (source && entry && (!receivers[target.child.value] ||
            receivers[target.child.value]->fact != ReceiverFact::kInitialized)) {
          const auto* scope = FindReceiverScope(scopes, source->cell);
          if (scope && scope->Contains(*creation_block, *entry, edge.site))
            receivers[target.child.value] = ReceiverCell{family.Owner(edge.parent), ReceiverFact::kInitialized};
        }
      }
    }
    if (derived) return {};
    const auto& graph = member.function.Graph();
    const std::span<const analysis::SemanticInstruction> original_instructions = phase
        ? std::span<const analysis::SemanticInstruction>{
              phase->TreeInput().input.flow.instructions}
        : std::span<const analysis::SemanticInstruction>{
              member.function.Normal().input.Input().instructions};
    std::size_t count = 0;
    for (const auto& op : graph.ops) { Step(1); count += std::holds_alternative<analysis::ValueSuperCheck>(op.operation); }
    std::vector<analysis::OpId> guards; Reserve(guards, count);
    std::optional<EffectOrder> order;
    std::vector<LexicalReceiverCheck> checks;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      Step(1); const auto& op = graph.ops[i];
      const analysis::OpId guard{static_cast<std::uint32_t>(i)};
      const auto value = InitializedReceiverCheckInput(graph, guard);
      if (!value) continue;
      const auto& definition = graph.values[value->value];
      std::optional<analysis::OpId> lexical_read;
      if (!IsBaseReceiverEntry(callable, definition)) {
        const auto load = CapturedReceiverLoad(graph, *value);
        if (!cells || !load || load->value >= cells->operations.size()) continue;
        const auto cell = cells->operations[load->value];
        if (!cell || cell->value >= receivers.size() || !receivers[cell->value]) continue;
        if (receivers[cell->value]->fact == ReceiverFact::kTracksCommit) lexical_read = load;
      }
      Require(op.origin.value < graph.origins.size(), FamilyTreeError::kContext);
      const auto& origin = graph.origins[op.origin.value];
      Require(origin.site.value < original_instructions.size() &&
          origin.site.value < graph.input.sites.size() &&
          graph.input.sites[origin.site.value] == analysis::OpId{static_cast<std::uint32_t>(i)},
          FamilyTreeError::kContext);
      const auto& original = original_instructions[origin.site.value];
      const auto* original_check = std::get_if<analysis::SuperCheck>(&original.operation);
      Require(original_check && original_check->kind == analysis::SuperCheckKind::kRequireInitialized && origin.pc == original.pc &&
          origin.original == original.origin && origin.disposition == analysis::OriginDisposition::kRetained &&
          op.normal == original.effects.normal && op.before_throw == original.effects.before_throw &&
          op.exceptional == original.effects.exceptional &&
          op.exception_cause == original.effects.exception_cause, FamilyTreeError::kContext);
      if (!lexical_read) {
        guards.push_back(guard);
        continue;
      }
      // A resumed or reentrant read of lexical this cannot replace a stale
      // snapshot. Preserve the read at its original throwing observation.
      if (!order) {
        KeepEffectOrder(graph, effect_order, effect_bytes);
        auto built = BuildEffectOrder(graph, left_);
        if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&built))
          Fail(*error == analysis::ValueAvailabilityError::kResourceLimit ? FamilyTreeError::kResourceLimit :
              *error == analysis::ValueAvailabilityError::kWorkLimit ? FamilyTreeError::kWorkLimit : FamilyTreeError::kContext);
        order.emplace(std::get<EffectOrder>(std::move(built)));
        Account(*order);
      }
      const auto* previous = std::get_if<analysis::OpId>(&(*order)->before[i]);
      if (previous && *previous == *lexical_read) {
        if (lexical_checks.empty()) Reserve(lexical_checks, count);
        lexical_checks.push_back(guard);
        if (count > 1) {
          if (checks.empty()) Reserve(checks, count);
          checks.push_back({*cells->operations[lexical_read->value], *lexical_read, guard});
        }
      }
    }
    if (order) {
      DischargeRepeatedReceiverChecks(graph, *order, checks, guards, lexical_checks);
      left_.bytes += order->allocated_bytes;
    }
    left_.bytes += checks.capacity() * sizeof(LexicalReceiverCheck);
    return guards;
  }
  // First store per slot along the root control sequence (never inside a
  // branch, loop, try or catch body). O(N) plus one shared dominance proof.
  std::vector<std::uint8_t> EntryDeclarations(const FilePhasedFunction& phase,
      const analysis::ValueProgram& graph, const ModuleAliases& aliases) {
    const auto& projection = phase.Phases().ExceptionControlPlan();
    const auto& control = projection.skeleton;
    std::vector<std::uint8_t> declares;
    Reserve(declares, graph.ops.size()); declares.resize(graph.ops.size());
    std::vector<std::optional<analysis::OpId>> first;
    std::uint32_t slots = 0;
    for (const auto& write : aliases.writes) {
      Step(1);
      slots = std::max<std::uint32_t>(slots, std::get<analysis::ValueModuleWrite>(graph.ops[write.operation.value].operation).slot.value + 1);
    }
    Reserve(first, slots); first.resize(slots);
    for (std::optional<ControlId> at = control.entry; at; at = control.nodes[at->value].next) {
      Step(1); const auto& node = control.nodes[at->value];
      if (!std::holds_alternative<std::monostate>(node.synthetic) || at->value >= projection.units.size()) continue;
      // Projected control numbers identify units. Native iterator control can
      // omit transport phases, so only the unit names the original block.
      const auto* unit = std::get_if<PhaseControlUnit>(&projection.units[at->value]);
      if (!unit) continue;
      Require(unit->block.value < graph.blocks.size(), FamilyTreeError::kModules);
      const auto& block = graph.blocks[unit->block.value];
      for (std::uint32_t k = 0; k < block.op_count; ++k) {
        Step(1); const analysis::OpId id{block.first_op.value + k};
        const auto& op = graph.ops[id.value];
        const auto* store = std::get_if<analysis::ValueModuleWrite>(&op.operation);
        if (!store || op.life != analysis::ValueLife::kLive || store->slot.value >= slots || first[store->slot.value]) continue;
        first[store->slot.value] = id; declares[id.value] = 1;
      }
    }
    std::optional<analysis::DominatorTree> dominators;
    for (const auto& write : aliases.writes) {
      Step(1); const auto id = write.operation;
      if (declares[id.value]) continue;
      const auto slot = std::get<analysis::ValueModuleWrite>(graph.ops[id.value].operation).slot.value;
      Require(first[slot].has_value(), FamilyTreeError::kModules);
      const auto& declaration = graph.ops[first[slot]->value];
      const auto& op = graph.ops[id.value];
      if (declaration.block == op.block) { Require(declaration.order < op.order, FamilyTreeError::kModules); continue; }
      if (!dominators) {
        // The entry root is a phased graph: availability over Before/Commit.
        auto checked = analysis::VerifyPhasedValueFlow(graph, left_);
        Require(std::holds_alternative<analysis::PhasedValueFlowProof>(checked), FamilyTreeError::kModules);
        auto& proof = std::get<analysis::PhasedValueFlowProof>(checked);
        Admit(proof.allocated_bytes, 1); Step(proof.work);
        dominators.emplace(std::move(proof.dominators));
      }
      Require(dominators->Dominates({declaration.block.value}, {op.block.value}), FamilyTreeError::kModules);
    }
    return declares;
  }
  bool ProjectDefaults(FileFamily& family, const FunctionContext* root) {
    bool changed = false;
    for (std::size_t i = 0; i < family.members.size(); ++i) {
      Step(1); member_ = {static_cast<std::uint32_t>(i)};
      default_candidates_.reset(); defaults_proved_ = false;
      auto& member = family.members[i];
      Require(i == 0 || member.context.has_value(), FamilyTreeError::kContext);
      // A module entry has no callable signature to project. Its supplied tree
      // retains the original graph; children still use the same default pass.
      if (i == 0 && !root) continue;
      MethodTiming timing(member.function.Method(), member.function.Elapsed());
      const auto length = i == 0 ? root->Length() : member.context->Length();
      const auto& frame = i == 0 ? root->Frame() : member.context->Frame();
      const auto callable = i == 0 ? root->Callable() : member.context->Callable();
      if (const auto* phase = member.function.Phase()) {
        if (const auto& defaults = phase->ParameterDefaults()) {
          Require(defaults->Frame() == frame && defaults->Evidence().length == length,
                  FamilyTreeError::kContext);
        }
        timing.Finish();
        continue;
      }
      auto& values = member.function.Normal().values;
      if (length >= frame.parameters) {
        timing.Finish();
        continue;
      }
      auto parameters = Take<ParameterPlan, ParameterPlanError>(BuildParameterPlan(values.graph, frame.parameters, left_));
      Account(parameters);
      auto direct = Take<DefaultCandidates, DefaultCandidateError>(
          FindDefaultCandidates(values.graph, parameters, length, left_));
      Account(direct);
      std::optional<DefaultBody> projected;
      std::optional<RetainedCellParameterDefault> retained;
      // Use the literal evidence already retained by the family reader.
      // Moving a buffer that installs a method or accessor would also move
      // its creation/descriptor obligations, which the signature cannot own.
      const auto signature_objects_are_data = [&](const DefaultBody& body) {
        auto remaining = std::count_if(body.SignatureConstants().begin(),
            body.SignatureConstants().end(), [&](const auto& constant) {
              Step(1);
              return constant.kind == SignatureConstantKind::kObjectBuffer;
            });
        if (remaining == 0) return true;
        for (const auto& object : member.objects) {
          Step(1);
          if (object.site.value >= values.graph.input.sites.size()) return false;
          const auto operation = values.graph.input.sites[object.site.value];
          if (!operation || operation->value >= values.graph.ops.size() ||
              operation->value >= body.Graph().ops.size()) return false;
          if (values.graph.ops[operation->value].life != analysis::ValueLife::kLive ||
              body.Graph().ops[operation->value].life != analysis::ValueLife::kRemoved) continue;
          for (std::size_t key = 0; key < object.buffer.keys.size(); ++key) {
            Step(1);
            if (IsBufferMethod(object.buffer, key) || IsBufferAccessor(object.buffer, key))
              return false;
          }
          if (--remaining == 0) return true;
        }
        return false;
      };
      // A default no proof can move stays in the body; see the marker below.
      const auto attempt = [&](std::variant<DefaultBody, DefaultBodyError> built) {
        if (auto* body = std::get_if<DefaultBody>(&built)) {
          if (!body->Expressions() || signature_objects_are_data(*body))
            projected.emplace(std::move(*body));
          return;
        }
        const auto error = std::get<DefaultBodyError>(built);
        if (error == DefaultBodyError::kResourceLimit || error == DefaultBodyError::kWorkLimit) throw FamilyTreeFailure{member_, error};
      };
      if (direct.capture) {
        Require(values.cells && values.environments, FamilyTreeError::kContext);
        attempt(DefaultBody::BuildCaptured(values.graph,
            *values.environments, *values.cells, parameters, direct, length, left_));
      } else if (!direct.values.empty()) {
        attempt(DefaultBody::Build(values.graph, parameters, direct, length, left_));
      } else {
        auto expressions = Take<DefaultCandidates, DefaultCandidateError>(
            FindParameterExpressionCandidates(values.graph, parameters, length,
                                              left_));
        Account(expressions);
        if (!expressions.values.empty()) {
          // Register-only object initializers can keep their existing body
          // source. Captured defaults need the signature to initialize cells.
          attempt(DefaultBody::BuildExpressions(values.graph, parameters, expressions,
              length, left_, ParameterObjectPlacement::kKeepInBody));
        }
        if (!projected) {
          auto dead = DefaultBody::BuildDeadUndefined(values.graph, parameters, length, left_,
              values.cells ? &*values.cells : nullptr);
          if (auto* body = std::get_if<DefaultBody>(&dead)) projected.emplace(std::move(*body));
          else if (const auto error = std::get<DefaultBodyError>(dead);
              error == DefaultBodyError::kResourceLimit || error == DefaultBodyError::kWorkLimit)
            throw FamilyTreeFailure{member_, error};
        }
        if (projected) {
          defaults_proved_ = true;
        } else {
          if (!values.cells) goto length_marker;
          auto candidates =
              Take<CellDefaults, CellDefaultError>(FindCellDefaults(
                  values.graph, *values.cells, parameters, length, left_));
          Account(candidates);
          default_candidates_ = candidates.candidates.size();
          Require(values.environments.has_value(), FamilyTreeError::kContext);
          if (!candidates.candidates.empty()) {
            attempt(DefaultBody::BuildCell(
                values.graph, *values.environments, *values.cells,
                parameters, candidates, length, left_));
          }
          // The literal fast path only recognizes candidates. Its prefix
          // refusal does not rule out the joint cell initialization proof.
          if (!projected) {
            // A generator would delay body defaults until the first next().
            const auto* capture_cells = member.function.Cells();
            Require(capture_cells != nullptr, FamilyTreeError::kContext);
            const DefaultCaptureBindings body_bindings{*capture_cells, member.children};
            auto joint = DefaultBody::BuildCellParameter(
                values.graph, *values.environments, *values.cells, parameters,
                length, left_, IsGeneratorCallable(callable) ? nullptr : &body_bindings, &retained);
            if (const auto* error = std::get_if<DefaultBodyError>(&joint)) {
              if (*error == DefaultBodyError::kResourceLimit ||
                  *error == DefaultBodyError::kWorkLimit)
                throw FamilyTreeFailure{member_, *error};
              auto expressions = Take<DefaultCandidates, DefaultCandidateError>(
                  FindParameterExpressionCandidates(values.graph, parameters, length,
                                                    left_, &*values.cells));
              Account(expressions);
              if (!expressions.values.empty()) {
                const bool captured = std::any_of(expressions.values.begin(), expressions.values.end(),
                    [&](const auto& candidate) { Step(1); return candidate.cell.has_value(); });
                attempt(DefaultBody::BuildExpressions(values.graph, parameters,
                    expressions, length, left_, captured ? ParameterObjectPlacement::kSignature
                                                         : ParameterObjectPlacement::kKeepInBody));
              }
              if (!projected) goto length_marker;
            } else {
              // Signature and body creation ownership are checked independently;
              // parameter scope still rejects inaccessible body-local captures.
              projected.emplace(std::get<DefaultBody>(std::move(joint)));
            }
          }
          defaults_proved_ = true;
        }
      }
      length_marker:
      if (!projected) {
        // A rest formal owns the arity itself, and a generator's defaults run
        // at the call, which the body could only delay to the first next().
        bool rest = false;
        for (const auto& op : values.graph.ops) {
          Step(1);
          if (op.life != analysis::ValueLife::kLive) continue;
          if (const auto* item = std::get_if<analysis::ValueRestArguments>(&op.operation)) rest |= item->first_argument == length;
        }
        if (rest || IsGeneratorCallable(callable)) {
          timing.Finish();
          continue;
        }
        attempt(DefaultBody::BuildLengthMarker(values.graph, parameters, length, left_,
            retained ? &*retained : nullptr));
        if (!projected) {
          timing.Finish();
          continue;
        }
        defaults_proved_ = true;
      }
      auto& body = *projected;
      Admit(body.AllocatedBytes(), 1); Step(body.Work());
      // Retain the sealed residual owner for signature checks. The mutable
      // working copy is separately admitted before allocation and is never
      // passed off as the original input-correspondence graph.
      Admit(body.AllocatedBytes(), 1);
      const auto& residual = body.Graph();
      if (auto& descriptors = member.object_descriptors) {
        Step(descriptors->buffers.size());
        if (!descriptors->BindResidualConstants(values.graph, residual))
          throw FamilyTreeFailure{member_, SyntaxResolutionFailure{TreeConstantError::kObjectLiteral}};
      }
      Step(residual.blocks.size()); Step(residual.edges.size()); Step(residual.ops.size());
      Step(residual.values.size()); Step(residual.uses.size()); Step(residual.origins.size());
      Step(residual.exceptional_exits.size()); Step(residual.input.sites.size()); Step(residual.input.values.size());
      body.InstallWorkingGraph(values.graph, callable == CallableKind::kDerivedConstructor);
      family.members[i].function.SetDefaults(std::move(body));
      changed = true;
      auto environments = Take<analysis::ValueEnvironments, analysis::ValueEnvironmentError>(
          analysis::BuildValueEnvironments(values.graph, left_));
      Account(environments); values.environments = std::move(environments);
      auto cells = Take<CellPlan, CellError>(BuildCellPlan(values.graph, *values.environments, left_));
      Account(cells); values.cells = std::move(cells);
      auto modules = Take<ModuleGuards, ModuleGuardError>(
          member.function.Defaults()->Expressions()
              ? BuildParameterModuleGuards(
                    member.function.Normal().input, values.graph,
                    member.function.Defaults()->ExpressionInput(), left_)
              : BuildModuleGuards(member.function.Normal().input, values.graph,
                                  left_));
      Account(modules); values.modules = std::move(modules);
      timing.Finish();
    }
    return changed;
  }
  void Rebind(FileFamily& family, std::span<const FamilyCellDemand> demands = {}) {
    // Every residual revision is fixed before any creation edge is rebound.
    // This prevents a parent's cached binding from retaining a child's old
    // revision when that child's own defaults are projected later.
    const auto planned = Take<FamilyCellCost, CaptureCellFailure>(PlanFamilyCells(family, left_, demands));
    Admit(planned.RetainedBytes(), 1); Step(planned.work);
    for (auto& member : family.members) { Step(1); member.children.clear(); }
    for (std::size_t i = 1; i < family.members.size(); ++i) {
      Step(1); member_ = {static_cast<std::uint32_t>(i)};
      auto& child = family.members[i];
      Require(child.incoming.has_value() && child.incoming->parent.value < i, FamilyTreeError::kParent);
      auto& edge = *child.incoming;
      auto& parent = family.members[edge.parent.value];
      const auto child_work = child.function.Capture();
      const auto* phase = parent.function.Phase();
      Require((phase != nullptr) == edge.phase_operation.has_value(), FamilyTreeError::kParent);
      std::optional<PhasedCreationSite> occurrence;
      if (phase) {
        Require(lookup_ && child.context, FamilyTreeError::kContext);
        occurrence.emplace(PhasedCreationSite{*edge.phase_operation, edge.site, edge.creation});
      }
      auto cells = Take<CaptureCells, CaptureCellFailure>(phase ? BindPhasedCaptureCells(index_, *lookup_, phase->Phases(),
          phase->Body(), phase->Locals(), *occurrence, child_work, *child.context, left_, parent.function.Cells()) :
          BindCaptureCells(index_, parent.function.NormalCapture(), child_work,
              edge.site, edge.creation, left_));
      Account(cells);
      auto evaluation = Take<CapturedFunctionBinding, CaptureEvaluationFailure>(phase ?
          BindPhasedCaptureEvaluation(index_, *lookup_, phase->Phases(), phase->Body(), phase->Locals(), *occurrence,
              child_work, *child.context, cells, family.Owner(edge.parent), family.Owner(member_), left_, parent.function.Cells()) :
          BindCaptureEvaluation(index_, parent.function.NormalCapture(),
              child_work, edge.site, edge.creation, cells, family.Owner(edge.parent), family.Owner(member_), left_));
      Account(evaluation);
      Require(parent.children.size() < parent.children.capacity(), FamilyTreeError::kParent);
      evaluation.binding.property = edge.creation.property;
      Require(parent.children.empty() || parent.children.back().Key() < evaluation.binding.Key(), FamilyTreeError::kParent);
      parent.children.push_back(std::move(evaluation.binding));
      edge.cells = std::move(cells);
    }
  }
  [[noreturn]] void DeferredFailure(const FileFamily& family, std::size_t parent,
      DeferredCellError reason, const DeferredCellInitialization* entry) const {
    FamilyTreeFailure failure{{static_cast<std::uint32_t>(parent)}, FamilyTreeError::kDeferredCell};
    failure.deferred = DeferredCellEvidence{reason};
    if (parent < family.members.size()) {
      const auto& function = family.members[parent].function;
      failure.method = function.Method(); failure.deferred->creator = function.Method();
      if (entry) {
        failure.deferred->cell = entry->cell;
        failure.deferred->store = OperationLocation(function.Graph(), entry->store, function.Method());
      }
      // Only executed once, on refusal. Find the actual incoming edge that
      // carries this store; unrelated siblings never become diagnostic owners.
      for (const auto& child : family.members) {
        if (!child.incoming || child.incoming->parent.value != parent) continue;
        const auto& cells = child.incoming->cells;
        for (const auto& cell : cells.deferred) if (entry && cell == *entry) {
          failure.deferred = DescribeDeferredFailure(reason, function.Graph(), function.Cells(), cells,
              entry, child.function.Capture().Input().Captures());
          throw failure;
        }
      }
    }
    throw failure;
  }
  template<class T> [[noreturn]] void Fail(T error) const {
    FamilyTreeFailure failure{member_, std::move(error), default_candidates_, defaults_proved_};
    if constexpr (std::is_same_v<T, MethodTimeout>)
      failure.method = std::get<MethodTimeout>(failure.cause).method;
    throw failure;
  }
  void Require(bool ok, FamilyTreeError error) const { if (!ok) Fail(error); }
  void Step(std::uint64_t work) {
    MethodTiming::Poll();
    Require(work <= left_.work, FamilyTreeError::kWorkLimit); left_.work -= work;
  }
  void Admit(std::size_t count, std::size_t width) {
    Require(count <= left_.bytes / width, FamilyTreeError::kResourceLimit); left_.bytes -= count * width;
  }
  template<class T> void Reserve(std::vector<T>& values, std::size_t count) {
    Admit(count, sizeof(T)); values.reserve(count); Admit(values.capacity() - count, sizeof(T));
  }
  template<class T> void Account(const T& value) { Admit(value.allocated_bytes, 1); Step(value.work); }
  template<class T, class E> T Take(std::variant<T, E> result) {
    if (const auto* error = std::get_if<E>(&result)) Fail(*error);
    return std::get<T>(std::move(result));
  }
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  analysis::SemanticBudget initial_, left_;
  const RecordModuleContext* modules_;
  ModuleOwnerId module_owner_;
  const abc::MethodLookup* lookup_;
  RecoveryMode recovery_;
  DescendantClasses classes_;
  bool deferred_classes_ = false;
  FamilyId member_{0};
  std::optional<std::size_t> default_candidates_;
  bool defaults_proved_ = false;
  std::vector<std::vector<std::optional<ReceiverCell>>> receiver_cells_;
  std::vector<ReceiverScopes> receiver_scopes_;
};

void LocateTimeout(FamilyTreeFailure& failure, const FileFamily& family, const FunctionContext& root) {
  const auto* timeout = std::get_if<MethodTimeout>(&failure.cause);
  const auto i = failure.member.value;
  if (!timeout || i >= family.members.size() || timeout->method != family.members[i].function.Method())
    return;
  const auto& member = family.members[i];
  if (failure.member != FileFamily::kRoot) {
    const auto* site = member.context ? member.context->CreationSite() : nullptr;
    if (!site || !member.incoming || member.incoming->parent.value >= i ||
        site->target != timeout->method ||
        site->creator != family.members[member.incoming->parent.value].function.Method()) return;
    failure.timeout_creation = FamilyTreeFailure::TimeoutCreation{site->creator, site->pc};
  }
  failure.family_root = root.Target();
}
std::uint64_t RebaseFamilyOwners(FileFamily& family, FunctionOwnerId first,
                                 analysis::SemanticBudget budget) {
  const auto old = family.first_owner.value;
  const auto count = family.members.size();
  if (count == 0 || count - 1 > UINT32_MAX - first.value)
    throw FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
  const auto step = [&] {
    MethodTiming::Poll();
    if (!budget.work) throw FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kWorkLimit};
    --budget.work;
  };
  const auto work = budget.work;
  for (std::size_t i = 0; i < count; ++i) {
    step();
    for (auto& child : family.members[i].children) {
      step();
      const auto offset = std::uint64_t{child.child.value} - old;
      if (offset <= i || offset >= count)
        throw FamilyTreeFailure{{static_cast<std::uint32_t>(i)}, FamilyTreeError::kParent};
      child.child = {first.value + static_cast<std::uint32_t>(offset)};
    }
  }
  family.first_owner = first;
  family.next_class_owner = std::uint64_t{first.value} + count;
  return work - budget.work;
}
}  // namespace
FamilyTreeInput::FamilyTreeInput(FileFamily family,std::size_t bytes,std::uint64_t work,
    std::unique_ptr<DescendantClasses> classes, bool deferred_classes)
    :classes_(std::move(classes)),family_(std::move(family)),bytes_(bytes),work_(work),deferred_classes_(deferred_classes){}
FamilyTreeInput::FamilyTreeInput(FamilyTreeInput&&) noexcept=default;
FamilyTreeInput::~FamilyTreeInput()=default;
std::size_t FamilyTreeInput::OwnerCount() const {
  return classes_?classes_->owner_end-family_.first_owner.value:family_.members.size();
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyTreeInput::PlaceClassOwners(
    FunctionOwnerId first, DescendantClasses&& classes, analysis::SemanticBudget budget) {
  try {
    if (classes_ || deferred_classes_ != !classes.creators.empty() ||
        classes.owner_end < std::uint64_t{first.value} + family_.members.size() ||
        (deferred_classes_ && classes.creators.size() != family_.members.size()))
      return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kContext};
    const auto work = RebaseFamilyOwners(family_, first, budget);
    if (!deferred_classes_) return FamilyCellCost{0, work};
    if (budget.bytes < sizeof(DescendantClasses))
      return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
    classes_ = std::make_unique<DescendantClasses>(std::move(classes));
    deferred_classes_ = false;
    return FamilyCellCost{sizeof(DescendantClasses), work};
  } catch (const FamilyTreeFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit}; }
}
std::variant<FamilyTreeInput, FamilyTreeFailure> FamilyTreeInput::Prepare(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, FileFamily family,
    const FunctionContext& root, analysis::SemanticBudget budget,
    const RecordModuleContext* modules, ModuleOwnerId owner,
    const abc::MethodLookup* lookup, RecoveryMode recovery,
    ClassCreator creator, const CaptureStorage* creator_storage,
    const GlobalScope* globals, FamilyClassMode class_mode, ClassRootBinding root_binding) {
  try {
    FamilyTrees builder(file, header, index, budget, modules, owner, lookup, recovery);
    builder.Prepare(family, &root, creator, creator_storage, globals, false, class_mode, root_binding);
    auto classes = builder.TakeClasses();
    const auto cost = builder.Cost();
    return FamilyTreeInput(std::move(family), cost.allocated_bytes, cost.work,
        std::move(classes), builder.DeferredClasses());
  } catch (const FamilyTreeFailure& error) {
    auto located = error;
    if (!located.method && error.member.value < family.members.size())
      located.method = family.members[error.member.value].function.Method();
    LocateTimeout(located, family, root);
    return located;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
std::variant<FamilyCellCost, FamilyTreeFailure> RebindFamilyCellDemands(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, FileFamily& family, std::span<const FamilyCellDemand> demands,
    analysis::SemanticBudget budget) {
  try {
    return FamilyTrees(file, header, index, budget, nullptr, {}, &lookup,
        RecoveryMode::kCompleteOnly).RebindRequirements(family, demands);
  } catch (const FamilyTreeFailure& error) { return error;
  } catch (const MethodTimeout& timeout) { return FamilyTreeFailure{FileFamily::kRoot, timeout};
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) { return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kResourceLimit}; }
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyTreeInput::RebindRequirements(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, std::span<const FamilyCellDemand> demands, analysis::SemanticBudget budget) {
  if (!deferred_classes_ || family_.root_capture)
    return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kContext};
  return RebindFamilyCellDemands(file, header, index, lookup, family_, demands, budget);
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyTreeInput::BindCreator(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const FunctionContext& root, ClassCreator creator,
    const CaptureStorage* storage, analysis::SemanticBudget budget) {
  // The root binding uses the fixed graph and demand plan; nested layout
  // attachment is still required before this input can build syntax.
  if (family_.members.empty() || !root.HasClassCaptureRoot())
    return FamilyTreeFailure{{0},FamilyTreeError::kContext};
  auto bound=BindClassRootCaptureCells(file,header,index,lookup,creator,
      family_.members.front().function.Capture(),root,budget,storage);
  if (const auto* error=std::get_if<CaptureCellFailure>(&bound)) return FamilyTreeFailure{{0},*error};
  auto cells=std::get<CaptureCells>(std::move(bound));
  if(cells.work>budget.work || cells.targets.size()>budget.work-cells.work) return FamilyTreeFailure{{0},FamilyTreeError::kWorkLimit};
  for(const auto& target:cells.targets)
    if(!std::holds_alternative<ParentCell>(target.target))
      return FamilyTreeFailure{{0},CaptureEvaluationFailure{CaptureEvaluationError::kOuterCapture}};
  cells.work+=cells.targets.size();
  if (cells.allocated_bytes>budget.bytes) return FamilyTreeFailure{{0},FamilyTreeError::kResourceLimit};
  if (cells.work>budget.work) return FamilyTreeFailure{{0},FamilyTreeError::kWorkLimit};
  budget.bytes-=cells.allocated_bytes;budget.work-=cells.work;
  auto verified=VerifyClassRootCaptureCells(file,header,index,lookup,creator,
      family_.members.front().function.Capture(),root,cells,budget,storage);
  if (const auto* error=std::get_if<CaptureCellFailure>(&verified)) return FamilyTreeFailure{{0},*error};
  if (family_.root_modules) {
    // The early class census can run before its creator moves into the
    // family. Rebind the module-parent view at the verified occurrence.
    const auto* parent = creator.Normal();
    const auto site = creator.Site(root);
    if (!parent || !site || *site != family_.root_modules->creation)
      return FamilyTreeFailure{{0}, FamilyTreeError::kContext};
    family_.root_modules.emplace(ParentModuleInput{parent->input, *site});
  }
  const FamilyCellCost cost{cells.allocated_bytes,cells.work+std::get<std::uint64_t>(verified)};
  // An empty binding is still tied to the actual creator; the final enclosure
  // and write verifier must inspect it, not infer closedness from missing reads.
  family_.root_capture.emplace(std::move(cells));
  return cost;
}
std::variant<ConstructedFamily, FamilyTreeFailure> FamilyTreeInput::Build(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const FunctionContext& root, analysis::SemanticBudget budget, const RecordModuleContext* modules,
    ModuleOwnerId owner, const abc::MethodLookup* lookup, RecoveryMode recovery,
    const ExternalFamilyCapture* external, const GlobalScope* globals, std::u16string_view sendable_class_name,
    bool retire_inputs) && {
  if (deferred_classes_) return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kContext};
  // A nested class may have consumed the caller's reserve while preparing
  // its member. Check the same physical reserve before the large tree frame.
  if (root.ClassContext() && !ClassStackAvailable())
    return FamilyTreeFailure{.member = FileFamily::kRoot,
        .cause = FamilyTreeError::kResourceLimit, .method = root.Target()};
  FamilyTrees builder(file,header,index,budget,modules,owner,lookup,recovery);
  try { return builder.Build(family_, &root, {}, external, globals, classes_.get(), nullptr,
                            sendable_class_name, retire_inputs);
  } catch (const FamilyTreeFailure& error) {
    auto located = error;
    const auto member = std::get_if<FamilyWriteFailure>(&error.cause)
        ? std::get<FamilyWriteFailure>(error.cause).member : error.member;
    if (!located.method && member.value < family_.members.size()) located.method = family_.members[member.value].function.Method();
    located.family_root=root.Target();located.first_owner=family_.first_owner;located.reserved_owners=OwnerCount();
    LocateTimeout(located, family_, root);
    const auto cost=builder.Cost();located.allocated_bytes=cost.allocated_bytes;located.work=cost.work;
    if(const auto* tree=std::get_if<FunctionTreeFailure>(&located.cause)) {
      // Resource/work failures are terminal. Only a local body-tree refusal
      // can reuse an independently safe earlier omission of that same member.
      if(tree->kind!=FunctionTreeError::kResourceLimit && tree->kind!=FunctionTreeError::kWorkLimit &&
          member.value<family_.members.size() && located.method==family_.members[member.value].function.Method())
        if(const auto* phase=family_.members[member.value].function.Phase())
          located.omission_refusal=phase->OmissionRefusal();
      if(tree->allocated_bytes>budget.bytes-located.allocated_bytes)
        return FamilyTreeFailure{member,FamilyTreeError::kResourceLimit};
      if(tree->work>budget.work-located.work)
        return FamilyTreeFailure{member,FamilyTreeError::kWorkLimit};
      located.allocated_bytes+=tree->allocated_bytes;located.work+=tree->work;
    }
    return located;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
std::variant<ConstructedFamily, FamilyTreeFailure> BuildFileFamilyTrees(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, FileFamily family, const FunctionContext& root,
    analysis::SemanticBudget budget, const RecordModuleContext* modules, ModuleOwnerId module_owner,
    const abc::MethodLookup* lookup, RecoveryMode recovery, const ExternalFamilyCapture* external,
    const GlobalScope* globals) {
  try {
    FamilyTrees builder(file, header, index, budget, modules, module_owner, lookup, recovery);
    builder.Prepare(family, &root,
                    external ? external->creator : ClassCreator{},
                    external ? external->storage : nullptr, globals, false);
    // A CommonJS bundle can keep thousands of input graphs live while it
    // accumulates verified trees. The incremental write verifier releases a
    // subtree's private input once all its descendants have been checked.
    const auto* entry = root.EntryContext();
    const bool retire_inputs = recovery == RecoveryMode::kCompleteOnly &&
        entry && entry->Kind() == RecordEntryKind::kCommonJs;
    return builder.Build(family, &root, {}, external, globals, nullptr, nullptr, {}, retire_inputs);
  } catch (const FamilyTreeFailure& error) {
    auto located = error;
    const auto member = std::get_if<FamilyWriteFailure>(&error.cause)
        ? std::get<FamilyWriteFailure>(error.cause).member : error.member;
    if (!located.method && member.value < family.members.size()) located.method = family.members[member.value].function.Method();
    return located;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
std::variant<PreparedRecordFamily, FamilyTreeFailure, CreatorClassFailure> PrepareRecordFamilyTrees(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    FileFamily& family, analysis::SemanticBudget budget, const abc::MethodLookup& lookup,
    const GlobalScope* globals, CreatorClassInput* entry_class, CreatorClasses* entry_plan) {
  try {
    family.next_class_owner = std::uint64_t{family.first_owner.value} + family.members.size();
    if (entry_plan && !entry_plan->tasks.empty()) {
      const auto& owners = entry_plan->tasks.back().owners;
      if (!owners) return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kContext};
      family.next_class_owner = owners->end;
    }
    FamilyTrees builder(file, header, index, budget, nullptr, {}, &lookup, RecoveryMode::kCompleteOnly);
    builder.Prepare(family, nullptr, nullptr, nullptr, globals, true, FamilyClassMode::kRetainRoot,
        ClassRootBinding::kBind, entry_class, entry_plan);
    PreparedRecordFamily prepared{builder.ReleaseClasses(), builder.Cost()};
    if (entry_plan) {
      entry_class->storage = family.members.front().function.Storage();
      auto bound = BindCreatorClasses(file, header, index, lookup, entry_class->creator,
          entry_class->storage, *entry_plan,
          {budget.bytes - prepared.cost.allocated_bytes, budget.work - prepared.cost.work});
      if (const auto* error = std::get_if<CreatorClassFailure>(&bound)) return *error;
      const auto cost = std::get<CreatorClassCost>(bound);
      prepared.cost.allocated_bytes += cost.allocated_bytes;
      prepared.cost.work += cost.work;
    }
    return prepared;
  } catch (const CreatorClassFailure& failure) { return failure;
  } catch (FamilyTreeFailure failure) {
    if (!failure.method && failure.member.value < family.members.size())
      failure.method = family.members[failure.member.value].function.Method();
    return failure;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
std::variant<ConstructedFamily, FamilyTreeFailure> BuildRecordFamilyTrees(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, FileFamily family, FamilyMember entry, DescendantClasses& classes,
    analysis::SemanticBudget budget, const RecordModuleContext* modules, ModuleOwnerId module_owner,
    const abc::MethodLookup* lookup, const GlobalScope* globals) {
  try {
    FamilyTrees builder(file, header, index, budget, modules, module_owner, lookup, RecoveryMode::kCompleteOnly);
    // A prebuilt module or script entry participates in the same incremental
    // write check. A closed subtree releases private inputs after the capture
    // edges and original creation barriers have all been verified.
    return builder.Build(family, nullptr, std::move(entry), nullptr, globals, &classes, nullptr, {}, true);
  } catch (const FamilyTreeFailure& error) {
    auto located = error;
    const auto member = std::get_if<FamilyWriteFailure>(&error.cause)
        ? std::get<FamilyWriteFailure>(error.cause).member : error.member;
    if (!located.method && member.value < family.members.size()) located.method = family.members[member.value].function.Method();
    return located;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit};
  } catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
std::variant<FamilyCellCost, FamilyTreeFailure> PrepareClassInitializerSignatures(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, FileFamily& family, analysis::SemanticBudget budget) {
  try {
    FamilyTrees builder(file, header, index, budget, nullptr, {}, &lookup, RecoveryMode::kCompleteOnly);
    return builder.PrepareInitializerSignatures(family);
  } catch (FamilyTreeFailure failure) {
    if (!failure.method && failure.member.value < family.members.size())
      failure.method = family.members[failure.member.value].function.Method();
    return failure;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
    catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
std::variant<ConstructedFamily, FamilyTreeFailure> BuildClassInitializerFamilyTrees(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    FileFamily& family, FamilyMember entry, const ClassInitializerFamilyRoot& initializer,
    analysis::SemanticBudget budget, const RecordModuleContext* modules, ModuleOwnerId owner,
    const abc::MethodLookup& lookup, const GlobalScope* globals, DescendantClasses* classes) {
  // The creator may have moved since discovery. Rebind its borrowed module
  // input for this build and preserve the original analysis owner range.
  // The prebuilt root already uses the checked class enclosure. Keep its
  // original capture proof outside the ordinary external-root tree path.
  struct RestoreInput {
    FileFamily& family;
    FunctionOwnerId first;
    std::uint64_t next;
    std::optional<CaptureCells> capture;
    ~RestoreInput() {
      family.first_owner = first;
      family.next_class_owner = next;
      family.root_modules.reset();
      family.root_capture = std::move(capture);
    }
  } restore{family, family.first_owner, family.next_class_owner,
            std::exchange(family.root_capture, std::nullopt)};
  if (const auto* creator = initializer.creator.Normal()) {
    const auto site = initializer.creator.Site(initializer.context);
    if (!site) return FamilyTreeFailure{FileFamily::kRoot, FamilyTreeError::kContext};
    family.root_modules.emplace(ParentModuleInput{creator->input, *site});
  }
  try {
    // The root AST has already moved into the reserved range. Move each
    // descendant's outgoing creation IDs into that same namespace before
    // building its AST. The capture/operand witnesses remain graph-local.
    const auto work = RebaseFamilyOwners(family, entry.tree.owner, budget);
    budget.work -= work;
    FamilyTrees builder(file, header, index, budget, modules, owner, &lookup, RecoveryMode::kCompleteOnly);
    auto built = builder.Build(family, nullptr, std::move(entry), nullptr, globals, classes, &initializer);
    built.work += work;
    return built;
  } catch (FamilyTreeFailure failure) {
    if (!failure.method && failure.member.value < family.members.size())
      failure.method = family.members[failure.member.value].function.Method();
    return failure;
  } catch (const std::bad_alloc&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
    catch (const std::length_error&) { return FamilyTreeFailure{{0}, FamilyTreeError::kResourceLimit}; }
}
}  // namespace abcd::source

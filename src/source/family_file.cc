// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_installation.h"
#include "family_file.h"
#include "closure_frame.h"
#include "commonjs_carry.h"
#include "module_head.h"
#include "abcd/source/module_enclosure.h"

#include <algorithm>
#include <limits>
#include <new>
#include <set>
#include <stdexcept>
#include <type_traits>

#include "abcd/analysis/transparent_rethrow.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/global_reference.h"
#include "class_self_deferred.h"
#include "class_self_initialization_file.h"
#include "creator_classes.h"
#include "effect_order.h"
#include "family_cells.h"
#include "generator_completion.h"
#include "module_aliases.h"
#include "phased_capture_evaluation.h"
#include "../analysis/value_phi.h"
#include "../analysis/value_columns.h"

namespace abcd::source {
void FamilyFunction::RetirePrivateInput() {
  if (std::holds_alternative<RetiredInput>(input_) || Defaults()) return;
  const RetiredInput stamp{Identity(), Method(), Record()};
  if (auto* normal = std::get_if<FileFunction>(&input_))
    WorkerContext::Current().ValueRows().Retire(normal->values.graph);
  input_.emplace<RetiredInput>(stamp);
}

namespace {
using Error = FamilyFileError;
struct CaptureCreation {
  FamilyId parent;
  analysis::InstructionId site;
  bool module_sendable_head = false;
  std::optional<analysis::EnvironmentRef> ordinary_environment;
};
struct FrameCreator {
  ClassCreator creator;
  analysis::InstructionId site;
  std::optional<analysis::EnvironmentRef> ordinary_environment;
};
enum class SendableStorageAccess : std::uint8_t { kRead, kWrite };
// literal: next object-literal method of the current object site (Children()[next]).
struct FamilyCursor {
  FamilyId member;
  abc::MethodPosition method;
  std::size_t next = 0;
  std::uint32_t literal = 0;
  bool carried_environment = false;
  std::optional<analysis::CapturedDepth> private_depth{};
};
class FamilyReader {
 public:
  FamilyReader(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
      RouteInputIdentity identity, const RecordModuleContext* modules, ModuleOwnerId module_owner)
      : file_(file), header_(header), index_(index), lookup_(lookup), roles_(roles), sites_(sites),
        identity_(identity), modules_(modules), module_owner_(module_owner) {}

  FileFamily Read(abc::MethodPosition root, const FunctionContext* owner,
                  FamilyClassMode classes,
                  const ParentModuleInput* root_modules,
                  FunctionOwnerId first_owner, ClassCreator root_creator,
                  const analysis::ClassMethodSites* class_sites,
                  const CaptureStorage* root_storage,
                  ClassRootBinding root_binding,
                  FamilySourceDestination destination, IteratorSurface iterator_surface,
                  LexicalBindingMode lexical_bindings,
                  const SendableModuleSlots* sendable_slots, const ClassPrivateInstallation* private_class,
                  PrivateEntryAttempt* private_entry, std::optional<abc::MethodPosition> module_entry,
                  const ClassPrivateFieldSites* template_fields, EntryFrameAttempt* entry_frame) {
    private_entry_ = private_entry;
    class_sites_ = class_sites;
    class_mode_ = classes;
    iterator_surface_ = iterator_surface;
    result_.lexical_bindings = lexical_bindings;
    result_.first_owner = first_owner;
    result_.class_roles=&roles_; result_.class_functions=&sites_; result_.class_sites=class_sites;
    Require(root.value < index_.methods.size(), Error::kMethod);
    const auto& entry = index_.methods[root.value];
    common_js_carry_ = classes == FamilyClassMode::kRetainDescendants &&
        lexical_bindings == LexicalBindingMode::kStrict &&
        CommonJsCarryRoot(owner, modules_, file_, entry.owner_offset, destination);
    if (destination == FamilySourceDestination::kCommonJs && common_js_carry_) result_.destination = destination;
    if (IsModuleFamilyDestination(destination) &&
        identity_.contract == SourceContract::kLanguageSourceV10 && modules_ &&
        modules_->ForOwner(file_, entry.owner_offset))
      result_.destination = destination;
    if (destination == FamilySourceDestination::kArkTsScript &&
        GlobalScripts(identity_.contract) && modules_ &&
        modules_->GlobalScriptOwner(file_, entry.owner_offset))
      result_.destination = destination;
    method_ = entry.offset;
    root_ = method_;
    const auto root_site = (root_creator.Phase() || (sendable_slots && root_creator)) && owner
        ? root_creator.Site(*owner) : std::nullopt;
    if (sendable_slots) {
      // The class context is resolved from this original creator, not from the
      // target's declared record alone. Ark RuntimeCreateSharedClass and
      // DefineMethodInLiteral copy this module's head into the cloned module;
      // ordinary descendants keep their creator's module. The slot census
      // excludes later head replacement in either lineage.
      Require(root_site && IsModuleFamilyDestination(result_.destination) &&
          owner->HasClassCaptureRoot() && owner->Identity() == sendable_slots->identity &&
          root_creator.Identity() == sendable_slots->identity && sendable_slots->identity == identity_ &&
          root_creator.Record() == sendable_slots->record && entry.owner_offset == sendable_slots->record,
          Error::kOccurrence);
      const auto creator_method = root_creator.Method();
      if (const auto* site = owner->ConstructorSite()) Require(site->creator == creator_method, Error::kOccurrence);
      else if (const auto* site = owner->ClassSite()) Require(site->creator == creator_method, Error::kOccurrence);
      else {
        const auto* creation = owner->CreationSite();
        Require(creation && creation->creator == creator_method, Error::kOccurrence);
      }
      result_.sendable_slots = *sendable_slots;
      // Ordinary methods keep the creator's module. A clone made directly in
      // the module body must copy the already installed head at its own site.
      // Descendant creators are admitted with the same lineage by their family.
      const auto* phase = root_creator.Phase();
      inherited_sendable_head_ = owner->ModuleDomain() == analysis::ModuleDomain::kOrdinary ||
          !phase || !phase->IsModuleEntry() || SharesModuleHeadAt(*phase, *root_site);
    }
    const auto inherited = root_site && root_creator.Phase()
        ? root_creator.Phase()->ModuleInputBefore(*root_site) : std::nullopt;
    const auto class_site = owner
        ? OrdinaryClassCaptureSite(root_creator, *owner, entry.owner_offset, root_site) : std::nullopt;
    if (class_site) class_frame_creator_.emplace(FrameCreator{root_creator, *class_site});
    const auto entry_frames = [&]() -> analysis::EntryFrameCount {
      if (class_site) return EntryFramesFor(root_creator, *class_site);
      if ((module_entry == root || (owner && owner->IsModuleEntry())) &&
          modules_ && modules_->OrdinarySynchronous(file_, entry.owner_offset))
        return {0, analysis::EntryFrameCoverage::kModuleChain};
      return {};
    }();
    std::optional<ClassPrivateFieldScope> private_scope;
    auto function = [&] {
      ClassPrivateFieldSites fields;
      if (private_class) {
        Require(owner && root_creator.PrivateProof(), Error::kOccurrence);
        auto bound = ReadClassPrivateFieldSites(root_creator, *owner, *private_class);
        if (const auto* error = std::get_if<ClassInitializerError>(&bound)) Fail(*error);
        fields = std::get<ClassPrivateFieldSites>(std::move(bound));
        private_scope = fields.scope;
      }
      // A detached member borrows the checked installation window.
      // Rebase it at each actual closure creation just like a class member.
      if (template_fields) {
        Require(!private_class && owner && owner->ClassContext() && owner->ClassContext()->PrivateFieldOwner(),
            Error::kOccurrence);
        const auto expected = owner->ClassContext()->PrivateFieldOwner();
        for (const auto& field : template_fields->sites)
          Require(expected == std::pair{field.field.creator, field.field.creation}, Error::kOccurrence);
        private_scope = template_fields->scope;
        if (private_scope)
          Require(private_scope->proof && private_scope->window && expected ==
              std::pair{private_scope->creator, private_scope->creation}, Error::kOccurrence);
      }
      const auto& root_fields = template_fields ? template_fields->sites : fields.sites;
      auto root_body = ReadMethod(root, owner, entry_frames, InputCaptureMode::kConditional,
          root_modules, inherited ? &*inherited : nullptr, false, {}, root_fields, root_creator, class_site, private_class,
          module_entry == root ? entry_frame : nullptr);
      return root_body;
    }();
    if (!function.Phase() && modules_ && classes == FamilyClassMode::kRetainRoot) {
      auto qualified = ModuleCapturePrefix::Build(file_,header_,index_,lookup_,index_.methods[root.value],
          *modules_,function.Normal().input);
      if (const auto* error=std::get_if<ModulePrefixError>(&qualified)) {
        if (*error==ModulePrefixError::kResourceLimit) Fail(Error::kResourceLimit);
        if (*error==ModulePrefixError::kWorkLimit) Fail(Error::kWorkLimit);
        Fail(*error==ModulePrefixError::kChanged ? abc::MetadataError::kFileChanged : abc::MetadataError::kRead);
      }
      function.Normal().module_capture_prefix=std::get<std::optional<ModuleCapturePrefix>>(std::move(qualified));
    }
    if (root_modules) result_.root_modules.emplace(*root_modules);
    Add(std::move(function), {}, {}, root);
    result_.members.front().entry_frames = entry_frames;
    result_.members.front().module_sendable_head = inherited_sendable_head_ || (owner && owner->IsModuleEntry());
    if (private_scope) stack_.back().private_depth = private_scope->depth;
    while (!stack_.empty()) {
      const auto cursor = stack_.back();
      const auto& parent = result_.members[cursor.member.value].function;
      method_ = parent.Method(); parent_.reset(); pc_.reset();
      if (cursor.next == parent.Children().size()) {
        active_.erase(cursor.method); stack_.pop_back(); continue;
      }
      const auto site = parent.Children()[cursor.next];
      RequireCreation(site.value < parent.Body().instructions.size(), FamilyCreationCheck::kBodySite, parent, cursor.member, site);
      parent_ = parent.Method(); pc_ = parent.Body().instructions[site.value].offset;
      RequireCreation(site.value < parent.Instructions().size(), FamilyCreationCheck::kSemanticSite, parent, cursor.member, site);
      pc_ = parent.Instructions()[site.value].origin.value_or(*pc_);
      const auto& operation = parent.Instructions()[site.value].operation;
      // An object site stays current until each indexed literal method has
      // been read as its own occurrence, in key order; the DFS is unchanged.
      const auto* buffered = std::get_if<analysis::BufferedObjectCreation>(&operation);
      std::optional<analysis::FunctionSiteId> literal_method;
      if (buffered && cursor.literal != 0) {
        const auto methods = sites_.FindLiteral(*parent_, *pc_);
        if (cursor.literal - 1 == methods.size()) {
          ++stack_.back().next; stack_.back().literal = 0; continue;
        }
        literal_method = methods[cursor.literal - 1]; ++stack_.back().literal;
      } else if (!buffered) ++stack_.back().next;
      auto& member = result_.members[cursor.member.value];
      const bool prepared_record_root=cursor.member==FileFamily::kRoot && class_mode_==FamilyClassMode::kRetainRoot && !parent.Phase();
      // The existing explicit family DFS owns the creator occurrence. Discover
      // its class work only at the actual barrier, preserving first-failure order.
      if (!member.class_projection && class_sites_ && !prepared_record_root &&
          std::holds_alternative<analysis::ClassCreation>(operation)) {
        PrepareClassProjection(member, cursor.member, root_binding);
      }
      if (member.class_projection) {
        const auto& graph = parent.Graph();
        RequireCreation(site.value < graph.input.sites.size() && graph.input.sites[site.value], FamilyCreationCheck::kProjectionSite, parent, cursor.member, site);
        const auto current = *graph.input.sites[site.value];
        RequireCreation(current.value < graph.ops.size(), FamilyCreationCheck::kProjectionOperation, parent, cursor.member, site);
        const auto& op = graph.ops[current.value];
        RequireCreation(op.life == analysis::ValueLife::kLive, FamilyCreationCheck::kProjectionLive, parent, cursor.member, site);
        auto creation = std::holds_alternative<analysis::ClassCreation>(operation) ?
            std::optional<analysis::OpId>{current} : std::nullopt;
        if (!creation && !member.class_projection->owners.empty()) creation = member.class_projection->owners[current.value];
        if (creation) {
          RequireCreation(creation->value < graph.ops.size() &&
              std::holds_alternative<analysis::ValueClassCreation>(graph.ops[creation->value].operation), FamilyCreationCheck::kProjectionOwner, parent, cursor.member, site, creation);
          // A phased private-name installation captures the environment but
          // belongs to the class, with no independently callable child.
          bool installation = false;
          if (const auto* names = std::get_if<analysis::CreatePrivateNames>(&operation)) {
            const auto* phase = parent.Phase();
            const auto* proof = phase ? ClassCreator{*phase}.PrivateClassAt(*creation) : nullptr;
            const auto* value = std::get_if<analysis::CreatePrivateNames>(&op.operation);
            installation = proof && proof->Installation() == current && value && *value == *names;
          }
          RequireCreation(installation || std::holds_alternative<analysis::ClassCreation>(operation) ||
              (std::holds_alternative<analysis::FunctionCreation>(operation) &&
               std::get<analysis::FunctionCreation>(operation).kind == analysis::CreationKind::kMethod), FamilyCreationCheck::kProjectionKind, parent, cursor.member, site, creation);
          AppendRoom(member.classes); member.classes.push_back({site, current, *creation});
          continue;
        }
      }
      if (buffered && !literal_method) {
        // Capture barriers are not all function edges. The shared literal
        // reader validates every key/value; method entries must match the
        // file's indexed literal occurrences exactly, then each is read below.
        // Keep the original barrier intact and retain its discharge evidence.
        const MethodConstants constants(file_, header_, index_, *parent_);
        auto parsed = ReadObjectBuffer(*buffered, *pc_, constants, ObjectBufferMode::kDescriptors);
        if (const auto* error = std::get_if<BodyEmitFailure>(&parsed)) Fail(*error);
        auto buffer = std::get<ObjectBuffer>(std::move(parsed));
        bool accessors = false;
        for (std::size_t key = 0; key < buffer.keys.size(); ++key) {
          accessors |= IsBufferAccessor(buffer, key);
        }
        if (accessors) {
          ObjectDescriptors(member);
          const auto& graph = parent.Graph();
          RequireCreation(site.value < graph.input.sites.size() && graph.input.sites[site.value],
              FamilyCreationCheck::kProjectionSite, parent, cursor.member, site);
          const auto allocation = *graph.input.sites[site.value];
          const auto& buffers = member.object_descriptors->buffers;
          const auto found = std::lower_bound(buffers.begin(), buffers.end(), allocation,
              [&](const auto& buffer, auto id) { return buffer.allocation < id; });
          RequireCreation(found != buffers.end() && found->allocation == allocation && found->buffer,
              FamilyCreationCheck::kProjectionOwner, parent, cursor.member, site);
        }
        const auto methods = sites_.FindLiteral(*parent_, *pc_);
        std::size_t matched = 0;
        for (std::size_t key = 0; key < buffer.keys.size(); ++key) {
          if (!IsBufferMethod(buffer, key)) continue;
          const auto* indexed = matched < methods.size() ? sites_.At(methods[matched]) : nullptr;
          RequireCreation(indexed && indexed->property == key &&
              std::get<abc::EntityOffset>(buffer.literal.entries[buffer.values[key] - 1].value) == indexed->target,
              FamilyCreationCheck::kLiteralMethod, parent, cursor.member, site);
          ++matched;
        }
        RequireCreation(matched == methods.size(), FamilyCreationCheck::kLiteralMethod, parent, cursor.member, site);
        auto& objects = result_.members[cursor.member.value].objects;
        AppendRoom(objects);
        objects.push_back({site, *buffered, std::move(buffer)});
        if (matched == 0) ++stack_.back().next; else stack_.back().literal = 1;
        continue;
      }
      if (const auto* array = std::get_if<analysis::BufferedArrayCreation>(&operation)) {
        auto parsed = ReadBufferedArray(file_, header_, index_, *parent_, *array);
        if (!std::holds_alternative<BufferedArray>(parsed))
          std::visit([&](const auto& error) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(error)>, BufferedArray>) Fail(error);
          }, parsed);
        auto buffer = std::get<BufferedArray>(std::move(parsed));
        auto& arrays = result_.members[cursor.member.value].arrays;
        AppendRoom(arrays); arrays.push_back({site, *array, std::move(buffer)});
        continue;
      }
      bool object_method = false, installed = false;
      if (const auto* creation = std::get_if<analysis::FunctionCreation>(&operation);
          creation && creation->kind == analysis::CreationKind::kMethod &&
          creation->home_object == analysis::HomeObjectInput::kAccumulator) {
        ObjectDescriptors(member);
        const auto& graph = parent.Graph();
        RequireCreation(site.value < graph.input.sites.size() && graph.input.sites[site.value],
            FamilyCreationCheck::kProjectionSite, parent, cursor.member, site);
        const auto current = *graph.input.sites[site.value];
        const auto& owners = member.object_descriptors->projection.owners;
        object_method = current.value < owners.size() && owners[current.value].has_value();
        installed = !object_method && identity_.contract == SourceContract::kLanguageSourceV10 &&
            current.value < graph.ops.size() && IsInstalledMethod(graph, graph.ops[current.value]);
      }
      constexpr std::size_t kMethodLookups = 2;
      std::optional<analysis::CreationBinding> normal_binding;
      PhasedCreation* phase_creation = nullptr;
      if (parent.Phase()) {
        auto& creations = result_.members[cursor.member.value].phase_creations;
        RequireCreation(creations.has_value(), FamilyCreationCheck::kPhasedIndex, parent, cursor.member, site);
        const auto property = literal_method ? sites_.At(*literal_method)->property : analysis::kNoLiteralProperty;
        auto found = std::lower_bound(creations->sites.begin(), creations->sites.end(), std::pair{site, property},
            [](const auto& creation, auto sought) {
              return std::pair{creation.instruction, creation.binding.property} < sought;
            });
        RequireCreation(found != creations->sites.end() && found->instruction == site &&
            found->binding.property == property, FamilyCreationCheck::kPhasedSite, parent, cursor.member, site);
        phase_creation = &*found;
      } else {
        // The index names the original PC; bind at this working instruction.
        std::optional<analysis::FunctionCreationSite> located;
        if (literal_method) {
          located = *sites_.At(*literal_method);
          located->pc = parent.Body().instructions[site.value].offset;
        }
        auto resolved = located
            ? analysis::BindLiteralCreation(parent.Body(), parent.Normal().input.Proof().environments,
                  site.value, *located)
            : analysis::BindCreation(file_, header_, index_, lookup_, parent.Method(),
                  parent.Body(), parent.Normal().input.Proof().environments, site.value);
        if (!std::holds_alternative<analysis::CreationBinding>(resolved)) {
          auto failure = CreationFailure(FamilyCreationCheck::kFunctionBinding, parent, cursor.member, site);
          std::visit([&](const auto& cause) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(cause)>, analysis::CreationBinding>)
              failure.creation_cause = cause;
          }, resolved);
          throw failure;
        }
        normal_binding.emplace(std::get<analysis::CreationBinding>(std::move(resolved)));
      }
      const auto* binding = phase_creation ? &phase_creation->binding : &*normal_binding;
      const auto target = binding->target.position;
      Require(target.value < index_.methods.size(), Error::kMethod);
      method_ = index_.methods[target.value].offset;
      Require(!active_.contains(target), Error::kRecursiveCreation);
      const auto occurrence = literal_method ? literal_method : sites_.FindOccurrence(*method_, *parent_, *pc_);
      Require(occurrence.has_value(), Error::kOccurrence);
      const auto resolve = [&]() -> CreationTreeContext {
        if (object_method) {
          auto& contexts = *member.object_contexts;
          const auto& graph = parent.Graph();
          Require(contexts.revision == graph.revision && site.value < graph.input.sites.size() &&
              graph.input.sites[site.value], Error::kOccurrence);
          const auto current = *graph.input.sites[site.value];
          auto found = std::lower_bound(contexts.members.begin(), contexts.members.end(), current,
              [&](const auto& item, auto id) { return item.creation < id; });
          Require(found != contexts.members.end() && found->creation == current && found->context, Error::kOccurrence);
          auto context = std::move(*found->context); found->context.reset();
          Require(context.Site().target == *method_ && context.Site().creator == *parent_ &&
              context.Site().pc == *pc_, Error::kOccurrence);
          return context;
        }
        if (phase_creation) return std::move(phase_creation->context);
        auto result = CreationTreeContext::Resolve(file_, header_, index_, lookup_, roles_, sites_, *occurrence, identity_,
            literal_method ? CreationContextMode::kObjectMethod :
                (object_method || installed) ? CreationContextMode::kMethodBody : CreationContextMode::kFunction);
        if (const auto* error = std::get_if<CreationContextFailure>(&result)) Fail(*error);
        auto context = std::get<CreationTreeContext>(std::move(result));
        return context;
      };
      // Ordinary DEFINEFUNC/DEFINEMETHOD and literal members retain the
      // creator's module. The occurrence has already been checked above.
      // In particular, a regular closure inside a shared class method reads
      // the same cloned Sendable module as that method.
      const auto creator = parent.Phase() ? ClassCreator{*parent.Phase()} : ClassCreator{parent.Normal()};
      const auto private_depth = cursor.private_depth
          ? RebasePrivateDepth(*cursor.private_depth, parent, binding->capture) : std::nullopt;
      const auto private_owner = private_depth
          ? std::optional{PrivateClassOwner{private_scope->creator, private_scope->creation}} : std::nullopt;
      FunctionContext context{resolve(), creator.ModuleDomain(), private_owner};
      const auto* parent_phase = parent.Phase();
      // Both ordinary creation and Ark's Sendable clone retain the established
      // head. Only a direct clone from the module entry can precede installation.
      const bool sendable_head = member.module_sendable_head && (!context.IsSendableFunction() ||
          !parent_phase || !parent_phase->IsModuleEntry() || SharesModuleHeadAt(*parent_phase, site));
      Require(index_.methods[target.value].code.has_value(), Error::kMethod);
      const auto module_input = !context.IsSendableFunction() && !parent.Phase()
          ? std::optional<ParentModuleInput>{{parent.Normal().input, site}} : std::nullopt;
      const auto inherited = !context.IsSendableFunction() && parent.Phase()
          ? parent.Phase()->ModuleInputBefore(site) : std::nullopt;
      const auto& renewal = parent.Graph().environment_renewal;
      // A child may forward a slot to a descendant without reading it. Select
      // the phase reader while the parent still owns the raw capture topology
      // so every eventual checked read retains its exception port.
      const bool carried_environment = cursor.carried_environment || (renewal && renewal->CarriedTopology()) ||
          (parent_phase && !parent_phase->Locals().guarded_activations.empty());
      const auto* ordinary_capture = std::get_if<analysis::OrdinaryCapture>(&binding->capture);
      const auto child_frames = [&]() -> analysis::EntryFrameCount {
        const auto& sites = creator.Graph().input.sites;
        if (!ordinary_capture || site.value >= sites.size() || !sites[site.value]) return {};
        return creator.EntryFramesAt(*sites[site.value], *ordinary_capture, member.entry_frames);
      }();
      const auto read_child = [&](std::span<const analysis::PrivateFieldSite> fields) {
        return ReadMethod(target, &context, child_frames, InputCaptureMode::kConditional,
            module_input ? &*module_input : nullptr, inherited ? &*inherited : nullptr, carried_environment,
            CaptureCreation{cursor.member, site, sendable_head,
                ordinary_capture ? std::optional{ordinary_capture->environment} : std::nullopt}, fields);
      };
      auto child = [&] {
        if (!private_depth) return read_child({});
        auto scope = *private_scope;
        scope.depth = *private_depth;
        auto bound = ReadCapturedPrivateFieldSites(scope, target);
        if (const auto* error = std::get_if<ClassInitializerError>(&bound)) Fail(*error);
        const auto& fields = std::get<ClassPrivateFieldSites>(bound);
        auto read = read_child(fields.sites);
        return read;
      }();
      const auto bind_captures = [&] {
        const auto child_work = child.Capture();
        return parent.Phase() ? BindPhasedCaptureCells(index_, lookup_, parent.Phase()->Phases(),
            parent.Body(), parent.Phase()->Locals(), *phase_creation, child_work, context) :
            BindNormal(cursor.member, child_work, site, *binding);
      };
      auto captured = bind_captures();
      if (const auto* failure = std::get_if<CaptureCellFailure>(&captured);
          failure && class_mode_ == FamilyClassMode::kRetainRoot && IsModuleFamilyDestination(result_.destination) &&
          modules_ && !child.Phase() &&
          !object_method && !literal_method && !private_depth &&
          (context.Callable() == CallableKind::kFunction || context.Callable() == CallableKind::kArrow)) {
        const auto* rejected = std::get_if<CaptureFailure>(&failure->cause);
        const auto* scope = rejected ? std::get_if<ScopeError>(&rejected->cause) : nullptr;
        if (scope && *scope == ScopeError::kSlotRange && rejected->occurrence) {
          auto elapsed = child.Elapsed();
          child.RetirePrivateInput();
          MethodTiming timing(*method_,elapsed);
          const MethodPerformanceScope performance(MethodPhase::kRead);
          auto read = ReadFunctionCapturePrefix(file_,header_,index_,target,identity_,modules_,
              context,module_input ? &*module_input : nullptr,inherited ? &*inherited : nullptr,
              lookup_,sites_.InstructionCount(target),*rejected->occurrence);
          if (auto* prefix = std::get_if<FileFunction>(&read)) {
            child = FamilyFunction{std::move(*prefix)};
            captured = bind_captures();
          } else {
            const auto& error = std::get<FunctionFileFailure>(read);
            const auto* read_error = std::get_if<FunctionFileError>(&error);
            if (read_error && *read_error == FunctionFileError::kChanged) Fail(error);
          }
          timing.Finish();
          child.Elapsed() = elapsed;
        }
      }
      if (const auto* error = std::get_if<CaptureCellFailure>(&captured)) Fail(*error);
      auto cells = std::get<CaptureCells>(std::move(captured));
      Require(result_.members.size() < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      // No parent reference may survive Add: member-vector growth moves its
      // FileFunction envelope. All relationship identity is stored as IDs.
      FamilyCreation incoming{cursor.member, site, *binding, std::move(cells)};
      if (phase_creation) incoming.phase_operation = phase_creation->operation;
      Add(std::move(child), std::move(context), std::move(incoming), target);
      result_.members.back().entry_frames = child_frames;
      result_.members.back().module_sendable_head = sendable_head;
      stack_.back().carried_environment = carried_environment;
      if (private_depth) stack_.back().private_depth = private_depth;
    }
    // Class bodies are prepared after the DFS. Either storage proof can own
    // their reads, even when ordinary function bodies never requested a slot.
    const auto& member = result_.members.front();
    const auto* phase = member.function.Phase();
    if ((member.class_projection && member.class_projection->sendable_allocation) ||
        (phase && phase->SendableInitialization()))
      (void)ProveModuleSlots(root);
    BindEvaluations(owner, root_creator, root_storage, root_binding);
    if (file_.CheckReadConsistency()) Fail(FunctionFileFailure{FunctionFileError::kChanged});
    return std::move(result_);
  }

 private:
  std::optional<analysis::CapturedDepth> RebasePrivateDepth(analysis::CapturedDepth depth,
      const FamilyFunction& parent, const analysis::CreationCapture& capture) {
    using namespace analysis;
    const auto* ordinary = std::get_if<OrdinaryCapture>(&capture);
    if (!ordinary) return {};
    // Use exactly the environment that bound this creation occurrence, before
    // any exception dispatch or lexical projection on the child's body.
    const auto& environments = parent.Phase()
        ? parent.Phase()->Phases().TreeInput(parent.Body()).input.environments
        : parent.Normal().input.Proof().environments;
    const auto chain = environments.environments.Chain(ordinary->environment);
    if (!chain || depth.value < chain->outer.value ||
        chain->locals > UINT32_MAX - (depth.value - chain->outer.value)) return {};
    return CapturedDepth{chain->locals + (depth.value - chain->outer.value)};
  }
  std::variant<CaptureCells, CaptureCellFailure> BindNormal(
      FamilyId id, CaptureChild child, analysis::InstructionId site, const CaptureSite& creation) {
    auto& parent = result_.members[id.value].function;
    const auto bind = [&] { return BindCaptureCells(index_, parent.NormalCapture(), child, site, creation); };
    auto captured = bind();
    // Forwarded descendant uses can first require a cell after discovery.
    // Reapply the exact same failed-cell proof during final binding. Each
    // successful retry adds a previously absent initializer for this owner.
    const bool prepared_root = id == FileFamily::kRoot && class_mode_ == FamilyClassMode::kRetainRoot;
    while (!prepared_root && !parent.Normal().self_order) {
      const auto* failure = std::get_if<CaptureCellFailure>(&captured);
      const auto* rejected = failure ? std::get_if<CaptureFailure>(&failure->cause) : nullptr;
      const auto* scope = rejected ? std::get_if<ScopeError>(&rejected->cause) : nullptr;
      if (!scope || *scope != ScopeError::kInitialization || !rejected->occurrence ||
          rejected->occurrence->requested == analysis::CaptureDomain::kDefined) break;
      auto& normal = parent.Normal();
      const MethodConstants constants(file_, header_, index_, parent.Method());
      const auto proof = ModuleCapturePrefix::ExtendData(normal.input, constants, site,
          rejected->occurrence->cell, normal.module_capture_prefix, data_file_);
      if (const auto* error = std::get_if<ModulePrefixError>(&proof)) {
        if (*error == ModulePrefixError::kResourceLimit) Fail(Error::kResourceLimit);
        if (*error == ModulePrefixError::kWorkLimit) Fail(Error::kWorkLimit);
        Fail(*error == ModulePrefixError::kChanged ? abc::MetadataError::kFileChanged : abc::MetadataError::kRead);
      }
      if (!std::get<bool>(proof)) break;
      captured = bind();
    }
    return captured;
  }
  void BindRoot(const FunctionContext* owner, ClassCreator creator,
                const CaptureStorage* storage) {
    method_ = result_.members.front().function.Method(); parent_.reset(); pc_.reset();
    // Borrow the actual creator only for this synchronous binding. Root evidence
    // owns its stamps/cell map; a class root never becomes an ordinary family edge.
    if (!creator || !owner || !owner->HasClassCaptureRoot())
      Fail(CaptureEvaluationFailure{CaptureEvaluationError::kOuterCapture});
    parent_ = creator.Method();
    if (const auto* site = owner->CreationSite()) pc_ = site->pc;
    else if (const auto* site = owner->ConstructorSite()) pc_ = site->pc;
    else if (const auto* site = owner->ClassSite()) pc_ = site->pc;
    else if (const auto* klass = owner->ClassContext(); klass && klass->TemplateSite())
      pc_ = klass->TemplateSite()->installation;
    const auto child = result_.members.front().function.Capture();
    auto bound =
        BindClassRootCaptureCells(file_, header_, index_, lookup_, creator,
                                  child, *owner, storage);
    if (const auto* error = std::get_if<CaptureCellFailure>(&bound)) Fail(*error);
    auto cells = std::get<CaptureCells>(std::move(bound));
    pc_ = cells.input.pc;
    for (const auto& target : cells.targets) {
      if (!std::holds_alternative<ParentCell>(target.target))
        Fail(CaptureEvaluationFailure{CaptureEvaluationError::kOuterCapture});
    }
    result_.root_capture.emplace(std::move(cells));
  }
  void BindEvaluations(const FunctionContext* owner, ClassCreator creator,
                       const CaptureStorage* storage,
                       ClassRootBinding root_binding) {
    // Discovery must finish before committing evaluation bindings: a child's
    // own direct accesses are not its descendants' complete capture demand.
    // Each occurrence is bound once here; no repeated subtree discovery.
    auto planned = PlanFamilyCells(result_);
    if (const auto* error = std::get_if<CaptureCellFailure>(&planned)) Fail(*error);
    // Descendant forwarding must settle before binding the external root. An
    // absent creator keeps the original closed-root refusal, even for count0.
    if (const auto* cells = result_.members.front().function.Cells()) {
      for (const auto& cell : cells->cells) {
        if (std::holds_alternative<IncomingCell>(cell.storage)) {
          if (root_binding == ClassRootBinding::kBind) BindRoot(owner, creator, storage);
          break;
        }
      }
    }
    for (std::size_t i = 1; i < result_.members.size(); ++i) {
      auto& child = result_.members[i];
      Require(child.incoming && child.context, Error::kOccurrence);
      auto& edge = *child.incoming;
      Require(edge.parent.value < i, Error::kOccurrence);
      auto& parent = result_.members[edge.parent.value];
      method_ = child.function.Method(); parent_ = parent.function.Method();
      pc_ = child.context->CreationSite() ? child.context->CreationSite()->pc : edge.creation.offset;
      const auto work = child.function.Capture();
      const auto* phase = parent.function.Phase();
      RequireCreation((phase != nullptr) == edge.phase_operation.has_value(), FamilyCreationCheck::kCaptureFlow, parent.function, edge.parent, edge.site);
      const auto owner = result_.Owner({static_cast<std::uint32_t>(i)});
      auto rebound = phase ? BindPhasedCaptureCells(index_, lookup_, phase->Phases(), phase->Body(),
          phase->Locals(), {*edge.phase_operation, edge.site, edge.creation}, work, *child.context, parent.function.Cells()) :
          BindNormal(edge.parent, work, edge.site, edge.creation);
      if (const auto* error = std::get_if<CaptureCellFailure>(&rebound)) Fail(*error);
      edge.cells = std::get<CaptureCells>(std::move(rebound));
      auto evaluated = phase ? BindPhasedCaptureEvaluation(index_, lookup_, phase->Phases(), phase->Body(),
          phase->Locals(), {*edge.phase_operation, edge.site, edge.creation}, work, *child.context,
          edge.cells, result_.Owner(edge.parent), owner, parent.function.Cells()) :
          BindCaptureEvaluation(index_, parent.function.NormalCapture(),
              work, edge.site, edge.creation, edge.cells, result_.Owner(edge.parent), owner);
      if (const auto* error = std::get_if<CaptureEvaluationFailure>(&evaluated)) Fail(*error);
      auto evaluation = std::get<CapturedFunctionBinding>(std::move(evaluated));
      evaluation.binding.property = edge.creation.property;
      RequireCreation(parent.children.empty() || parent.children.back().Key() < evaluation.binding.Key(), FamilyCreationCheck::kChildOrder, parent.function, edge.parent, edge.site);
      parent.children.push_back(std::move(evaluation.binding));
    }
  }
  // Failure-only O(1) witness: borrow existing origins and incoming occurrence.
  // Do not resolve a new class body or allocate an index while diagnosing it.
  FamilyFileFailure CreationFailure(FamilyCreationCheck check, const FamilyFunction& parent,
      FamilyId member, analysis::InstructionId site, std::optional<analysis::OpId> projected = {}) const {
    auto failure = FamilyFileFailure{Error::kCreation, method_, parent_, pc_, root_};
    FamilyCreationEvidence e{check}; e.root = root_; e.occurrence = FamilyOccurrenceId{member.value};
    e.instruction = site; e.location.method = parent.Method(); e.projected_class = projected;
    const auto& graph = parent.Graph();
    if (site.value < graph.input.sites.size() && graph.input.sites[site.value])
      e.location = OperationLocation(graph, *graph.input.sites[site.value], parent.Method());
    if (site.value < parent.Body().instructions.size()) {
      e.location.working_pc = parent.Body().instructions[site.value].offset;
      e.location.pc = e.location.working_pc;
    }
    if (site.value < parent.Instructions().size()) {
      const auto& instruction = parent.Instructions()[site.value];
      if (instruction.origin) e.location.pc = instruction.origin;
      e.kind = FamilyCreationKind::kOther;
      if (const auto* c = std::get_if<analysis::ClassCreation>(&instruction.operation)) {
        e.kind = FamilyCreationKind::kClass; e.constructor = c->constructor; e.literal = c->literal;
      } else if (const auto* c = std::get_if<analysis::FunctionCreation>(&instruction.operation)) {
        e.kind = c->kind == analysis::CreationKind::kFunction ? FamilyCreationKind::kFunction : FamilyCreationKind::kMethod;
      }
    }
    if (member.value < result_.members.size()) {
      const auto& child = result_.members[member.value];
      if (child.incoming && child.incoming->parent.value < result_.members.size()) {
        const auto& edge = *child.incoming;
        const auto& creator = result_.members[edge.parent.value].function;
        const auto& graph = creator.Graph();
        TreeLocation source; source.method = creator.Method();
        if (edge.site.value < graph.input.sites.size() && graph.input.sites[edge.site.value])
          source = OperationLocation(graph, *graph.input.sites[edge.site.value], creator.Method());
        source.working_pc = edge.creation.offset;
        source.pc = child.context && child.context->CreationSite() ?
            child.context->CreationSite()->pc : edge.creation.offset;
        e.descendant_source = source;
      }
    }
    failure.family_creation = e; return failure;
  }
  void RequireCreation(bool ok, FamilyCreationCheck check, const FamilyFunction& parent,
      FamilyId member, analysis::InstructionId site, std::optional<analysis::OpId> projected = {}) const {
    if (!ok) throw CreationFailure(check, parent, member, site, projected);
  }
  template <class T> [[noreturn]] void Fail(T cause) const {
    throw FamilyFileFailure{std::move(cause), method_, parent_, pc_, root_};
  }
  void Require(bool condition, Error error) const { if (!condition) Fail(error); }
  template <class T> void AppendRoom(std::vector<T>& values) {
    if (values.size() < values.capacity()) return;
    constexpr std::size_t kGrowth = 2;
    Require(values.size() <= (std::numeric_limits<std::uint32_t>::max() - 1) / kGrowth, Error::kResourceLimit);
    values.reserve(values.empty() ? 1 : values.size() * kGrowth);
  }
  bool TransparentRegionsOnly(const abc::MethodBody& body, const FunctionContext* owner) {
    const auto* member = owner ? owner->ClassContext() : nullptr;
    // The original completion catch is an input to generator normalization,
    // even if it does nothing but rethrow. Inspect the existing route decode.
    if (member && member->MayHavePrivateGeneratorBody() && HasRawGeneratorCreation(body)) return false;
    return analysis::HasOnlyTransparentRethrowRegions(body);
  }
  bool VisitsSendableStorage(const abc::MethodInfo& method, SendableStorageAccess access,
      std::span<SendableModuleSlots::Census::Readers> readers = {}, bool* reads_slot = nullptr) {
    const bool writes = access == SendableStorageAccess::kWrite;
    const auto decoded = abc::BorrowMethodBody(file_, header_.profile, *method.code);
    const auto* body = std::get_if<std::shared_ptr<const abc::MethodBody>>(&decoded);
    // A missing or malformed body cannot justify a closed write census.
    if (!body) return writes;
    const auto frame_size = std::uint64_t{method.code->registers} + method.code->arguments;
    for (const auto& instruction : (*body)->instructions) {
      const auto operation = analysis::LiftLexicalInstruction(instruction.decoded, frame_size);
      if (const auto* load = std::get_if<analysis::SendableLoad>(&operation)) {
        if (reads_slot) *reads_slot = true;
        if (!load->address.depth.value && load->address.slot.value < readers.size()) {
          readers[load->address.slot.value].Observe(method.offset);
        }
      }
      if (writes ? std::holds_alternative<analysis::PushSendableEnvironment>(operation) ||
                       std::holds_alternative<analysis::SendableStore>(operation)
                 : std::holds_alternative<analysis::SendableLoad>(operation)) return true;
    }
    return false;
  }
  void PrepareClassProjection(FileFamilyMember& member, FamilyId id, ClassRootBinding root_binding) {
    auto* phase = member.function.Phase();
    const auto creator = phase ? ClassCreator{*phase} : ClassCreator{member.function.Normal()};
    const auto storage = id == FileFamily::kRoot && class_mode_ == FamilyClassMode::kRetainRoot &&
        phase && phase->IsModuleEntry() ? ClassStorageSource::kRecord : ClassStorageSource::kExplicit;
    const auto* sendable = creator.SendableEnvironments();
    std::optional<ScopedEffectOrder> order;
    std::optional<NativeModuleClassStorage> module_storage;
    std::optional<MethodTiming> timing;
    if (storage == ClassStorageSource::kRecord && sendable && !sendable->flow.allocations.empty() &&
        IsModuleFamilyDestination(result_.destination) &&
        !creator.Initializers().empty() && creator.Cells() && creator.Environments() &&
        !sendable_slots_checked_ && SupportsModuleSendableSlots(creator.Record())) {
      // Self-order preparation reads initializer families. Qualify their
      // Sendable inputs first, with the same storage and effect facts that the
      // source class projection will consume on this unchanged graph.
      timing.emplace(member.function.Method(), member.function.Elapsed());
      order.emplace(creator.Graph());
      auto read = NativeModuleClassStorage::Build(
          creator.Graph(), *sendable, creator.Initializers());
      if (const auto* error = std::get_if<ClassInitializerError>(&read)) Fail(*error);
      module_storage.emplace(std::get<NativeModuleClassStorage>(std::move(read)));
      QualifyModuleSlots(member, module_storage->Allocation(storage));
    }
    if (storage == ClassStorageSource::kRecord && phase->SendableInitialization() &&
        !creator.Initializers().empty() && !sendable_slots_checked_ &&
        IsModuleFamilyDestination(result_.destination) && SupportsModuleSendableSlots(creator.Record())) {
      timing.emplace(member.function.Method(), member.function.Elapsed());
      QualifyModuleSlots(member, std::nullopt);
    }
    // Deferred requirement readers schedule class edges on their worklist.
    // Bound families still need the self-store proof before projecting a
    // descendant's static initializer.
    if (class_mode_ != FamilyClassMode::kRetainDescendants || root_binding == ClassRootBinding::kBind) {
      if (phase) SelfOrder(*phase, id);
      else SelfOrder(member.function.Normal(), id);
    }
    auto projected = ProjectClassMembers(creator.Graph(), creator.Initializers(),
        creator.Definitions(), creator.SelfOrder(), {}, sendable, storage,
        creator.InitializerFacts(),
        creator.PrivateInstallations() ? std::span<const ClassPrivateInstallation>{creator.PrivateInstallations()->sites}
                                       : std::span<const ClassPrivateInstallation>{},
        module_storage ? &*module_storage : nullptr);
    order.reset();
    if (const auto* error = std::get_if<ClassInitializerError>(&projected)) Fail(*error);
    member.class_projection.emplace(std::get<ClassProjection>(std::move(projected)));
    if (timing) timing->Finish();
  }
  bool SupportsModuleSendableSlots(abc::EntityOffset record) const {
    return modules_ && modules_->SupportsSendableSlots(file_, record);
  }
  bool SharesModuleHeadAt(const FilePhasedFunction& entry, analysis::InstructionId site) const {
    // A clone captures the installed environment even if a later class
    // store has not initialized its slot yet. Slot and TDZ proofs remain
    // with QualifyModuleSlots and the guarded-read analysis.
    const auto& sites = entry.Phases().Graph().input.sites;
    return site.value < sites.size() && sites[site.value] &&
        SharesModuleHead(entry, std::nullopt, *sites[site.value]);
  }
  const SendableModuleSlots* ModuleSlots(const FunctionContext& owner, bool sendable_head) {
    const auto& method = index_.methods[owner.Position().value];
    if (owner.IsModuleEntry() || (owner.IsSendableFunction() && !sendable_head)) return nullptr;
    const auto* entry = result_.members.empty() ? nullptr : result_.members.front().function.Phase();
    if (result_.sendable_slots) {
      const auto& slots = *result_.sendable_slots;
      return slots.record == method.owner_offset && slots.Reads(owner.Position()) &&
          (slots.class_storage || sendable_head) ? &slots : nullptr;
    }
    if (sendable_slots_checked_ || !SupportsModuleSendableSlots(method.owner_offset) ||
        !sendable_head || !entry || !entry->IsModuleEntry() ||
        entry->Record() != method.owner_offset ||
        !entry->Phases().SendableEnvironments() ||
        entry->Phases().SendableEnvironments()->flow.allocations.empty() ||
        !VisitsSendableStorage(method, SendableStorageAccess::kRead)) return nullptr;
    const auto* slots = ProveModuleSlots(owner.Position());
    return slots && slots->Reads(owner.Position()) ? slots : nullptr;
  }
  const SendableModuleSlots* ProveModuleSlots(abc::MethodPosition position) {
    if (result_.sendable_slots) return &*result_.sendable_slots;
    if (sendable_slots_checked_ || !modules_ || !class_sites_ ||
        class_mode_ != FamilyClassMode::kRetainRoot ||
        !IsModuleFamilyDestination(result_.destination)) return nullptr;
    auto& root = result_.members.front();
    const auto* entry = root.function.Phase();
    const auto record_offset = index_.methods[position.value].owner_offset;
    if (!entry || !entry->IsModuleEntry() || entry->Record() != record_offset ||
        !SupportsModuleSendableSlots(record_offset)) return nullptr;
    // A hoisted function can be discovered before the first class barrier.
    // Both discovery orders borrow the same creator projection.
    if (!root.class_projection && class_sites_->CreatesSendableClass(root.function.Method()))
      PrepareClassProjection(root, FileFamily::kRoot, ClassRootBinding::kBind);
    if (!sendable_slots_checked_) {
      MethodTiming timing(root.function.Method(), root.function.Elapsed());
      QualifyModuleSlots(root, root.class_projection ? root.class_projection->sendable_allocation : std::nullopt);
      timing.Finish();
    }
    return result_.sendable_slots ? &*result_.sendable_slots : nullptr;
  }
  void InitializedModuleFunctions(const FilePhasedFunction& entry, const SendableModuleInitialization& initialized,
      SendableModuleSlots::Census& readers) {
    using namespace analysis;
    const auto& graph = entry.Phases().Graph();
    auto analyzed = AnalyzeValueIdentities(graph);
    if (const auto* error = std::get_if<ValueSimplifyError>(&analyzed)) {
      if (*error == ValueSimplifyError::kResourceLimit) Fail(Error::kResourceLimit);
      if (*error == ValueSimplifyError::kWorkLimit) Fail(Error::kWorkLimit);
      Fail(Error::kUnsupportedFlow);
    }
    const auto& identities = std::get<ValueIdentities>(analyzed).canonical;
    const auto sites = sites_.FromCreator(entry.Phases().Target());
    SendableFunctionStorage storage{graph.ops, graph.revision, graph.cfg_revision, initialized.head, {}};
    for (const auto& stored : initialized.stores) {
      const auto& store = graph.ops[stored.operation.value];
      if (store.use_count != 1 || store.first_use.value >= graph.uses.size()) continue;
      const auto& use = graph.uses[store.first_use.value];
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (use.role != OperandRole::kStoredValue || use.owner != decltype(use.owner){stored.operation} ||
          !value || value->value >= identities.size()) continue;
      const auto& identity = graph.values[identities[value->value].value];
      const auto* producer = std::get_if<OpResult>(&identity.origin);
      if (!producer || !SharesModuleHead(entry, initialized.head, producer->op)) continue;
      const auto& op = graph.ops[producer->op.value];
      const auto* create = std::get_if<ValueFunctionCreation>(&op.operation);
      if (!create || op.life != ValueLife::kLive || !identity.domain.IsLanguage()) continue;
      const auto& origin = graph.origins[op.origin.value];
      const auto pc = origin.original.value_or(origin.pc);
      auto indexed = std::ranges::lower_bound(sites, pc, {}, [&](auto id) { return sites_.At(id)->pc; });
      if (indexed == sites.end()) continue;
      const auto& occurrence = *sites_.At(*indexed);
      if (occurrence.pc != pc || !occurrence.resolved.attributes.sendable ||
          occurrence.resolved.position.value >= index_.methods.size() ||
          index_.methods[occurrence.resolved.position.value].owner_offset != entry.Record() ||
          occurrence.creation != FunctionCreation{create->kind, create->method, {create->length}, create->home_object,
                                                   create->cache_slot} ||
          create->kind != CreationKind::kFunction) continue;
      AppendRoom(readers.initialized_functions);
      readers.initialized_functions.push_back(stored.slot);
      AppendRoom(storage.stores);
      storage.stores.push_back({stored.slot, producer->op, stored.operation, occurrence.resolved.position});
    }
    if (!storage.stores.empty())
      readers.functions = std::make_shared<const SendableFunctionStorage>(std::move(storage));
  }
  void QualifyModuleSlots(const FileFamilyMember& root, std::optional<analysis::OpId> class_allocation) {
    sendable_slots_checked_ = true;
    const auto& entry = *root.function.Phase();
    const auto* initialized = entry.SendableInitialization();
    const auto allocation = class_allocation ? class_allocation :
        initialized ? std::optional{initialized->head} : std::nullopt;
    if (!allocation) return;
    const auto record_offset = entry.Record();
    const auto count = std::get<analysis::PushSendableEnvironment>(
        root.function.Graph().ops[allocation->value].operation).slots;
    // Shared records supply the same module object. Ordinary records may use
    // its clone; both must keep the original head (GenerateSendableFuncModule
    // and RuntimeCreateSharedClass in the pinned runtime).
    // Any write or publication of a new head by another body invalidates the
    // slot premise, even when that body is outside this family.
    // Metadata records are sorted by entity offset and own contiguous methods.
    const auto record = std::lower_bound(index_.records.begin(), index_.records.end(), record_offset,
        [](const auto& item, auto offset) { return item.offset < offset; });
    if (record == index_.records.end() || record->offset != record_offset ||
        record->first_method > index_.methods.size() ||
        record->method_count > index_.methods.size() - record->first_method) return;
    const auto methods = std::span(index_.methods).subspan(record->first_method, record->method_count);
    SendableModuleSlots::Census readers;
    readers.slots.resize(count);
    if (class_allocation) for (const auto& pair : entry.GuardedReads().reads) {
      const auto& op = root.function.Graph().ops[pair.read.value];
      if (const auto* load = std::get_if<analysis::SendableLoad>(&op.operation);
          load && !load->address.depth.value && load->address.slot.value < count)
        readers.slots[load->address.slot.value].Observe(root.function.Method());
    }
    for (std::size_t ordinal = 0; ordinal < methods.size(); ++ordinal) {
      const auto& candidate = methods[ordinal];
      bool reads_slot = false;
      if (candidate.owner_offset != record->offset ||
          class_sites_->HasOpenClassTargets(candidate.offset) ||
          sites_.HasOpenLiteralTargets(candidate.offset) ||
          (candidate.code && candidate.offset != root.function.Method() &&
           VisitsSendableStorage(candidate, SendableStorageAccess::kWrite, readers.slots, &reads_slot)))
        return;
      if (reads_slot) {
        if (record->first_method + ordinal > UINT32_MAX) return;
        AppendRoom(readers.methods);
        readers.methods.push_back({static_cast<std::uint32_t>(record->first_method + ordinal)});
      }
      for (const auto id : sites_.FromCreator(candidate.offset)) {
        const auto* site = sites_.At(id);
        if (!site || site->resolved.position.value >= index_.methods.size() ||
            index_.methods[site->resolved.position.value].owner_offset != record->offset) return;
      }
    }
    if (initialized && initialized->head == *allocation && !readers.methods.empty())
      InitializedModuleFunctions(entry, *initialized, readers);
    if (!class_allocation && readers.initialized_functions.empty()) return;
    auto shared = std::make_shared<const SendableModuleSlots::Census>(std::move(readers));
    result_.sendable_slots.emplace(SendableModuleSlots{identity_, record->offset, count, class_allocation.has_value(),
                                                     std::move(shared)});
  }
  std::optional<FrameSlotRangeEvidence> FindCloseSlotRange(
      std::span<const CloseCaptureDemand> demands, std::optional<CaptureCreation> occurrence,
      bool measure_slot = false) {
    using namespace analysis;
    std::uint64_t consumed = 0, skipped = 0;
    // Demands are ordered by captured depth. Walk each actual creator once,
    // serving every request in its local prefix before moving to its parent.
    auto next = occurrence;
    while (!demands.empty()) {
      const bool last_creator = !next;
      FrameCreator at;
      if (next) {
        if (!next->ordinary_environment) return {};
        const auto& member = result_.members[next->parent.value];
        const auto& function = member.function;
        at = {function.Phase() ? ClassCreator{*function.Phase()} : ClassCreator{function.Normal()},
            next->site, next->ordinary_environment};
        if (member.incoming) {
          const auto* ordinary = std::get_if<OrdinaryCapture>(&member.incoming->creation.capture);
          // Check this method's locals before crossing to a different capture.
          next = CaptureCreation{member.incoming->parent, member.incoming->site, false,
              ordinary ? std::optional{ordinary->environment} : std::nullopt};
        } else {
          next.reset();
        }
      } else {
        if (!class_frame_creator_) return {};
        at = *class_frame_creator_;
      }
      const auto& creator = at.creator;
      const auto& sites = creator.Graph().input.sites;
      if ((creator.Phase() && creator.Phase()->Phases().ConditionalBindingJoin()) ||
          at.site.value >= sites.size() || !sites[at.site.value]) return {};
      const auto op = *sites[at.site.value];
      const auto chain = creator.CaptureChainAt(op, at.ordinary_environment ? &*at.ordinary_environment : nullptr);
      if (!chain) return {};
      const auto& flow = creator.Environments()->flow;
      const auto& index = flow.environments;
      while (!demands.empty()) {
        const auto& demand = demands.front();
        const auto depth = demand.selection.depth.value + skipped - consumed;
        if (depth >= chain->locals) break;
        const auto resolved = index.AncestorAt(*flow.before[op.value], {static_cast<std::uint32_t>(depth)});
        const auto* ref = std::get_if<EnvironmentRef>(&resolved);
        const auto* local = ref ? std::get_if<EnvironmentId>(ref) : nullptr;
        const auto* frame = local ? index.Find(*local) : nullptr;
        if (!frame) return {};
        if (measure_slot || demand.selection.slot.value >= frame->allocation.slots) {
          const auto& instruction = creator.Instructions()[at.site.value];
          return FrameSlotRangeEvidence{demand.pc, creator.Method(), instruction.origin.value_or(instruction.pc),
              demand.selection.slot, frame->allocation.slots};
        }
        demands = demands.subspan(1);
      }
      // The verified class installation owns the last creation edge in this
      // family. A parent beyond it has no known slot capacity here.
      if (last_creator) return {};
      consumed += chain->locals;
      skipped += chain->outer.value;
    }
    return {};
  }
  analysis::EntryFrameCount EntryFramesFor(ClassCreator creator, analysis::InstructionId site) {
    const auto& sites = creator.Graph().input.sites;
    if (site.value >= sites.size() || !sites[site.value]) return {};
    return creator.EntryFramesAt(*sites[site.value]);
  }
  std::optional<analysis::InstructionId> OrdinaryClassCaptureSite(ClassCreator creator, const FunctionContext& owner,
      abc::EntityOffset record, std::optional<analysis::InstructionId> known_site) {
    const auto* context = owner.ClassContext();
    if (!creator || !context || creator.Identity() != owner.Identity() ||
        creator.Record() != record) return {};
    const auto site = known_site ? known_site : creator.Site(owner);
    if (!site) return {};
    if (const auto* defined = context->DefinedMember()) {
      // Installation checks the method's class placement. RuntimeDefineMethod
      // captures the environment at its own creation, before installation.
      const auto& function = defined->function;
      const auto instructions = creator.Instructions();
      if (!std::holds_alternative<LiveClassMember>(defined->definition) ||
          function.creator != creator.Method() ||
          function.creation.kind != analysis::CreationKind::kMethod ||
          site->value >= instructions.size()) return {};
      const auto& instruction = instructions[site->value];
      const auto* creation = std::get_if<analysis::FunctionCreation>(&instruction.operation);
      if (!creation || *creation != function.creation ||
          instruction.origin.value_or(instruction.pc) != function.pc) return {};
      return site;
    }
    // A private method captures the chain at name installation, independently
    // of the earlier class buffer. The installation table checks its ordinal.
    if (context->TemplateSite()) {
      const auto* normal = creator.Normal();
      if (!normal || !normal->input.IsCreatorOf(owner, record, *site)) return {};
      return site;
    }
    const auto occurrence = owner.Occurrence();
    const auto* creation = std::get_if<analysis::ClassCreation>(&occurrence.creation);
    if (!creation || creation->kind != abc::ClassKind::kOrdinary ||
        occurrence.creator != creator.Method()) return {};
    if (const auto* normal = creator.Normal()) {
      if (!normal->input.IsCreatorOf(owner, record, *site)) return {};
    } else {
      const auto& graph = creator.Graph();
      if (site->value >= graph.input.sites.size() || !graph.input.sites[site->value]) return {};
      const auto point = creator.Point(*graph.input.sites[site->value]);
      const auto* constructor = owner.ConstructorSite();
      const auto original = constructor ? constructor->original_pc.value_or(occurrence.pc) : occurrence.pc;
      if (!point || point->instruction != *site || point->original != original ||
          site->value >= creator.Instructions().size()) return {};
      const auto* installed = std::get_if<analysis::ClassCreation>(&creator.Instructions()[site->value].operation);
      if (!installed || *installed != *creation) return {};
    }
    // RuntimeDefineClassWithBuffer retains the same ordinary chain for the
    // constructor and literal members. Root binding still checks each slot.
    return site;
  }
  FamilyFunction ReadMethod(abc::MethodPosition position, const FunctionContext* owner,
      analysis::EntryFrameCount entry_frames,
      InputCaptureMode mode = InputCaptureMode::kClosed, const ParentModuleInput* modules_input = nullptr,
      const InheritedModuleInput* inherited = nullptr, bool carried_environment = false,
      std::optional<CaptureCreation> occurrence = {},
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      ClassCreator root_creator = {}, std::optional<analysis::InstructionId> class_site = {},
      const ClassPrivateInstallation* private_class = nullptr, EntryFrameAttempt* entry_frame = nullptr) {
    Require(position.value < index_.methods.size() && index_.methods[position.value].code, Error::kMethod);
    MethodElapsed elapsed;
    MethodTiming timing(index_.methods[position.value].offset, elapsed);
    auto function = [&] {
      const MethodPerformanceScope performance(MethodPhase::kRead);
      return ReadMethodBody(position, owner, entry_frames, mode, modules_input, inherited, carried_environment,
          occurrence, private_fields, root_creator, class_site, private_class, entry_frame);
    }();
    timing.Finish();
    function.Elapsed() = elapsed;
    return function;
  }
  FamilyFunction ReadMethodBody(abc::MethodPosition position, const FunctionContext* owner,
      analysis::EntryFrameCount entry_frames, InputCaptureMode mode,
      const ParentModuleInput* modules_input, const InheritedModuleInput* inherited,
      bool carried_environment, std::optional<CaptureCreation> occurrence,
      std::span<const analysis::PrivateFieldSite> private_fields,
      ClassCreator root_creator, std::optional<analysis::InstructionId> class_site,
      const ClassPrivateInstallation* private_class, EntryFrameAttempt* entry_frame) {
    // Regions that only rethrow are semantically absent: such a method stays
    // on the normal route, which erases them identically on its own decode.
    const auto count_hint = sites_.InstructionCount(position);
    const auto& code = *index_.methods[position.value].code;
    bool regions = code.try_count != 0;
    bool private_creator = false;
    const bool inspect_private = owner && class_sites_ && class_sites_->CreatesOrdinaryClass(owner->Target()) &&
        !owner->IsModuleEntry() &&
        !IsGeneratorCallable(owner->Callable()) && !carried_environment;
    if (regions || inspect_private) {
      const auto decoded = abc::BorrowMethodBody(file_, header_.profile, code, count_hint);
      if (const auto* body = std::get_if<std::shared_ptr<const abc::MethodBody>>(&decoded)) {
        regions = regions && !TransparentRegionsOnly(**body, owner);
        if (inspect_private) {
          const std::uint64_t registers = std::uint64_t{code.registers} + code.arguments;
          private_creator = std::ranges::any_of((*body)->instructions, [&](const auto& instruction) {
            return std::holds_alternative<analysis::CreatePrivateNames>(
                analysis::LiftPrivateProperty(instruction.decoded, registers));
          });
        }
      }
    }
    const bool cleanup_entry = !owner && modules_ && class_mode_ == FamilyClassMode::kRetainRoot && regions;
    const bool sendable_head = occurrence ? occurrence->module_sendable_head : inherited_sendable_head_;
    // A synchronous dynamic plan owns the entire local closure tree. Only
    // accept it at the original ordinary class site after environment
    // or internal-value proof failed. An absent plan must leave that original failure intact.
    const auto dynamic_method = [&]() -> std::shared_ptr<const DynamicAsync> {
      if (identity_.contract != SourceContract::kLanguageSourceV10 || !modules_ ||
          !result_.members.empty() || occurrence || class_mode_ == FamilyClassMode::kRetainRoot ||
          mode != InputCaptureMode::kConditional || !owner || !owner->ClassSite() ||
          owner->ClassSite()->kind != abc::ClassMethodKind::kOrdinary ||
          owner->ClassSite()->creation.kind != abc::ClassKind::kOrdinary ||
          (root_creator && !class_site) || owner->Callable() != CallableKind::kMethod ||
          owner->Mode() != Strictness::kStrict || owner->Concurrent() ||
          owner->ModuleDomain() != analysis::ModuleDomain::kOrdinary ||
          owner->Identity() != identity_ || owner->Position() != position ||
          owner->Target() != index_.methods[position.value].offset ||
          private_class || private_creator || !private_fields.empty())
        return {};
      auto plan = DynamicAsync::ReadMethod(file_, header_, index_, *owner, *modules_,
          module_owner_, lookup_, roles_, sites_, root_creator);
      if (!plan || !plan->MatchesOwner(*owner) || plan->Record() != modules_->record()) return {};
      return plan;
    };
    // The phase graph retains an original exceptional port even for a guard
    // which propagates to the caller. A native binding's implicit TDZ cannot
    // replace that guard once an enclosing generation uses private storage.
    const auto read_phased = [&](const SendableModuleSlots* sendable = nullptr) -> FamilyFunction {
      Require(owner != nullptr, Error::kOccurrence);
      Require(owner->Position() == position && owner->Target() == index_.methods[position.value].offset &&
          owner->Identity() == identity_, Error::kOccurrence);
      std::optional<PhasedModuleBinding> modules;
      if (modules_) modules.emplace(PhasedModuleBinding{file_, header_, index_, *modules_, module_owner_});
      const auto carry = IsModuleFamilyDestination(result_.destination) ||
          (common_js_carry_ && (occurrence || owner->ClassContext()) && modules_->CommonJsOwner(file_, index_.methods[position.value].owner_offset))
          ? analysis::EnvironmentCarryMode::kTopologyOnly : analysis::EnvironmentCarryMode::kReject;
      const auto callable = owner->Callable();
      const bool module_partial = class_mode_ == FamilyClassMode::kRetainRoot &&
          result_.lexical_bindings == LexicalBindingMode::kStrict;
      const bool member_partial = result_.lexical_bindings == LexicalBindingMode::kPartialMember;
      // A method originating in an object literal is also a descendant of
      // its creator. Its own class context and home-object checks stay
      // independent of the permission to retain its verified body prefix.
      const bool partial_closure = occurrence && modules_ && IsModuleFamilyDestination(result_.destination) &&
          (module_partial || member_partial) && !owner->ClassContext() &&
          (callable == CallableKind::kFunction || callable == CallableKind::kAsyncFunction ||
           IsArrowCallable(callable) || (member_partial &&
             (callable == CallableKind::kMethod || callable == CallableKind::kAsyncMethod)));
      if (partial_closure) {
        modules->lookup_range = [&](abc::CodeOffset pc, analysis::CapturedSlot selection) {
          const CloseCaptureDemand demand{pc, selection};
          return FindCloseSlotRange({&demand, 1}, *occurrence, true);
        };
      }
      if (modules && class_site && !occurrence && owner->ClassContext() &&
          !owner->ClassContext()->Constructor() && result_.lexical_bindings == LexicalBindingMode::kStrict) {
        modules->shifted_closure_out_of_range = [&](const abc::BodyInstruction& creation) {
          abc::MethodBody single;
          single.instructions.push_back(creation);
          const MethodConstants constants(file_, header_, index_, owner->Target());
          auto census = ProveCapturePreservation(single, constants, &lookup_, CaptureDetail::kPrivateAccesses);
          const auto* facts = std::get_if<CapturePreservations>(&census);
          if (!facts) return false;
          const auto highest = HighestReadOnlySlot(*facts, creation.offset);
          if (!highest) return false;
          const CloseCaptureDemand demand{creation.offset, *highest};
          return FindCloseSlotRange({&demand, 1}, std::nullopt).has_value();
        };
      }
      const auto read_body = [&](const SendableModuleSlots* slots) {
        return FilePhasedFunction::Read(file_, header_, index_, *owner,
            modules ? &*modules : nullptr, mode, modules_input, inherited, carry, iterator_surface_,
            partial_closure ? LexicalBindingMode::kPartialClosure : result_.lexical_bindings,
            slots, entry_frames, count_hint, private_fields, private_class, &lookup_, private_creator);
      };
      auto read = read_body(sendable);
      if (!sendable) {
        const auto* error = std::get_if<PhasedFileFailure>(&read);
        const auto* failed = error ? std::get_if<PhasedInputFailure>(error) : nullptr;
        if (failed && failed->cause.kind == analysis::ExceptionInputError::kInternalValue) {
          if (const auto* slots = ModuleSlots(*owner, sendable_head)) {
            read = read_body(slots);
          }
        }
      }
      if (auto* error = std::get_if<PhasedFileFailure>(&read)) {
        if (const auto* flow = std::get_if<PhasedFlowFailure>(error);
            !sendable && flow && flow->kind == PhasedMethodError::kEnvironment) {
          const auto* cause = std::get_if<analysis::EnvironmentFlowFailure>(&flow->cause);
          if (cause && cause->kind == analysis::EnvironmentFlowError::kAmbiguousJoin)
            if (auto plan = dynamic_method()) return FamilyFunction{std::move(plan)};
        }
        if (const auto* input = std::get_if<PhasedInputFailure>(error);
            !sendable && input && input->cause.kind == analysis::ExceptionInputError::kInternalValue)
          if (auto plan = dynamic_method()) return FamilyFunction{std::move(plan)};
        // Creation, module ownership and ABI are already resolved at this
        // occurrence. Keep the original diagnostic unless the entire leaf
        // protocol, including every guarded external import, is certified.
        const auto* async = std::get_if<AsyncCompletionFailure>(error);
        const auto* site = owner->CreationSite();
        if (async && async->kind == FunctionEmitError::kKind &&
            async->async.check == AsyncCompletionCheck::kPreludeEffects &&
            identity_.contract == SourceContract::kLanguageSourceV10 &&
            occurrence && mode == InputCaptureMode::kConditional && modules_ &&
            owner->Callable() == CallableKind::kAsyncArrow && !owner->Concurrent() &&
            owner->ModuleDomain() == analysis::ModuleDomain::kOrdinary && !sendable &&
            !private_class && !private_creator && private_fields.empty() && !owner->PrivateFieldOwner() &&
            site && site->property == analysis::kNoLiteralProperty &&
            site->creation.kind == analysis::CreationKind::kFunction &&
            site->creation.home_object == analysis::HomeObjectInput::kCurrentFunction) {
          auto leaf = DynamicAsync::Read(file_, header_, index_, *owner, *modules_, module_owner_);
          if (leaf && leaf->MatchesOwner(*owner) && leaf->Record() == modules_->record())
            return FamilyFunction{std::move(leaf)};
        }
        if (auto* failed = std::get_if<PhasedFlowFailure>(error);
            failed && (IsOmittablePhasedFrame(*failed) || failed->UnnormalizedGeneratorEntry())) {
          if (occurrence && !failed->UnnormalizedGeneratorEntry())
            failed->frame_slot_range = FindCloseSlotRange(failed->close_capture_demands, *occurrence);
        }
        Fail(std::move(*error));
      }
      auto function = std::get<FilePhasedFunction>(std::move(read));
      // Repeated forwarding cannot be represented by one native rest
      // parameter or one derived this binding. Keep the verified phased
      // input for every case the original-body plan cannot cover.
      if (function.DerivedFrame() && !sendable && !occurrence && result_.members.empty() &&
          class_mode_ != FamilyClassMode::kRetainRoot && !private_creator &&
          (!root_creator || class_site) && modules_ && owner->ConstructorSite()) {
        auto plan = DynamicAsync::ReadMethod(file_, header_, index_, *owner, *modules_,
            module_owner_, lookup_, roles_, sites_, root_creator);
        if (plan && plan->MatchesOwner(*owner) && plan->Record() == modules_->record())
          return FamilyFunction{std::move(plan)};
      }
      if (occurrence && function.Phases().ConditionalBindingJoin()) {
        const auto refusal = function.OmissionRefusal();
        const auto* failed = refusal ? std::get_if<PhasedFlowFailure>(refusal.get()) : nullptr;
        if (failed) {
          if (const auto range = FindCloseSlotRange(failed->close_capture_demands, *occurrence))
            function.RecordCloseSlotRange(*range);
        }
      }
      if (class_site) {
        const auto& sites = root_creator.Graph().input.sites;
        if (class_site->value < sites.size() && sites[class_site->value])
          function.QualifyLocalFrameCaptures(root_creator, *sites[class_site->value]);
      }
      const auto* module_prefix = class_mode_ == FamilyClassMode::kRetainRoot ? modules_ : nullptr;
      auto qualified = function.QualifyCapturePrefixes(file_, header_, index_, lookup_,
          index_.methods[position.value], module_prefix);
      if (const auto* error = std::get_if<ModulePrefixError>(&qualified)) {
        if (*error == ModulePrefixError::kResourceLimit) Fail(Error::kResourceLimit);
        if (*error == ModulePrefixError::kWorkLimit) Fail(Error::kWorkLimit);
        Fail(*error == ModulePrefixError::kChanged ? abc::MetadataError::kFileChanged : abc::MetadataError::kRead);
      }
      return function;
    };
    const bool phased_module_entry = owner && owner->IsModuleEntry() &&
        class_mode_ == FamilyClassMode::kRetainRoot;
    if (owner && owner->InitializerSite() && owner->InitializerSite()->sendable_receiver) {
      Require(result_.sendable_slots.has_value(), Error::kOccurrence);
      return read_phased(&*result_.sendable_slots);
    }
    // As for module entries, enumeration needs phased event ordering even
    // without a protected region. Use the existing instruction census.
    const bool enumerates = owner && sites_.HasPropertyEnumeration(position);
    // A failed normal array order proof can require the physical selection
    // joins even in a method without handlers. Only a nominated method is
    // reimported. Preserve cleanup and private-class entry ownership.
    const bool replay = owner && !cleanup_entry && !private_creator &&
        iterator_surface_.ForMethod(owner->Target()) == IteratorSurface::kReplay;
    if (carried_environment || phased_module_entry || enumerates || replay || (regions && !cleanup_entry && !private_creator) ||
        (owner && IsGeneratorCallable(owner->Callable()))) return read_phased();
    auto body_mode = cleanup_entry ? FunctionBodyMode::kCleanupEntry :
        private_creator ? FunctionBodyMode::kCleanupPrivateCreator : FunctionBodyMode::kOriginal;
    if (!private_creator && owner && owner->Callable() == CallableKind::kDerivedConstructor &&
        owner->ClassContext() && !owner->ClassContext()->InstanceInitializer())
      body_mode = FunctionBodyMode::kSelectReceiverPhase;
    PrivateEntryAttempt creator_attempt;
    auto* private_attempt = cleanup_entry ? private_entry_ : private_creator ? &creator_attempt : nullptr;
    auto read = ReadFunctionValues(file_, header_, index_, position, identity_,
        InputCaptureMode::kConditional, modules_, owner, modules_input, body_mode, inherited, &lookup_,
        count_hint, private_fields, private_attempt, private_class, entry_frame);
    if (auto* error = std::get_if<FunctionFileFailure>(&read)) {
      if (private_creator && regions)
        if (const auto* cleanup = std::get_if<CleanupFailure>(error))
          if (const auto* reason = std::get_if<CleanupError>(cleanup);
              reason && (*reason == CleanupError::kHandler || *reason == CleanupError::kRethrow ||
                         *reason == CleanupError::kEntry))
            return read_phased();
      if (const auto* route = std::get_if<FunctionFileError>(error);
          route && *route == FunctionFileError::kPhasedReceiver) return read_phased();
      if (auto* input = std::get_if<FunctionInputFailure>(error)) {
        if (auto* failed = std::get_if<analysis::SemanticProofFailure>(&input->cause)) {
          if (owner && failed->definite_named_tdz) {
            return read_phased();
          }
          if (failed->kind == analysis::SemanticProofError::kEnvironment)
            if (auto plan = dynamic_method()) return FamilyFunction{std::move(plan)};
          if (owner && failed->kind == analysis::SemanticProofError::kInternalValue) {
            if (const auto* sendable = ModuleSlots(*owner, sendable_head)) {
              return read_phased(sendable);
            }
          }
        }
      }
      Fail(*error);
    }
    auto function = std::get<FileFunction>(std::move(read));
    if (private_attempt && private_attempt->selected) {
      // Bind installations to this creator's graph before the family
      // projects any of its classes or resolves the members' field accesses.
      auto prepared = ReadClassPrivateInstallations(file_, header_, index_, lookup_, function,
          private_attempt->input);
      std::vector<PrivateEntryInput>().swap(private_attempt->input);
      if (const auto* error = std::get_if<ClassInitializerError>(&prepared)) Fail(*error);
      function.private_installations = std::get<std::shared_ptr<const ClassPrivateInstallations>>(std::move(prepared));
    }
    return function;
  }
  // One census for the creator, with one proof for each private self store.
  // The Closed reader and the whole-family proof discharge the same obligation.
  // Success of either continues the census; the order is published only after
  // every occurrence has been checked.
  template <class Parent>
  void SelfOrder(Parent& parent, FamilyId creator_id) {
    const ClassCreator creator{parent};
    if (creator.SelfOrder() || !creator.Cells() || !creator.Environments() ||
        creator.Initializers().empty()) return;
    const ClassSelfOrder::ReadWitness read = [&](const ClassInitializerCall& call,
        const ClassSelfOrder::CheckWitness& check) {
      auto closed_failure = [&]() -> std::optional<FamilyFileFailure> {
        const auto* private_class = creator.PrivateClassAt(call.creation);
        auto loaded = ReadClassInitializerFunction(file_, header_, index_, lookup_, roles_, sites_,
              creator, call, modules_, InputCaptureMode::kClosed, private_class);
        if (const auto* error = std::get_if<ClassInitializerReadFailure>(&loaded))
          return FamilyFileFailure{*error, method_, parent_, pc_, root_};
        const auto& body = std::get<ClassInitializerFunction>(loaded);
        const MethodConstants constants(file_, header_, index_, body.function.input.Method());
        const auto error = check({call, body, &constants});
        if (!error) return std::nullopt;
        if (*error != ClassSelfOrderError::kObservation) Fail(*error);
        return FamilyFileFailure{*error, method_, parent_, pc_, root_};
      }();
      if (!closed_failure) return;
      if (!ConsumeClassSelf(*closed_failure, parent, call, creator_id)) throw *closed_failure;
    };
    auto checked = ClassSelfOrder::Build(creator, read);
    if (const auto* error = std::get_if<ClassSelfOrderError>(&checked)) Fail(*error);
    auto order = std::get<ClassSelfOrder>(std::move(checked));
    if (order.Stores(creator.Graph()).empty()) return;
    if constexpr (std::is_same_v<Parent, FileFunction>) parent.self_order.emplace(std::move(order));
    else parent.SetSelfOrder(std::move(order));
  }
  // A scoped proof still needs its actual creator tree to bind outer captures.
  template <class Parent>
  bool ConsumeClassSelf(FamilyFileFailure& failure, Parent& parent,
      const ClassInitializerCall& call, FamilyId creator) {
    if (!class_sites_) return false;
    const auto slots = result_.sendable_slots && (result_.sendable_slots->class_storage ||
        (creator.value < result_.members.size() && result_.members[creator.value].module_sendable_head))
        ? result_.sendable_slots : std::nullopt;
    failure.class_self_initialization = ConsumeClassSelfInitialization(
        file_, header_, index_, lookup_, roles_, sites_, *class_sites_,
        parent, call, {*root_, result_.first_owner, {creator.value}}, {modules_, module_owner_, result_.destination, iterator_surface_, result_.lexical_bindings,
               slots});
    if (!failure.class_self_initialization->recovery) return false;
    const auto& recovery = *failure.class_self_initialization->recovery;
    const auto* self = ClassCreator{parent}.Self(call.creation);
    if (self && self->initialization.Evidence().call == call &&
        recovery.kind == ClassSelfInitializationError::kRecoveryGate) {
      return true;
    }
    if (recovery.kind == ClassSelfInitializationError::kRecoveryGate) failure.cause = ClassSelfError::kRecoveryGate;
    else if (recovery.kind == ClassSelfInitializationError::kResourceLimit) failure.cause = ClassSelfError::kResourceLimit;
    else if (recovery.kind == ClassSelfInitializationError::kWorkLimit) failure.cause = ClassSelfError::kWorkLimit;
    return false;
  }
  void ObjectDescriptors(FileFamilyMember& member) {
    const auto& graph = member.function.Graph();
    if (member.object_descriptors) {
      Require(member.object_descriptors->revision == graph.revision &&
          member.object_descriptors->cfg_revision == graph.cfg_revision && member.object_contexts &&
          member.object_contexts->revision == graph.revision, Error::kOccurrence);
      return;
    }
    const MethodConstants constants(file_, header_, index_, member.function.Method());
    const auto* phase = member.function.Phase();
    const auto guarded = phase ? std::span<const analysis::GuardedRead>{phase->GuardedReads().reads}
                               : std::span<const analysis::GuardedRead>{};
    auto read = ReadObjectDescriptors(graph, constants, guarded);
    if (const auto* error = std::get_if<ObjectDescriptorReadFailure>(&read)) Fail(*error);
    member.object_descriptors.emplace(std::get<ObjectDescriptorPlan>(std::move(read)));
    const auto creator = member.function.Phase() ? ClassCreator{*member.function.Phase()} : ClassCreator{member.function.Normal()};
    auto contexts = CreationTreeContext::ResolveObjectMembers(file_, header_, index_, lookup_, roles_, sites_,
        creator, member.object_descriptors->sites, identity_);
    if (const auto* error = std::get_if<CreationContextFailure>(&contexts)) Fail(*error);
    member.object_contexts.emplace(std::get<ObjectCreationContexts>(std::move(contexts)));
  }
  void Add(FamilyFunction function, std::optional<FunctionContext> context,
      std::optional<FamilyCreation> incoming, abc::MethodPosition method) {
    Require(result_.members.size() <= std::numeric_limits<std::uint32_t>::max() - result_.first_owner.value,
        Error::kResourceLimit);
    AppendRoom(result_.members); AppendRoom(stack_);
    const FamilyId id{static_cast<std::uint32_t>(result_.members.size())};
    FileFamilyMember member{std::move(function), std::move(context), std::move(incoming)};
    // Each indexed object-literal method is one more creation at its site.
    std::size_t creations = member.function.Children().size();
    for (const auto child : member.function.Children()) {
      if (child.value >= member.function.Instructions().size() ||
          !std::holds_alternative<analysis::BufferedObjectCreation>(member.function.Instructions()[child.value].operation) ||
          child.value >= member.function.Body().instructions.size()) continue;
      const auto& instruction = member.function.Instructions()[child.value];
      creations += sites_.FindLiteral(member.function.Method(),
          instruction.origin.value_or(member.function.Body().instructions[child.value].offset)).size();
    }
    member.children.reserve(creations);
    // A normal record entry's classes are prepared by the record adapter. A
    // phased module entry is an ordinary phased creator: its classes follow
    // the family path below, like any other phased parent.
    if (id == FileFamily::kRoot && class_mode_ == FamilyClassMode::kRetainRoot && !member.function.Phase()) {
      SelfOrder(member.function.Normal(),id);
      const auto& values = member.function.Normal().values;
      const auto& order = member.function.Normal().self_order;
      const auto& proved = member.function.Normal().private_installations;
      const auto installations = proved ? std::span<const ClassPrivateInstallation>(proved->sites) :
          std::span<const ClassPrivateInstallation>{};
      auto projected = ProjectClassMembers(values.graph, values.initializers.calls,
          values.definitions.sites, order ? &*order : nullptr, {}, nullptr, ClassStorageSource::kExplicit,
          ClassCreator{member.function.Normal()}.InitializerFacts(), installations);
      if (const auto* error = std::get_if<ClassInitializerError>(&projected)) Fail(*error);
      member.class_projection.emplace(std::get<ClassProjection>(std::move(projected)));
    }
    if (const auto* phase = member.function.Phase()) {
      auto created = BindPhasedCreations(file_, header_, index_, lookup_, roles_, sites_, phase->Phases(), phase->Body());
      if (const auto* error = std::get_if<PhasedCreationFailure>(&created)) Fail(*error);
      member.phase_creations.emplace(std::get<PhasedCreations>(std::move(created)));
    }
    result_.members.push_back(std::move(member));
    stack_.push_back({id, method});active_.insert(method);
  }
  const corpus::AbcFile& file_;
  ModuleCapturePrefix::DataFile data_file_{file_};
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  const abc::MethodLookup& lookup_;
  const analysis::MethodRoleIndex& roles_;
  const analysis::FunctionCreationSites& sites_;
  RouteInputIdentity identity_;
  // Forward legacy child limits independently. Discovery has no cumulative quota.

  const RecordModuleContext* modules_;
  ModuleOwnerId module_owner_;
  const analysis::ClassMethodSites* class_sites_ = nullptr;
  std::optional<FrameCreator> class_frame_creator_;
  FileFamily result_;
  bool common_js_carry_ = false;
  bool sendable_slots_checked_ = false;
  bool inherited_sendable_head_ = false;
  FamilyClassMode class_mode_ = FamilyClassMode::kReject;
  IteratorSurface iterator_surface_ = IteratorSurface::kNative;
  std::vector<FamilyCursor> stack_;
  std::set<abc::MethodPosition> active_;
  std::optional<abc::EntityOffset> method_;
  PrivateEntryAttempt* private_entry_ = nullptr;
  std::optional<abc::EntityOffset> root_;
  std::optional<abc::EntityOffset> parent_;
  std::optional<abc::CodeOffset> pc_;
};
}  // namespace
std::variant<FileFamily, FamilyFileFailure> ReadFunctionFamily(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, abc::MethodPosition root,
    RouteInputIdentity identity,
    const RecordModuleContext* modules, const FunctionContext* owner,
    ModuleOwnerId module_owner, FamilyClassMode classes,
    const ParentModuleInput* root_modules, FunctionOwnerId first_owner,
    ClassCreator root_creator, const analysis::ClassMethodSites* class_sites,
    const CaptureStorage* root_storage, ClassRootBinding root_binding,
    FamilySourceDestination destination, IteratorSurface iterator_surface, LexicalBindingMode lexical_bindings,
    const SendableModuleSlots* sendable_slots, const ClassPrivateInstallation* private_class,
    PrivateEntryAttempt* private_entry, std::optional<abc::MethodPosition> module_entry,
    const ClassPrivateFieldSites* template_fields, EntryFrameAttempt* entry_frame) {
  try { return FamilyReader(file, header, index, lookup, roles, sites, identity, modules, module_owner).Read(
      root, owner, classes, root_modules, first_owner, root_creator, class_sites, root_storage, root_binding,
      destination, iterator_surface, lexical_bindings, sendable_slots, private_class, private_entry, module_entry, template_fields, entry_frame);
  } catch (const FamilyFileFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyFileFailure{FamilyFileError::kResourceLimit, {}, {}, {}};
  } catch (const std::length_error&) { return FamilyFileFailure{FamilyFileError::kResourceLimit, {}, {}, {}}; }
}
IteratorSurface SelectIteratorSurface(const GlobalScope* scope) {
  auto result = ResolveHostOperation(scope, HostOperation::kAcquireIterator) &&
      ResolveHostOperation(scope, HostOperation::kCheckObject) &&
      ResolveHostOperation(scope, HostOperation::kCallReceiver)
      ? IteratorSurface{IteratorSurface::kAllowHost, scope->replay_iterator_methods} : IteratorSurface{};
  if (scope) result.guarded_stores = scope->guarded_stores;
  return result;
}
FamilyModuleInput FamilyReadInput(const GlobalScope* scope, FamilyModuleInput input) {
  if (!scope) return input;
  if (const auto* enclosure = scope->module_enclosure) {
    input.context = &enclosure->Context();
    input.owner = enclosure->Owner();
    input.destination = scope->family_destination;
  } else if (scope->record_context) {
    input.context = scope->record_context;
    input.owner = {input.context->record().value};
    input.destination = scope->family_destination;
  }
  input.iterator_surface = SelectIteratorSurface(scope);
  return input;
}
}  // namespace abcd::source

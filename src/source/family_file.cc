#include "family_file.h"
#include "abcd/source/module_enclosure.h"

#include <algorithm>
#include <bit>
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
#include "recovery_scratch.h"

namespace abcd::source {
namespace {
using Error = FamilyFileError;
struct CaptureCreation {
  FamilyId parent;
  analysis::InstructionId site;
};
enum class SendableStorageAccess : std::uint8_t { kRead, kWrite };
// Ordered active-method set: storage/work depend on this occurrence family,
// not on every unrelated method in the file. std::set gives logarithmic cycle
// checks; its rebound allocator charges the actual node before allocation.
template<class T> struct ActiveAllocator {
  using value_type=T;std::size_t* bytes;
  explicit ActiveAllocator(std::size_t& b):bytes(&b){}
  template<class U>ActiveAllocator(const ActiveAllocator<U>& a):bytes(a.bytes){}
  T* allocate(std::size_t n){
    if(n>*bytes/sizeof(T))throw FamilyFileFailure{FamilyFileError::kResourceLimit};
    *bytes-=n*sizeof(T);return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p,std::size_t n) noexcept {
    std::allocator<T>{}.deallocate(p,n);
    *bytes += n * sizeof(T);
  }
  template<class U>bool operator==(const ActiveAllocator<U>& a)const{return bytes==a.bytes;}
};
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
      RouteInputIdentity identity, analysis::SemanticBudget budget, const RecordModuleContext* modules, ModuleOwnerId module_owner)
      : file_(file), header_(header), index_(index), lookup_(lookup), roles_(roles), sites_(sites),
        identity_(identity), budget_(budget), bytes_(budget.bytes), work_(budget.work), modules_(modules), module_owner_(module_owner), active_(std::less<abc::MethodPosition>{},ActiveAllocator<abc::MethodPosition>{bytes_}) {}

  FileFamily Read(abc::MethodPosition root, const FunctionContext* owner,
                  FamilyClassMode classes,
                  const ParentModuleInput* root_modules,
                  FunctionOwnerId first_owner, ClassCreator root_creator,
                  const analysis::ClassMethodSites* class_sites,
                  const CaptureStorage* root_storage,
                  ClassRootBinding root_binding,
                  FamilySourceDestination destination, IteratorSurface iterator_surface,
                  LexicalBindingMode lexical_bindings,
                  const SendableClassSlots* sendable_slots, const ClassPrivateInstallation* private_class,
                  PrivateEntryAttempt* private_entry) {
    private_entry_ = private_entry;
    class_sites_ = class_sites;
    class_mode_ = classes;
    iterator_surface_ = iterator_surface;
    result_.lexical_bindings = lexical_bindings;
    result_.first_owner = first_owner;
    result_.class_roles=&roles_; result_.class_functions=&sites_; result_.class_sites=class_sites;
    Require(root.value < index_.methods.size(), Error::kMethod);
    const auto& entry = index_.methods[root.value];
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
    Admit(1, sizeof(FamilyReader));
    Step(); // Preserve the family-stage work gate before reading any child input.
    if (sendable_slots && root_creator) Step(std::bit_width(root_creator.Instructions().size()) + 1);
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
    }
    const auto inherited = root_site && root_creator.Phase()
        ? root_creator.Phase()->ModuleInputBefore(*root_site) : std::nullopt;
    std::optional<ClassPrivateFieldScope> private_scope;
    auto function = [&] {
      ClassPrivateFieldSites fields;
      if (private_class) {
        Require(owner && root_creator.Normal(), Error::kOccurrence);
        auto bound = ReadClassPrivateFieldSites(*root_creator.Normal(), *owner, *private_class, Remaining());
        if (const auto* error = std::get_if<ClassInitializerError>(&bound)) Fail(*error);
        fields = std::get<ClassPrivateFieldSites>(std::move(bound));
        private_scope = fields.scope;
      }
      const auto bytes = fields.sites.capacity() * sizeof(analysis::PrivateFieldSite);
      Admit(bytes, 1);
      Step(fields.work);
      auto root_body = ReadMethod(root, owner, InputCaptureMode::kConditional,
          root_modules, inherited ? &*inherited : nullptr, false, {}, fields.sites, root_creator, root_site, private_class);
      bytes_ += bytes;
      return root_body;
    }();
    if (!function.Phase() && modules_ && classes == FamilyClassMode::kRetainRoot) {
      auto qualified = ModuleCapturePrefix::Build(file_,header_,index_,lookup_,index_.methods[root.value],
          *modules_,function.Normal().input,Remaining());
      if (const auto* error=std::get_if<ModulePrefixError>(&qualified)) {
        if (*error==ModulePrefixError::kResourceLimit) Fail(Error::kResourceLimit);
        if (*error==ModulePrefixError::kWorkLimit) Fail(Error::kWorkLimit);
        Fail(*error==ModulePrefixError::kChanged ? abc::MetadataError::kFileChanged : abc::MetadataError::kRead);
      }
      function.Normal().module_capture_prefix=std::get<std::optional<ModuleCapturePrefix>>(std::move(qualified));
      if (function.Normal().module_capture_prefix) {
        const auto bytes=function.Normal().module_capture_prefix->AllocatedBytes();
        Admit(bytes,1); Step(function.Normal().module_capture_prefix->Work()); function.Normal().allocated_bytes += bytes;
      }
    }
    if (root_modules) result_.root_modules.emplace(*root_modules);
    Add(std::move(function), {}, {}, root);
    if (private_scope) stack_.back().private_depth = private_scope->depth;
    while (!stack_.empty()) {
      Step();
      const auto cursor = stack_.back();
      const auto& parent = result_.members[cursor.member.value].function;
      method_ = parent.Method(); parent_.reset(); pc_.reset();
      if (cursor.next == parent.Children().size()) {
        Step(2*(std::bit_width(active_.size())+1));active_.erase(cursor.method); stack_.pop_back(); continue;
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
        Step(std::bit_width(sites_.Size()) + 1);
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
        PrepareClassProjection(member, cursor.member);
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
          RequireCreation(std::holds_alternative<analysis::ClassCreation>(operation) ||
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
        const MethodConstants constants(file_, header_, index_, *parent_, {bytes_});
        auto parsed = ReadObjectBuffer(*buffered, *pc_, constants, {bytes_, work_}, ObjectBufferMode::kDescriptors);
        if (const auto* error = std::get_if<BodyEmitFailure>(&parsed)) Fail(*error);
        auto buffer = std::get<ObjectBuffer>(std::move(parsed));
        Admit(buffer.allocated_bytes, 1); Step(buffer.work);
        bool accessors = false;
        for (std::size_t key = 0; key < buffer.keys.size(); ++key) {
          Step(); accessors |= IsBufferAccessor(buffer, key);
        }
        if (accessors) {
          ObjectDescriptors(member);
          const auto& graph = parent.Graph();
          RequireCreation(site.value < graph.input.sites.size() && graph.input.sites[site.value],
              FamilyCreationCheck::kProjectionSite, parent, cursor.member, site);
          const auto allocation = *graph.input.sites[site.value];
          const auto& buffers = member.object_descriptors->buffers;
          const auto found = std::lower_bound(buffers.begin(), buffers.end(), allocation,
              [&](const auto& buffer, auto id) { Step(); return buffer.allocation < id; });
          RequireCreation(found != buffers.end() && found->allocation == allocation && found->buffer,
              FamilyCreationCheck::kProjectionOwner, parent, cursor.member, site);
        }
        Step(std::bit_width(sites_.Size()) + 1);
        const auto methods = sites_.FindLiteral(*parent_, *pc_);
        std::size_t matched = 0;
        for (std::size_t key = 0; key < buffer.keys.size(); ++key) {
          Step(); if (!IsBufferMethod(buffer, key)) continue;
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
        auto parsed = ReadBufferedArray(file_, header_, index_, *parent_, *array, bytes_, {bytes_});
        if (!std::holds_alternative<BufferedArray>(parsed))
          std::visit([&](const auto& error) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(error)>, BufferedArray>) Fail(error);
          }, parsed);
        auto buffer = std::get<BufferedArray>(std::move(parsed));
        Admit(buffer.retained_bytes, 1); Step(buffer.elements.size());
        auto& arrays = result_.members[cursor.member.value].arrays;
        AppendRoom(arrays); arrays.push_back({site, *array, std::move(buffer)});
        continue;
      }
      bool object_method = false;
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
      }
      constexpr std::size_t kMethodLookups = 2;
      Step(std::bit_width(index_.regions.size()) + kMethodLookups * std::bit_width(index_.methods.size()) + 1);
      std::optional<analysis::CreationBinding> normal_binding;
      PhasedCreation* phase_creation = nullptr;
      if (parent.Phase()) {
        auto& creations = result_.members[cursor.member.value].phase_creations;
        RequireCreation(creations.has_value(), FamilyCreationCheck::kPhasedIndex, parent, cursor.member, site);
        Step(std::bit_width(creations->sites.size()) + 1);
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
      Step(2*(std::bit_width(active_.size())+1));Require(!active_.contains(target), Error::kRecursiveCreation);
      Step(std::bit_width(sites_.Size()) + 1);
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
              [&](const auto& item, auto id) { Step(); return item.creation < id; });
          Require(found != contexts.members.end() && found->creation == current && found->context, Error::kOccurrence);
          auto context = std::move(*found->context); found->context.reset();
          Require(context.Site().target == *method_ && context.Site().creator == *parent_ &&
              context.Site().pc == *pc_, Error::kOccurrence);
          return context;
        }
        if (phase_creation) return std::move(phase_creation->context);
        auto result = CreationTreeContext::Resolve(file_, header_, index_, lookup_, roles_, sites_, *occurrence, identity_, Remaining(),
            literal_method ? CreationContextMode::kObjectMethod :
                object_method ? CreationContextMode::kMethodBody : CreationContextMode::kFunction);
        if (const auto* error = std::get_if<CreationContextFailure>(&result)) Fail(*error);
        auto context = std::get<CreationTreeContext>(std::move(result));
        Admit(context.AllocatedBytes(), 1); Step(context.Work()); return context;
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
      Require(index_.methods[target.value].code.has_value(), Error::kMethod);
      const auto module_input = !context.IsSendableFunction() && !parent.Phase()
          ? std::optional<ParentModuleInput>{{parent.Normal().input, site}} : std::nullopt;
      const auto inherited = !context.IsSendableFunction() && parent.Phase()
          ? parent.Phase()->ModuleInputBefore(site) : std::nullopt;
      const auto& renewal = parent.Graph().environment_renewal;
      const bool carried_environment = cursor.carried_environment || (renewal && renewal->CarriedTopology());
      const auto read_child = [&](std::span<const analysis::PrivateFieldSite> fields) {
        return ReadMethod(target, &context, InputCaptureMode::kConditional,
            module_input ? &*module_input : nullptr, inherited ? &*inherited : nullptr, carried_environment,
            CaptureCreation{cursor.member, site}, fields);
      };
      auto child = [&] {
        if (!private_depth) return read_child({});
        auto scope = *private_scope;
        scope.depth = *private_depth;
        auto bound = ReadCapturedPrivateFieldSites(scope, target, Remaining());
        if (const auto* error = std::get_if<ClassInitializerError>(&bound)) Fail(*error);
        const auto& fields = std::get<ClassPrivateFieldSites>(bound);
        const auto bytes = fields.sites.capacity() * sizeof(analysis::PrivateFieldSite);
        Admit(bytes, 1);
        Step(fields.work);
        auto read = read_child(fields.sites);
        bytes_ += bytes;
        return read;
      }();
      // The literal home object has no source binding yet: super lookups in an
      // object-literal method stay a typed refusal at its creation.
      if (literal_method || object_method)
        for (const auto& op : child.Graph().ops) {
          Step();
          const auto super_lookup = std::visit([](const auto& operation) {
            if constexpr (requires { { operation.lookup == analysis::PropertyLookup::kSuper } -> std::convertible_to<bool>; })
              return operation.lookup == analysis::PropertyLookup::kSuper;
            else return false;
          }, op.operation);
          RequireCreation(op.life != analysis::ValueLife::kLive || !super_lookup,
              FamilyCreationCheck::kLiteralMethod, parent, cursor.member, site);
        }
      const auto child_work = child.Capture();
      auto captured = parent.Phase() ? BindPhasedCaptureCells(index_, lookup_, parent.Phase()->Phases(),
          parent.Body(), parent.Phase()->Locals(), *phase_creation, child_work, context, Remaining()) :
          BindCaptureCells(index_, parent.NormalCapture(), child_work, site, *binding, Remaining());
      if (const auto* error = std::get_if<CaptureCellFailure>(&captured)) Fail(*error);
      auto cells = std::get<CaptureCells>(std::move(captured));
      Admit(cells.allocated_bytes, 1); Step(cells.work);
      Require(result_.members.size() < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      // No parent reference may survive Add: member-vector growth moves its
      // FileFunction envelope. All relationship identity is stored as IDs.
      FamilyCreation incoming{cursor.member, site, *binding, std::move(cells)};
      if (phase_creation) incoming.phase_operation = phase_creation->operation;
      Add(std::move(child), std::move(context), std::move(incoming), target);
      stack_.back().carried_environment = carried_environment;
      if (private_depth) stack_.back().private_depth = private_depth;
    }
    // A module may only read its slots inside class bodies, prepared after the
    // DFS. Complete the same census before releasing this entry's input.
    if (result_.members.front().class_projection &&
        result_.members.front().class_projection->sendable_allocation)
      (void)ProveModuleClassSlots(root);
    BindEvaluations(owner, root_creator, root_storage, root_binding);
    if (file_.CheckUnchanged()) Fail(FunctionFileFailure{FunctionFileError::kChanged});
    const auto stack_bytes = stack_.capacity() * sizeof(FamilyCursor);
    std::vector<FamilyCursor>{}.swap(stack_);
    bytes_ += stack_bytes + sizeof(FamilyReader) - sizeof(FileFamily);
    CompactMembers();
    result_.allocated_bytes = budget_.bytes - bytes_;
    RecordPrivateArenas();
    result_.work = budget_.work - work_;
    return std::move(result_);
  }

 private:
  std::optional<analysis::CapturedDepth> RebasePrivateDepth(analysis::CapturedDepth depth,
      const FamilyFunction& parent, const analysis::CreationCapture& capture) {
    using namespace analysis;
    Step();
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
  void CompactMembers() {
    auto& members = result_.members;
    const auto old_capacity = members.capacity();
    const auto count = members.size();
    if (count == old_capacity || count > bytes_ / sizeof(FileFamilyMember) || count > work_) return;
    // Discovery's spare slots are no longer needed. Move once in occurrence
    // order so every FamilyId and all creation edges remain unchanged.
    Step(count);
    {
      std::vector<FileFamilyMember> compact;
      Grow(compact, count);
      for (auto& member : members) compact.push_back(std::move(member));
      members.swap(compact);
    }
    bytes_ += old_capacity * sizeof(FileFamilyMember);
  }
  void RecordPrivateArenas() {
    auto remaining = result_.allocated_bytes;
    const auto released = [&](std::size_t count, std::size_t width) {
      Require(count <= remaining / width, Error::kResourceLimit);
      remaining -= count * width;
    };
    const auto arena = [&]<class T>(const std::vector<T>& items) {
      released(items.capacity(), sizeof(T));
    };
    arena(result_.members);
    for (const auto& member : result_.members) {
      Step();
      // Family construction borrows these backing arrays (or replaces them
      // with an admitted copy). OriginalFlow copies its correspondence and
      // retains separately owned evidence, never these working arrays.
      released(member.function.PrivateInputBytes(), 1);
    }
    result_.released_bytes = result_.allocated_bytes - remaining;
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
    const auto child = result_.members.front().function.Capture();
    auto bound =
        BindClassRootCaptureCells(file_, header_, index_, lookup_, creator,
                                  child, *owner, Remaining(), storage);
    if (const auto* error = std::get_if<CaptureCellFailure>(&bound)) Fail(*error);
    auto cells = std::get<CaptureCells>(std::move(bound));
    pc_ = cells.input.pc;
    Admit(cells.allocated_bytes, 1); Step(cells.work);
    for (const auto& target : cells.targets) {
      Step();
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
    auto planned = PlanFamilyCells(result_, Remaining());
    if (const auto* error = std::get_if<CaptureCellFailure>(&planned)) Fail(*error);
    const auto cost = std::get<FamilyCellCost>(planned); Admit(cost.RetainedBytes(), 1); Step(cost.work);
    // Descendant forwarding must settle before binding the external root. An
    // absent creator keeps the original closed-root refusal, even for count0.
    if (const auto* cells = result_.members.front().function.Cells()) {
      for (const auto& cell : cells->cells) {
        Step();
        if (std::holds_alternative<IncomingCell>(cell.storage)) {
          if (root_binding == ClassRootBinding::kBind) BindRoot(owner, creator, storage);
          break;
        }
      }
    }
    for (std::size_t i = 1; i < result_.members.size(); ++i) {
      Step();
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
          phase->Locals(), {*edge.phase_operation, edge.site, edge.creation}, work, *child.context,
          Remaining(), parent.function.Cells()) :
          BindCaptureCells(index_, parent.function.NormalCapture(), work, edge.site, edge.creation, Remaining());
      if (const auto* error = std::get_if<CaptureCellFailure>(&rebound)) Fail(*error);
      const auto replaced_bytes = edge.cells.allocated_bytes;
      edge.cells = std::get<CaptureCells>(std::move(rebound));
      // Rebinding ran with the old proof still admitted. Its storage dies
      // on replacement, leaving only the checked new proof charged.
      bytes_ += replaced_bytes;
      Admit(edge.cells.allocated_bytes, 1); Step(edge.cells.work);
      auto evaluated = phase ? BindPhasedCaptureEvaluation(index_, lookup_, phase->Phases(), phase->Body(),
          phase->Locals(), {*edge.phase_operation, edge.site, edge.creation}, work, *child.context,
          edge.cells, result_.Owner(edge.parent), owner, Remaining(), parent.function.Cells()) :
          BindCaptureEvaluation(index_, parent.function.NormalCapture(),
              work, edge.site, edge.creation, edge.cells, result_.Owner(edge.parent), owner, Remaining());
      if (const auto* error = std::get_if<CaptureEvaluationFailure>(&evaluated)) Fail(*error);
      auto evaluation = std::get<CapturedFunctionBinding>(std::move(evaluated));
      Admit(evaluation.allocated_bytes, 1); Step(evaluation.work);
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
  void Step(std::uint64_t count = 1) {
    Require(count <= work_, Error::kWorkLimit); work_ -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    Require(count <= bytes_ / width, Error::kResourceLimit); bytes_ -= count * width;
  }
  template <class T> void Grow(std::vector<T>& values, std::size_t count) {
    if (count <= values.capacity()) return;
    const auto old_capacity = values.capacity();
    Admit(count, sizeof(T)); values.reserve(count); Admit(values.capacity() - count, sizeof(T));
    // Both buffers must fit during relocation. Only the replacement stays live.
    bytes_ += old_capacity * sizeof(T);
  }
  template <class T> void AppendRoom(std::vector<T>& values) {
    if (values.size() < values.capacity()) return;
    constexpr std::size_t kGrowth = 2;
    Require(values.size() <= (std::numeric_limits<std::uint32_t>::max() - 1) / kGrowth, Error::kResourceLimit);
    Grow(values, values.empty() ? 1 : values.size() * kGrowth);
  }
  analysis::SemanticBudget Remaining() const { return {bytes_, work_}; }
  // Transient decode within the remaining byte budget; nothing is retained.
  bool TransparentRegionsOnly(const abc::MethodInfo& method, const FunctionContext* owner,
      std::uint32_t instruction_count_hint) {
    auto decoded = abc::DecodeMethodBody(file_, header_.profile, *method.code, {bytes_, instruction_count_hint});
    auto* body = std::get_if<abc::MethodBody>(&decoded);
    const auto* member = owner ? owner->ClassContext() : nullptr;
    // The original completion catch is an input to generator normalization,
    // even if it does nothing but rethrow. Inspect the existing route decode.
    if (body && member && member->MayHavePrivateGeneratorBody() && HasRawGeneratorCreation(*body)) return false;
    return body && analysis::EraseTransparentRethrowRegions(*body) && body->tries.empty();
  }
  bool VisitsSendableStorage(const abc::MethodInfo& method, SendableStorageAccess access,
      std::span<std::uint8_t> readers = {}, bool* reads_class_slot = nullptr) {
    const bool writes = access == SendableStorageAccess::kWrite;
    Step(method.code->instruction_bytes);
    auto decoded = abc::DecodeMethodBody(file_, header_.profile, *method.code, {bytes_});
    const auto* body = std::get_if<abc::MethodBody>(&decoded);
    // A missing or malformed body cannot justify a closed write census.
    if (!body) return writes;
    const auto frame_size = std::uint64_t{method.code->registers} + method.code->arguments;
    for (const auto& instruction : body->instructions) {
      MethodTiming::Poll();
      Step();
      const auto operation = analysis::LiftLexicalInstruction(instruction.decoded, frame_size);
      if (const auto* load = std::get_if<analysis::SendableLoad>(&operation)) {
        if (reads_class_slot) *reads_class_slot = true;
        if (!load->address.depth.value && load->address.slot.value < readers.size()) {
          readers[load->address.slot.value] = 1;
        }
      }
      if (writes ? std::holds_alternative<analysis::PushSendableEnvironment>(operation) ||
                       std::holds_alternative<analysis::SendableStore>(operation)
                 : std::holds_alternative<analysis::SendableLoad>(operation)) return true;
    }
    return false;
  }
  void PrepareClassProjection(FileFamilyMember& member, FamilyId id) try {
    auto* phase = member.function.Phase();
    const auto creator = phase ? ClassCreator{*phase} : ClassCreator{member.function.Normal()};
    const auto storage = id == FileFamily::kRoot && class_mode_ == FamilyClassMode::kRetainRoot &&
        phase && phase->IsModuleEntry() ? ClassStorageSource::kModulePrologue : ClassStorageSource::kExplicit;
    const auto* sendable = creator.SendableEnvironments();
    std::optional<ScopedEffectOrder> order;
    std::optional<NativeModuleClassStorage> module_storage;
    std::optional<MethodTiming> timing;
    if (storage == ClassStorageSource::kModulePrologue && sendable && !sendable->flow.allocations.empty() &&
        IsModuleFamilyDestination(result_.destination) &&
        !creator.Initializers().empty() && creator.Cells() && creator.Environments() &&
        !sendable_slots_checked_ && SupportsModuleClassSlots(creator.Record())) {
      // Self-order preparation reads initializer families. Qualify their
      // Sendable inputs first, with the same storage and effect facts that the
      // source class projection will consume on this unchanged graph.
      timing.emplace(member.function.Method(), member.function.Elapsed());
      order.emplace(creator.Graph(), bytes_);
      Admit(order->Bytes(), 1);
      auto read = NativeModuleClassStorage::Build(creator.Graph(), *sendable, Remaining());
      if (const auto* error = std::get_if<ClassInitializerError>(&read)) Fail(*error);
      module_storage.emplace(std::get<NativeModuleClassStorage>(std::move(read)));
      Admit(module_storage->RetainedBytes(), 1);
      Step(module_storage->Work());
      QualifyModuleClassSlots(member, module_storage->Allocation());
    }
    // Requirement readers schedule class edges through their own worklist.
    if (class_mode_ != FamilyClassMode::kRetainDescendants) {
      if (phase) SelfOrder(*phase, id);
      else SelfOrder(member.function.Normal(), id);
    }
    // The projection adopts the already-live store vector and charges it
    // before its other allocations. Release the caller's copy of that charge.
    if (module_storage) bytes_ += module_storage->RetainedBytes();
    auto projected = ProjectClassMembers(creator.Graph(), creator.Initializers(), Remaining(),
        creator.Definitions(), creator.SelfOrder(), {}, sendable, storage,
        creator.InitializerFacts(), {}, module_storage ? &*module_storage : nullptr);
    if (order) { const auto bytes = order->Bytes(); order.reset(); bytes_ += bytes; }
    if (const auto* error = std::get_if<ClassInitializerError>(&projected)) Fail(*error);
    member.class_projection.emplace(std::get<ClassProjection>(std::move(projected)));
    Admit(member.class_projection->allocated_bytes, 1); Step(member.class_projection->work);
    if (timing) timing->Finish();
  } catch (const MethodTimeout& timeout) {
    throw FamilyFileFailure{timeout, timeout.method, {}, {}, root_};
  }
  bool SupportsModuleClassSlots(abc::EntityOffset record) const {
    if (!modules_) return false;
    if (modules_->OrdinarySynchronous(file_, record)) return true;
    const auto* attributes = modules_->Attributes(file_, record);
    return attributes && attributes->module && attributes->shared.value_or(false) &&
        !attributes->common_js.value_or(false) && !attributes->top_level_await.value_or(false);
  }
  const SendableClassSlots* ModuleClassSlots(const FunctionContext& owner) {
    const auto& method = index_.methods[owner.Position().value];
    if (owner.IsModuleEntry()) return nullptr;
    if (result_.sendable_slots) {
      const auto& slots = *result_.sendable_slots;
      Step(slots.readers ? std::bit_width(slots.readers->methods.size()) + 1 : 1);
      return slots.record == method.owner_offset && slots.Reads(owner.Position()) ? &slots : nullptr;
    }
    if (result_.members.empty() || sendable_slots_checked_ || !SupportsModuleClassSlots(method.owner_offset) ||
        owner.ModuleDomain() != analysis::ModuleDomain::kOrdinary) return nullptr;
    const auto* entry = result_.members.front().function.Phase();
    if (!entry || !entry->IsModuleEntry() || entry->Record() != method.owner_offset ||
        !entry->Phases().SendableEnvironments() ||
        entry->Phases().SendableEnvironments()->flow.allocations.empty() ||
        !VisitsSendableStorage(method, SendableStorageAccess::kRead)) return nullptr;
    return ProveModuleClassSlots(owner.Position());
  }
  const SendableClassSlots* ProveModuleClassSlots(abc::MethodPosition position) try {
    if (result_.sendable_slots) return &*result_.sendable_slots;
    if (sendable_slots_checked_ || !modules_ || !class_sites_ ||
        class_mode_ != FamilyClassMode::kRetainRoot ||
        !IsModuleFamilyDestination(result_.destination)) return nullptr;
    auto& root = result_.members.front();
    const auto* entry = root.function.Phase();
    const auto record_offset = index_.methods[position.value].owner_offset;
    if (!entry || !entry->IsModuleEntry() || entry->Record() != record_offset ||
        !SupportsModuleClassSlots(record_offset)) return nullptr;
    // A hoisted function can be discovered before the first class barrier.
    // Both discovery orders borrow the same creator projection.
    if (!root.class_projection) PrepareClassProjection(root, FileFamily::kRoot);
    if (!sendable_slots_checked_) {
      MethodTiming timing(root.function.Method(), root.function.Elapsed());
      QualifyModuleClassSlots(root, root.class_projection->sendable_allocation);
      timing.Finish();
    }
    return result_.sendable_slots ? &*result_.sendable_slots : nullptr;
  } catch (const MethodTimeout& timeout) {
    throw FamilyFileFailure{timeout, timeout.method, {}, {}, root_};
  }
  void QualifyModuleClassSlots(const FileFamilyMember& root, std::optional<analysis::OpId> allocation) {
    sendable_slots_checked_ = true;
    if (!allocation) return;
    const auto record_offset = root.function.Phase()->Record();
    const auto count = std::get<analysis::PushSendableEnvironment>(
        root.function.Graph().ops[allocation->value].operation).slots;
    // Shared records supply the same module object. Ordinary records may use
    // its clone; both must keep the original head (GenerateSendableFuncModule
    // and RuntimeCreateSharedClass in the pinned runtime).
    // Any write or publication of a new head by another body invalidates the
    // class-only premise, even when that body is outside this family.
    // Metadata records are sorted by entity offset and own contiguous methods.
    Step(std::bit_width(index_.records.size()) + 1);
    const auto record = std::lower_bound(index_.records.begin(), index_.records.end(), record_offset,
        [](const auto& item, auto offset) { return item.offset < offset; });
    if (record == index_.records.end() || record->offset != record_offset ||
        record->first_method > index_.methods.size() ||
        record->method_count > index_.methods.size() - record->first_method) return;
    const auto methods = std::span(index_.methods).subspan(record->first_method, record->method_count);
    SendableClassSlots::Census readers;
    Grow(readers.slots, count); readers.slots.resize(count);
    for (std::size_t ordinal = 0; ordinal < methods.size(); ++ordinal) {
      const auto& candidate = methods[ordinal];
      bool reads_class_slot = false;
      MethodTiming::Poll();
      Step(2 * std::bit_width(sites_.Size()) + std::bit_width(class_sites_->OpenCreatorCount()) +
          std::bit_width(sites_.OpenLiteralCreatorCount()) + 4);
      if (candidate.owner_offset != record->offset ||
          class_sites_->HasOpenClassTargets(candidate.offset) ||
          sites_.HasOpenLiteralTargets(candidate.offset) ||
          (candidate.code && candidate.offset != root.function.Method() &&
           VisitsSendableStorage(candidate, SendableStorageAccess::kWrite, readers.slots, &reads_class_slot)))
        return;
      if (reads_class_slot) {
        if (record->first_method + ordinal > UINT32_MAX) return;
        AppendRoom(readers.methods);
        Step();
        readers.methods.push_back({static_cast<std::uint32_t>(record->first_method + ordinal)});
      }
      for (const auto id : sites_.FromCreator(candidate.offset)) {
        MethodTiming::Poll();
        Step(); const auto* site = sites_.At(id);
        if (!site || site->resolved.position.value >= index_.methods.size() ||
            index_.methods[site->resolved.position.value].owner_offset != record->offset) return;
      }
    }
    // This shared proof outlives the reader. Debit the real allocation now;
    // destroying the census must not refund into the reader's stack ledger.
    TreeCheckBudget admission(Remaining());
    try {
      auto shared = std::allocate_shared<const SendableClassSlots::Census>(
          RecoveryAllocator<SendableClassSlots::Census>{admission}, std::move(readers));
      Admit(admission.ActiveBytes(), 1);
      result_.sendable_slots.emplace(SendableClassSlots{identity_, record->offset, count, std::move(shared)});
    } catch (TreeStructureError) {
      Fail(Error::kResourceLimit);
    }
  }
  std::optional<FrameSlotRangeEvidence> FindCloseSlotRange(
      std::span<const CloseCaptureDemand> demands, CaptureCreation occurrence) {
    using namespace analysis;
    std::uint64_t consumed = 0, skipped = 0;
    // Demands are ordered by captured depth. Walk each actual creator once,
    // serving every request in its local prefix before moving to its parent.
    while (!demands.empty() && work_) {
      Step();
      const auto& member = result_.members[occurrence.parent.value];
      const auto& function = member.function;
      const auto* phase = function.Phase();
      const auto creator = phase ? ClassCreator{*phase} : ClassCreator{function.Normal()};
      const auto* environments = creator.Environments();
      const auto& sites = creator.Graph().input.sites;
      if (!environments || environments->flow.renewal || (phase && phase->Phases().ConditionalBindingJoin()) ||
          occurrence.site.value >= sites.size() || !sites[occurrence.site.value]) return {};
      const auto& before = environments->flow.before;
      const auto op = sites[occurrence.site.value]->value;
      if (op >= before.size() || !before[op]) return {};
      const auto& index = environments->flow.environments;
      const auto chain = index.Chain(*before[op]);
      if (!chain) return {};
      while (!demands.empty()) {
        const auto& demand = demands.front();
        const auto depth = demand.selection.depth.value + skipped - consumed;
        if (depth >= chain->locals) break;
        const auto work = 1 + std::bit_width(depth);
        if (work > work_) return {};
        Step(work);
        const auto resolved = index.AncestorAt(*before[op], {static_cast<std::uint32_t>(depth)});
        const auto* ref = std::get_if<EnvironmentRef>(&resolved);
        const auto* local = ref ? std::get_if<EnvironmentId>(ref) : nullptr;
        const auto* frame = local ? index.Find(*local) : nullptr;
        if (!frame) return {};
        if (demand.selection.slot.value >= frame->allocation.slots) {
          const auto& instruction = creator.Instructions()[occurrence.site.value];
          return FrameSlotRangeEvidence{demand.pc, creator.Method(), instruction.origin.value_or(instruction.pc),
              demand.selection.slot, frame->allocation.slots};
        }
        demands = demands.subspan(1);
      }
      if (!member.incoming) return {};
      consumed += chain->locals;
      skipped += chain->outer.value;
      occurrence = {member.incoming->parent, member.incoming->site};
    }
    return {};
  }
  analysis::EntryFrameCount EntryFramesFor(ClassCreator creator, analysis::InstructionId site) {
    Step();
    const auto& sites = creator.Graph().input.sites;
    if (site.value >= sites.size() || !sites[site.value]) return {};
    // Only the physical local prefix establishes frames at invocation entry.
    const auto chain = creator.CaptureChainAt(*sites[site.value]);
    return chain ? analysis::EntryFrameCount{chain->locals} : analysis::EntryFrameCount{};
  }
  analysis::EntryFrameCount EntryFramesFor(CaptureCreation occurrence) {
    const auto& parent = result_.members[occurrence.parent.value].function;
    const auto creator = parent.Phase() ? ClassCreator{*parent.Phase()} : ClassCreator{parent.Normal()};
    return EntryFramesFor(creator, occurrence.site);
  }
  analysis::EntryFrameCount EntryFramesFor(ClassCreator creator, const FunctionContext& owner,
      abc::EntityOffset record, std::optional<analysis::InstructionId> known_site) {
    const auto* member = owner.ClassSite();
    if (!creator || !member || member->creation.kind != abc::ClassKind::kOrdinary ||
        member->creator != creator.Method() || creator.Identity() != owner.Identity() ||
        creator.Record() != record) return {};
    if (!known_site) {
      Step(std::bit_width(creator.Instructions().size()) + 1);
      known_site = creator.Site(owner);
    }
    if (!known_site) return {};
    const auto site = *known_site;
    if (const auto* normal = creator.Normal()) {
      if (!normal->input.IsCreatorOf(owner, record, site)) return {};
    } else {
      const auto& graph = creator.Graph();
      if (site.value >= graph.input.sites.size() || !graph.input.sites[site.value]) return {};
      const auto point = creator.Point(*graph.input.sites[site.value]);
      if (!point || point->instruction != site || point->original != member->pc ||
          site.value >= creator.Instructions().size()) return {};
      const auto* creation = std::get_if<analysis::ClassCreation>(&creator.Instructions()[site.value].operation);
      if (!creation || *creation != member->creation) return {};
    }
    // Ordinary methods spelt in the same class literal get the creation's
    // environment. The later root binder must still prove each captured slot.
    return EntryFramesFor(creator, site);
  }
  FamilyFunction ReadMethod(abc::MethodPosition position, const FunctionContext* owner,
      InputCaptureMode mode = InputCaptureMode::kClosed, const ParentModuleInput* modules_input = nullptr,
      const InheritedModuleInput* inherited = nullptr, bool carried_environment = false,
      std::optional<CaptureCreation> occurrence = {},
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      ClassCreator root_creator = {}, std::optional<analysis::InstructionId> root_site = {},
      const ClassPrivateInstallation* private_class = nullptr) {
    Require(position.value < index_.methods.size() && index_.methods[position.value].code, Error::kMethod);
    MethodElapsed elapsed;
    try {
      MethodTiming timing(index_.methods[position.value].offset, elapsed);
      auto function = [&] {
        const MethodPerformanceScope performance(MethodPhase::kRead);
        return ReadMethodBody(position, owner, mode, modules_input, inherited, carried_environment,
            occurrence, private_fields, root_creator, root_site, private_class);
      }();
      timing.Finish();
      function.Elapsed() = elapsed;
      return function;
    } catch (const MethodTimeout& timeout) { Fail(timeout); }
  }
  FamilyFunction ReadMethodBody(abc::MethodPosition position, const FunctionContext* owner,
      InputCaptureMode mode, const ParentModuleInput* modules_input, const InheritedModuleInput* inherited,
      bool carried_environment, std::optional<CaptureCreation> occurrence,
      std::span<const analysis::PrivateFieldSite> private_fields,
      ClassCreator root_creator, std::optional<analysis::InstructionId> root_site,
      const ClassPrivateInstallation* private_class) {
    // Regions that only rethrow are semantically absent: such a method stays
    // on the normal route, which erases them identically on its own decode.
    const auto count_hint = sites_.InstructionCount(position);
    const bool regions = index_.methods[position.value].code->try_count &&
        !TransparentRegionsOnly(index_.methods[position.value], owner, count_hint);
    const bool cleanup_entry = !owner && modules_ && class_mode_ == FamilyClassMode::kRetainRoot && regions;
    // The phase graph retains an original exceptional port even for a guard
    // which propagates to the caller. A native binding's implicit TDZ cannot
    // replace that guard once an enclosing generation uses private storage.
    const auto read_phased = [&](const SendableClassSlots* sendable = nullptr) -> FamilyFunction {
      Require(owner != nullptr, Error::kOccurrence);
      Require(owner->Position() == position && owner->Target() == index_.methods[position.value].offset &&
          owner->Identity() == identity_, Error::kOccurrence);
      std::optional<PhasedModuleBinding> modules;
      if (modules_) modules.emplace(PhasedModuleBinding{file_, header_, index_, *modules_, module_owner_});
      const auto carry = IsModuleFamilyDestination(result_.destination)
          ? analysis::EnvironmentCarryMode::kTopologyOnly : analysis::EnvironmentCarryMode::kReject;
      const auto entry_frames = occurrence ? EntryFramesFor(*occurrence) :
          EntryFramesFor(root_creator, *owner, index_.methods[position.value].owner_offset, root_site);
      const auto read_body = [&](const SendableClassSlots* slots) {
        return FilePhasedFunction::Read(file_, header_, index_, *owner, Remaining(),
            modules ? &*modules : nullptr, mode, modules_input, inherited, carry, iterator_surface_,
            result_.lexical_bindings, slots, entry_frames, count_hint, private_fields, private_class);
      };
      auto read = read_body(sendable);
      if (!sendable) {
        const auto* error = std::get_if<PhasedFileFailure>(&read);
        const auto* failed = error ? std::get_if<PhasedInputFailure>(error) : nullptr;
        if (failed && failed->cause.kind == analysis::ExceptionInputError::kInternalValue) {
          if (const auto* slots = ModuleClassSlots(*owner)) {
            Step(failed->work);
            read = read_body(slots);
          }
        }
      }
      if (auto* error = std::get_if<PhasedFileFailure>(&read)) {
        if (auto* failed = std::get_if<PhasedInputFailure>(error)) {
          failed->allocated_bytes += budget_.bytes - bytes_;
          failed->work += budget_.work - work_;
        }
        if (auto* failed = std::get_if<PhasedFlowFailure>(error);
            failed && (IsOmittablePhasedFrame(*failed) || failed->UnnormalizedGeneratorEntry())) {
          if (occurrence && !failed->UnnormalizedGeneratorEntry())
            failed->frame_slot_range = FindCloseSlotRange(failed->close_capture_demands, *occurrence);
          failed->allocated_bytes += budget_.bytes - bytes_;
          failed->work += budget_.work - work_;
        }
        if (auto* failed = std::get_if<PhasedControlFailure>(error); failed && failed->input_gap) {
          failed->input_gap->allocated_bytes += budget_.bytes - bytes_;
          failed->input_gap->work += budget_.work - work_;
        }
        Fail(std::move(*error));
      }
      auto function = std::get<FilePhasedFunction>(std::move(read));
      Admit(function.AllocatedBytes(), 1); Step(function.Work());
      const auto before = function.AllocatedBytes();
      const auto* module_prefix = class_mode_ == FamilyClassMode::kRetainRoot ? modules_ : nullptr;
      auto qualified = function.QualifyCapturePrefixes(file_, header_, index_, lookup_,
          index_.methods[position.value], module_prefix, Remaining());
      if (const auto* error = std::get_if<ModulePrefixError>(&qualified)) {
        if (*error == ModulePrefixError::kResourceLimit) Fail(Error::kResourceLimit);
        if (*error == ModulePrefixError::kWorkLimit) Fail(Error::kWorkLimit);
        Fail(*error == ModulePrefixError::kChanged ? abc::MetadataError::kFileChanged : abc::MetadataError::kRead);
      }
      Admit(function.AllocatedBytes() - before, 1);
      Step(std::get<std::uint64_t>(qualified));
      return function;
    };
    const bool phased_module_entry = owner && owner->IsModuleEntry() &&
        class_mode_ == FamilyClassMode::kRetainRoot;
    if (owner && owner->InitializerSite() && owner->InitializerSite()->sendable_receiver) {
      Require(result_.sendable_slots.has_value(), Error::kOccurrence);
      return read_phased(&*result_.sendable_slots);
    }
    if (carried_environment || phased_module_entry || (regions && !cleanup_entry) ||
        (owner && IsGeneratorCallable(owner->Callable()))) return read_phased();
    auto body_mode = cleanup_entry ? FunctionBodyMode::kCleanupEntry : FunctionBodyMode::kOriginal;
    if (owner && owner->Callable() == CallableKind::kDerivedConstructor &&
        owner->ClassContext() && !owner->ClassContext()->InstanceInitializer())
      body_mode = FunctionBodyMode::kSelectReceiverPhase;
    auto read = ReadFunctionValues(file_, header_, index_, position, identity_,
        InputCaptureMode::kConditional, Remaining(), modules_, owner, modules_input, body_mode, inherited, &lookup_,
        count_hint, private_fields, cleanup_entry ? private_entry_ : nullptr, private_class);
    if (auto* error = std::get_if<FunctionFileFailure>(&read)) {
      if (const auto* route = std::get_if<FunctionFileError>(error);
          route && *route == FunctionFileError::kPhasedReceiver) return read_phased();
      if (auto* input = std::get_if<FunctionInputFailure>(error)) {
        if (auto* failed = std::get_if<analysis::SemanticFailure>(&input->cause);
            failed && failed->kind == analysis::SemanticError::kUnnormalizedGeneratorEntry) {
          failed->allocated_bytes += budget_.bytes - bytes_;
          failed->work_units += budget_.work - work_;
        }
        if (auto* failed = std::get_if<analysis::SemanticProofFailure>(&input->cause)) {
          if (owner && failed->definite_named_tdz) {
            Step(failed->work_units);
            return read_phased();
          }
          if (owner && failed->kind == analysis::SemanticProofError::kInternalValue) {
            if (const auto* sendable = ModuleClassSlots(*owner)) {
              Step(failed->work_units);
              return read_phased(sendable);
            }
          }
          failed->allocated_bytes += budget_.bytes - bytes_;
          failed->work_units += budget_.work - work_;
        }
      }
      Fail(*error);
    }
    auto function = std::get<FileFunction>(std::move(read));
    Admit(function.allocated_bytes, 1);
    if (cleanup_entry && private_entry_ && private_entry_->selected) {
      // Keep the one installation binding in the entry's existing method
      // deadline. The class reader and record projection borrow this result.
      auto prepared = ReadClassPrivateInstallations(file_, header_, index_, lookup_, function, Remaining(),
          private_entry_->input);
      const auto bytes = private_entry_->input.capacity() * sizeof(PrivateEntryInput);
      std::vector<PrivateEntryInput>().swap(private_entry_->input);
      bytes_ += bytes;
      function.allocated_bytes -= bytes;
      if (const auto* error = std::get_if<ClassInitializerError>(&prepared)) Fail(*error);
      private_entry_->installations = std::get<std::shared_ptr<const ClassPrivateInstallations>>(std::move(prepared));
      if (private_entry_->installations) {
        Admit(private_entry_->installations->allocated_bytes, 1);
        Step(private_entry_->installations->work);
      }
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
    std::size_t retained_initializers = 0;
    const ClassSelfOrder::ReadWitness read = [&](const ClassInitializerCall& call,
        const ClassSelfOrder::CheckWitness& check, analysis::SemanticBudget& left) {
      const auto charge = [&](std::size_t bytes, std::uint64_t work) {
        Require(bytes <= left.bytes, Error::kResourceLimit);
        Require(work <= left.work, Error::kWorkLimit);
        left.bytes -= bytes;
        left.work -= work;
      };
      const auto available = left.bytes;
      auto closed_failure = [&]() -> std::optional<FamilyFileFailure> {
        const ClassPrivateInstallation* private_class = nullptr;
        if (creator.Normal() && private_entry_ && private_entry_->installations) {
          const auto& installations = private_entry_->installations->sites;
          const auto found = std::ranges::lower_bound(installations, call.creation, [&](auto a, auto b) {
            charge(0, 1); return a < b;
          }, &ClassPrivateInstallation::Creation);
          if (found != installations.end() && found->Creation() == call.creation && found->Matches(creator.Graph()))
            private_class = &*found;
        }
        auto loaded = ReadClassInitializerFunction(file_, header_, index_, lookup_, roles_, sites_,
              creator, call, left, modules_, InputCaptureMode::kClosed, private_class);
        if (const auto* error = std::get_if<ClassInitializerReadFailure>(&loaded))
          return FamilyFileFailure{*error, method_, parent_, pc_, root_};
        const auto& body = std::get<ClassInitializerFunction>(loaded);
        charge(body.function.allocated_bytes, 0);
        charge(body.context.AllocatedBytes(), body.Work());
        const MethodConstants constants(file_, header_, index_, body.function.input.Method(),
                                        abc::StringBudget{left.bytes});
        const auto error = check({call, body, &constants});
        if (!error) return std::nullopt;
        if (*error != ClassSelfOrderError::kObservation) Fail(*error);
        return FamilyFileFailure{*error, method_, parent_, pc_, root_};
      }();
      left.bytes = available;
      if (!closed_failure) return;
      if (!ConsumeClassSelf(*closed_failure, parent, call, creator_id, left)) throw *closed_failure;
      // The creator retains these families; a copy of the order proof owns
      // only its stores, installation sites and optional prefixes.
      retained_initializers += available - left.bytes;
    };
    auto checked = ClassSelfOrder::Build(creator, Remaining(), read);
    if (const auto* error = std::get_if<ClassSelfOrderError>(&checked)) Fail(*error);
    auto order = std::get<ClassSelfOrder>(std::move(checked));
    Admit(retained_initializers, 1);
    Admit(order.AllocatedBytes(), 1); Step(order.Work());
    if (order.Stores(creator.Graph()).empty()) return;
    if constexpr (std::is_same_v<Parent, FileFunction>) parent.self_order.emplace(std::move(order));
    else parent.SetSelfOrder(std::move(order));
  }
  // A scoped proof still needs its actual creator tree to bind outer captures.
  template <class Parent>
  bool ConsumeClassSelf(FamilyFileFailure& failure, Parent& parent,
      const ClassInitializerCall& call, FamilyId creator, analysis::SemanticBudget& left) {
    if (!class_sites_) return false;
    failure.class_self_initialization = ConsumeClassSelfInitialization(
        file_, header_, index_, lookup_, roles_, sites_, *class_sites_,
        parent, call, {*root_, result_.first_owner, {creator.value}},
        left, {modules_, module_owner_, result_.destination, iterator_surface_, result_.lexical_bindings,
               result_.sendable_slots});
    if (!failure.class_self_initialization->recovery) return false;
    const auto& recovery = *failure.class_self_initialization->recovery;
    const auto* self = ClassCreator{parent}.Self(call.creation);
    if (self && self->initialization.Evidence().call == call &&
        recovery.kind == ClassSelfInitializationError::kRecoveryGate) {
      Require(self->allocated_bytes <= left.bytes, Error::kResourceLimit);
      Require(self->work <= left.work, Error::kWorkLimit);
      left.bytes -= self->allocated_bytes;
      left.work -= self->work;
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
    const MethodConstants constants(file_, header_, index_, member.function.Method(), {bytes_});
    auto read = ReadObjectDescriptors(graph, constants, Remaining());
    if (const auto* error = std::get_if<ObjectDescriptorReadFailure>(&read)) Fail(*error);
    member.object_descriptors.emplace(std::get<ObjectDescriptorPlan>(std::move(read)));
    Admit(member.object_descriptors->allocated_bytes, 1); Step(member.object_descriptors->work);
    const auto creator = member.function.Phase() ? ClassCreator{*member.function.Phase()} : ClassCreator{member.function.Normal()};
    auto contexts = CreationTreeContext::ResolveObjectMembers(file_, header_, index_, lookup_, roles_, sites_,
        creator, member.object_descriptors->sites, identity_, Remaining());
    if (const auto* error = std::get_if<CreationContextFailure>(&contexts)) Fail(*error);
    member.object_contexts.emplace(std::get<ObjectCreationContexts>(std::move(contexts)));
    Admit(member.object_contexts->allocated_bytes, 1); Step(member.object_contexts->work);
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
      Step();
      if (child.value >= member.function.Instructions().size() ||
          !std::holds_alternative<analysis::BufferedObjectCreation>(member.function.Instructions()[child.value].operation) ||
          child.value >= member.function.Body().instructions.size()) continue;
      const auto& instruction = member.function.Instructions()[child.value];
      Step(std::bit_width(sites_.Size()) + 1);
      creations += sites_.FindLiteral(member.function.Method(),
          instruction.origin.value_or(member.function.Body().instructions[child.value].offset)).size();
    }
    Grow(member.children, creations);
    // A normal record entry's classes are prepared by the record adapter. A
    // phased module entry is an ordinary phased creator: its classes follow
    // the family path below, like any other phased parent.
    if (id == FileFamily::kRoot && class_mode_ == FamilyClassMode::kRetainRoot && !member.function.Phase()) {
      SelfOrder(member.function.Normal(),id);
      const auto& values = member.function.Normal().values;
      const auto& order = member.function.Normal().self_order;
      const auto installations = private_entry_ && private_entry_->installations ?
          std::span<const ClassPrivateInstallation>(private_entry_->installations->sites) :
          std::span<const ClassPrivateInstallation>{};
      auto projected = ProjectClassMembers(values.graph, values.initializers.calls, Remaining(),
          values.definitions.sites, order ? &*order : nullptr, {}, nullptr, ClassStorageSource::kExplicit,
          ClassCreator{member.function.Normal()}.InitializerFacts(), installations);
      if (const auto* error = std::get_if<ClassInitializerError>(&projected)) Fail(*error);
      member.class_projection.emplace(std::get<ClassProjection>(std::move(projected)));
      Admit(member.class_projection->allocated_bytes, 1); Step(member.class_projection->work);
    }
    if (const auto* phase = member.function.Phase()) {
      auto created = BindPhasedCreations(file_, header_, index_, lookup_, roles_, sites_, phase->Phases(), phase->Body(), Remaining());
      if (const auto* error = std::get_if<PhasedCreationFailure>(&created)) Fail(*error);
      member.phase_creations.emplace(std::get<PhasedCreations>(std::move(created)));
      Admit(member.phase_creations->allocated_bytes, 1); Step(member.phase_creations->work);
    }
    result_.members.push_back(std::move(member));
    // The standalone read and its inner input each admit their own envelope.
    // The member vector owns both after the move. Keep the backing proof
    // allocations and the standalone storage used by the phased route.
    if (!result_.members.back().function.Phase())
      bytes_ += sizeof(FileFunction) + sizeof(FunctionInput);
    stack_.push_back({id, method});Step(2*(std::bit_width(active_.size())+1));active_.insert(method);
  }
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  const abc::MethodLookup& lookup_;
  const analysis::MethodRoleIndex& roles_;
  const analysis::FunctionCreationSites& sites_;
  RouteInputIdentity identity_;
  analysis::SemanticBudget budget_;
  std::size_t bytes_;
  std::uint64_t work_;
  const RecordModuleContext* modules_;
  ModuleOwnerId module_owner_;
  const analysis::ClassMethodSites* class_sites_ = nullptr;
  FileFamily result_;
  bool sendable_slots_checked_ = false;
  FamilyClassMode class_mode_ = FamilyClassMode::kReject;
  IteratorSurface iterator_surface_ = IteratorSurface::kNative;
  std::vector<FamilyCursor> stack_;
  std::set<abc::MethodPosition,std::less<abc::MethodPosition>,ActiveAllocator<abc::MethodPosition>> active_;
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
    RouteInputIdentity identity, analysis::SemanticBudget budget,
    const RecordModuleContext* modules, const FunctionContext* owner,
    ModuleOwnerId module_owner, FamilyClassMode classes,
    const ParentModuleInput* root_modules, FunctionOwnerId first_owner,
    ClassCreator root_creator, const analysis::ClassMethodSites* class_sites,
    const CaptureStorage* root_storage, ClassRootBinding root_binding,
    FamilySourceDestination destination, IteratorSurface iterator_surface, LexicalBindingMode lexical_bindings,
    const SendableClassSlots* sendable_slots, const ClassPrivateInstallation* private_class,
    PrivateEntryAttempt* private_entry) {
  try { return FamilyReader(file, header, index, lookup, roles, sites, identity, budget, modules, module_owner).Read(
      root, owner, classes, root_modules, first_owner, root_creator, class_sites, root_storage, root_binding,
      destination, iterator_surface, lexical_bindings, sendable_slots, private_class, private_entry);
  } catch (const FamilyFileFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyFileFailure{FamilyFileError::kResourceLimit, {}, {}, {}};
  } catch (const std::length_error&) { return FamilyFileFailure{FamilyFileError::kResourceLimit, {}, {}, {}}; }
}
IteratorSurface SelectIteratorSurface(const GlobalScope* scope) {
  return ResolveHostOperation(scope, HostOperation::kAcquireIterator) &&
      ResolveHostOperation(scope, HostOperation::kCheckObject) &&
      ResolveHostOperation(scope, HostOperation::kCallReceiver)
      ? IteratorSurface::kAllowHost : IteratorSurface::kNative;
}
FamilyModuleInput FamilyReadInput(const GlobalScope* scope, FamilyModuleInput input) {
  if (!scope) return input;
  if (const auto* enclosure = scope->module_enclosure) {
    input.context = &enclosure->Context();
    input.owner = enclosure->Owner();
    input.destination = scope->family_destination;
  } else if (scope->script_context) {
    input.context = scope->script_context;
    input.owner = {input.context->record().value};
    input.destination = scope->family_destination;
  }
  input.iterator_surface = SelectIteratorSurface(scope);
  return input;
}
}  // namespace abcd::source

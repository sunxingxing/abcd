// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "prepared_family.h"
#include "class_inner_scope.h"
#include "class_tree.h"

#include <new>
#include <stdexcept>
#include <algorithm>
#include "abcd/source/module_enclosure.h"

namespace abcd::source {
namespace {
MethodRouteReceipt ConstructionReceipt(const FamilyMember& member) {
  MethodRouteReceipt receipt;
  receipt.identity = member.tree.identity;
  receipt.method = member.tree.method;
  receipt.record = member.record;
  receipt.route = SourceRoute::kValueTree;
  if (member.tree.conditional_binding_join) receipt.stage = SourceStage::kControlFrozen;
  else receipt.stage = member.tree.recovery_issues.empty() ? SourceStage::kTreeVerified : SourceStage::kBindingsFrozen;
  receipt.coverage = Coverage::kIncomplete;
  receipt.work_revision = member.tree.value_revision.value;
  return receipt;
}
}  // namespace
struct PreparedFamily::Storage {
  FunctionContext context;
  ConstructedFamily family;
  std::size_t allocated_bytes;
  std::uint64_t work;
};
PreparedFamily::PreparedFamily(std::unique_ptr<const Storage> storage) : storage_(std::move(storage)) {}
PreparedFamily::PreparedFamily(PreparedFamily&&) noexcept = default;
PreparedFamily& PreparedFamily::operator=(PreparedFamily&&) noexcept = default;
PreparedFamily::~PreparedFamily() = default;
const ConstructedFamily& PreparedFamily::Family() const { return storage_->family; }
const RouteInputIdentity& PreparedFamily::Identity() const { return storage_->context.Identity(); }
const ClassTreeContext* PreparedFamily::ClassContext() const { return storage_->context.ClassContext(); }
const analysis::ClassMethodSite* PreparedFamily::ClassCreation() const { return storage_->context.ClassSite(); }
const ClassDefinedMember* PreparedFamily::DefinedMemberCreation() const {
  const auto* context = storage_->context.ClassContext();
  return context ? context->DefinedMember() : nullptr;
}
const analysis::FunctionCreationSite* PreparedFamily::FunctionCreation() const { return storage_->context.CreationSite(); }
std::u16string_view PreparedFamily::Name() const { return storage_->context.Name(); }
MethodRouteReceipt PreparedFamily::Receipt(FamilyId member) const {
  return ConstructionReceipt(storage_->family.members.at(member.value));
}
std::size_t PreparedFamily::AllocatedBytes() const {
  return 0;
}
namespace {
using Error = FamilyPrepareError;
void Require(bool ok, Error error) { if (!ok) throw FamilyPrepareFailure{error}; }
void CheckPlacement(const FunctionContext& root, FamilyDestination destination) {
  const auto expected = root.InitializerSite() ? FunctionFragment::kStaticFields :
      root.ClassContext() ? FunctionFragment::kClassMember : FunctionFragment::kFunctionExpression;
  Require(destination.fragment == expected, Error::kPlacement);
}
template<class T, class E> T Take(std::variant<T, E> result) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  throw FamilyPrepareFailure{std::get<E>(std::move(result))};
}
std::optional<ParentModuleInput> ModuleInputAt(ClassCreator creator,
                                               const FunctionContext& owner) {
  if (creator.Phase()) return {};
  const auto site = creator.Site(owner);
  Require(site.has_value(), Error::kModules);
  return ParentModuleInput{creator.Normal()->input, *site};
}
}  // namespace
std::variant<PreparedFamily, FamilyPrepareFailure> PreparedFamily::PrepareCreated(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
    analysis::FunctionSiteId site, RouteInputIdentity identity,
    FamilyDestination destination) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);

    auto context = Take<CreationTreeContext, CreationContextFailure>(CreationTreeContext::Resolve(
        file, header, index, lookup, roles, sites, site, identity));
    return Prepare(file, header, index, lookup, roles, sites,
        FunctionContext{std::move(context)}, destination);
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<PreparedFamily, FamilyPrepareFailure> PreparedFamily::PrepareClass(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, analysis::ClassSiteId site,
    RouteInputIdentity identity, FamilyDestination destination, RecoveryMode recovery,
    const ParentModuleInput* modules, ClassCreator creator, const ClassPrivateInstallation* private_class) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);

    auto context = Take<ClassTreeContext, ClassContextFailure>(ClassTreeContext::Resolve(
        file, header, index, lookup, roles, classes, site, identity,
        FamilyReadInput(destination.globals).destination));
    return Prepare(file, header, index, lookup, roles, functions,
        FunctionContext{std::move(context), creator.ModuleDomain()}, destination, recovery, modules, creator, private_class);
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<PreparedFamily, FamilyPrepareFailure>
PreparedFamily::PrepareDefinedMember(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions, ClassCreator creator,
    analysis::OpId definition, abc::ClassMethodKind kind,
    RouteInputIdentity identity, FamilyDestination destination, RecoveryMode recovery, const ClassPrivateInstallation* private_class) {
  try {

    auto context = Take<ClassTreeContext, ClassContextFailure>(ClassTreeContext::ResolveDefinedMember(
        file, header, index, lookup, roles, functions, creator, definition, kind, identity));
    FunctionContext owner{std::move(context), creator.ModuleDomain()};
    const auto modules = ModuleInputAt(creator, owner);
    return Prepare(file, header, index, lookup, roles, functions,
                   std::move(owner), destination, recovery,
                   modules ? &*modules : nullptr, creator, private_class);
  } catch (const FamilyPrepareFailure& failure) { return failure; }
    catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
    catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<PreparedFamily, FamilyPrepareFailure>
PreparedFamily::PrepareConstructor(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions, ClassCreator creator,
    analysis::OpId creation, RouteInputIdentity identity,
    FamilyDestination destination,
    RecoveryMode recovery, const ClassPrivateInstallation* private_class) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);

    auto context = Take<ClassTreeContext, ClassContextFailure>(ClassTreeContext::ResolveConstructor(
        file, header, index, lookup, roles, creator, creation, identity));
    FunctionContext owner{std::move(context), creator.ModuleDomain()};
    const auto modules = ModuleInputAt(creator, owner);
    return Prepare(file, header, index, lookup, roles, functions,
                   std::move(owner), destination, recovery,
                   modules ? &*modules : nullptr, creator, private_class);
  } catch (const FamilyPrepareFailure& failure) { return failure; }
    catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
    catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<FamilyPreparation, FamilyPrepareFailure> FamilyPreparation::Read(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, FunctionContext root,
    FamilyDestination destination,
    RecoveryMode recovery, const ParentModuleInput* root_modules,
    ClassCreator creator, const analysis::ClassMethodSites* class_sites,
    const CaptureStorage* creator_storage, ClassRootBinding root_binding,
    FamilyModuleInput record_modules, FamilyClassMode class_mode, const ClassPrivateInstallation* private_class) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    Require(class_mode != FamilyClassMode::kRetainDescendants || root_binding == ClassRootBinding::kRequirements,
        Error::kClassRequirements);
    CheckPlacement(root, destination);
    Require(!file.CheckReadConsistency(), Error::kFileChanged);
    // The active context is stored inline in FamilyPreparation. Its dynamic
    // allocations and work remain a separate charge.
    const auto* enclosure = destination.globals ? destination.globals->module_enclosure : nullptr;
    const auto read_input = FamilyReadInput(destination.globals, record_modules);
    const auto* modules = read_input.context;
    const auto module_owner = read_input.owner;
    if (modules) {
      Require(root.Position().value < index.methods.size(), Error::kModules);
      const auto record = index.methods[root.Position().value].owner_offset;
      const auto module = modules->ForOwner(file, record);
      const bool script = !module && !enclosure && module_owner.value == record.value &&
          GlobalScripts(root.Identity().contract) && modules->GlobalScriptOwner(file, record);
      const bool common_js = !enclosure && module_owner.value == record.value &&
          modules->CommonJsOwner(file, record);
      Require((module || script || common_js) &&
          (!enclosure || enclosure->Identity() == root.Identity()), Error::kModules);
      if (enclosure && record_modules.context)
        Require(record_modules.owner == module_owner &&
            record_modules.context->ForOwner(file, record) == module, Error::kModules);
    }
    auto read = ReadFunctionFamily(file, header, index, lookup, roles, sites, root.Position(), root.Identity(), modules, &root, module_owner, class_mode, root_modules, destination.first_owner,
        creator, class_sites, creator_storage, root_binding,
        read_input.destination, read_input.iterator_surface, read_input.lexical_bindings,
        read_input.sendable_slots ? &*read_input.sendable_slots : nullptr, private_class);
    auto input = Take<FileFamily, FamilyFileFailure>(std::move(read));
    auto prepared = Take<FamilyTreeInput, FamilyTreeFailure>(FamilyTreeInput::Prepare(
        file, header, index, std::move(input), root, modules, module_owner, &lookup, recovery,
        creator, creator_storage, destination.globals, class_mode, root_binding));
    FamilyPreparation result(std::move(root), std::move(prepared), recovery,
        0,
        0);
    result.requirements_only_ = root_binding == ClassRootBinding::kRequirements;
    return result;
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyPreparation::RebindRequirements(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, std::span<const FamilyCellDemand> demands) {
  return input_.RebindRequirements(file, header, index, lookup, demands);
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyPreparation::PlaceClassOwners(
    FunctionOwnerId first, DescendantClasses&& classes, std::optional<std::uint32_t> family) {
  auto placed = input_.PlaceClassOwners(first, std::move(classes));
  if (std::holds_alternative<FamilyCellCost>(placed)) class_self_family_ = family;
  return placed;
}
std::variant<FamilyCellCost, FamilyPrepareFailure>
FamilyPreparation::BindCreator(const corpus::AbcFile& file,
                               const abc::Header& header,
                               const abc::MetadataIndex& index,
                               const abc::MethodLookup& lookup,
                               ClassCreator creator,
                               const CaptureStorage* storage) {
  // This is the only transition out of requirements-only preparation. A real
  // creation and independently rechecked storage binding precede any AST.
  requirements_only_=true;
  auto bound = input_.BindCreator(file, header, index, lookup, root_, creator, storage);
  if (const auto* error=std::get_if<FamilyTreeFailure>(&bound)) return FamilyPrepareFailure{*error};
  requirements_only_=false;
  return std::get<FamilyCellCost>(bound);
}
std::variant<std::pair<FunctionContext, ConstructedFamily>, FamilyPrepareFailure>
FamilyPreparation::BuildFields(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    FamilyDestination destination, ClassCreator creator, const CaptureStorage* storage) && {
  try {
    Require(root_.InitializerSite() && !requirements_only_ &&
        input_.Input().first_owner == destination.first_owner, Error::kPlacement);
    CheckPlacement(root_, destination);
    const auto* globals = destination.globals;
    const auto read_input = FamilyReadInput(globals);
    std::optional<ExternalFamilyCapture> external;
    if (destination.captures)
      external.emplace(ExternalFamilyCapture{creator, *destination.captures, storage,
          destination.class_inner, destination.class_family, destination.class_name});
    auto built = Take<ConstructedFamily, FamilyTreeFailure>(std::move(input_).Build(
        file, header, index, root_, read_input.context,
        read_input.owner, &lookup, RecoveryMode::kCompleteOnly,
        external ? &*external : nullptr, globals));
    return std::pair{std::move(root_), std::move(built)};
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<PreparedFamily, FamilyPrepareFailure> PreparedFamily::Finish(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    FamilyPreparation preparation, FamilyDestination destination, ClassCreator creator,
    const CaptureStorage* creator_storage, bool retire_inputs) {
  try {
    Require(!preparation.requirements_only_, Error::kClassRequirements);
    auto& root = preparation.root_;
    const auto recovery = preparation.recovery_;
    const auto& input = preparation.input_.Input();
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    CheckPlacement(root, destination);
    Require(input.first_owner == destination.first_owner, Error::kPlacement);
    Require(!file.CheckReadConsistency(), Error::kFileChanged);
    const auto read_input = FamilyReadInput(destination.globals);
    if (destination.globals && destination.globals->module_enclosure)
      Require(destination.globals->module_enclosure->Identity() == root.Identity(), Error::kModules);
    std::optional<ExternalFamilyCapture> external;
    if (destination.captures) {
      Require(static_cast<bool>(creator), Error::kPlacement);
      external.emplace(ExternalFamilyCapture{
          creator, *destination.captures, creator_storage,
          destination.class_inner, destination.class_family, destination.class_name});
    }
    auto built=std::move(preparation.input_).Build(
        file, header, index, root, read_input.context, read_input.owner, &lookup, recovery,
        external ? &*external : nullptr, destination.globals, destination.class_name,
        retire_inputs);
    if(auto* failure=std::get_if<FamilyTreeFailure>(&built);
        failure && failure->omission_refusal && failure->method &&
        recovery==RecoveryMode::kAllowPartial && root.ClassContext() && !root.ClassContext()->Constructor() &&
        IsOmittablePhasedRefusal(*failure->omission_refusal)) {
      // The earlier omission is already safe independently of this body. Keep
      // it as the published alternative; never publish any failed retry tree.
      auto earlier=std::visit([](const auto& f){return FamilyFileFailure{PhasedFileFailure{f}};},*failure->omission_refusal);
      earlier.root=root.Target();earlier.method=failure->method;
      if(failure->member.value!=0) {
        Require(failure->member.value<input.members.size(),Error::kPlacement);
        const auto& occurrence=input.members[failure->member.value];
        Require(occurrence.incoming && occurrence.incoming->parent.value<input.members.size() &&
            occurrence.context && occurrence.context->CreationSite(),Error::kPlacement);
        earlier.parent=input.members[occurrence.incoming->parent.value].function.Method();
        earlier.creation_pc=occurrence.context->CreationSite()->pc;
      }
      std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();std::size_t bytes=0;
      auto retained=std::make_shared<FamilyTreeFailure>(std::move(*failure));
      earlier.later_body=std::move(retained);
      return FamilyPrepareFailure{std::move(earlier)};
    }
    auto family=Take<ConstructedFamily,FamilyTreeFailure>(std::move(built));
    for (const auto& member : family.members) {
      Require(member.tree.strictness == Strictness::kStrict, Error::kStrictness);
      // Creation/phase owners already checked the actual coroutine protocol.
      // Publication preserves those callable kinds; the original plain-only
      // allowlist must not reject a complete shared async/generator tree.
      // FamilyTrees already proves the actual derived initialization protocol
      // before building its tree/ABI. Guard presence is not that proof: a
      // same-owner constructor without guards must not face a second gate.
      Require(member.tree.callable == CallableKind::kFunction ||
          member.tree.callable == CallableKind::kAsyncFunction ||
          member.tree.callable == CallableKind::kGenerator ||
          member.tree.callable == CallableKind::kAsyncGenerator ||
          IsArrowCallable(member.tree.callable) ||
          // A non-root method-callable member without a class home is an
          // object-literal method (`{ m() {} }`) inside this body; class
          // methods are only roots of class-context families.
          (&member != &family.members[family.root.value] && IsMethodCallable(member.tree.callable) &&
           member.tree.home_object == HomeObjectBinding::kNone) ||
          (&member == &family.members[family.root.value] && root.ClassContext() &&
           (IsMethodCallable(member.tree.callable) || member.tree.callable == CallableKind::kBaseConstructor ||
            member.tree.callable == CallableKind::kDerivedConstructor)), Error::kCallable);
      const auto member_index = static_cast<std::size_t>(&member - family.members.data());
      const auto parent = family.parents[member_index];
      const bool lexical = parent && IsArrowCallable(member.tree.callable) &&
          (family.members[parent->function.value].tree.home_object == HomeObjectBinding::kClass ||
           family.members[parent->function.value].tree.home_object == HomeObjectBinding::kLexicalClass);
      Require(member.tree.home_object ==
          ((&member == &family.members[family.root.value] && root.ClassContext()) ?
              HomeObjectBinding::kClass : lexical ? HomeObjectBinding::kLexicalClass :
              HomeObjectBinding::kNone), Error::kCallable);
      if (const auto& frame = member.tree.conditional_binding_join) {
        // A proved frame selection can survive family preparation. Record
        // publication still checks the original throw ports and marker placement.
        Require(recovery == RecoveryMode::kAllowPartial ||
                    (member.tree.close_frame_selection && !frame->ordinary_frame_approximation),
                Error::kSources);
      }
      if (member.tree.recovery_issues.empty()) {
        Require(member.abi.has_value(), Error::kAbi);
        Require(member.sources.has_value(), Error::kSources);
      } else {
        Require(recovery == RecoveryMode::kAllowPartial && !member.abi && !member.sources,
            Error::kSources);
      }
    }
    const auto enclosure = Take<FamilyEnclosure, FamilyEnclosureFailure>(
        VerifyFamilyDestination(family, destination.globals,
            ModuleRole::kReader));
    // The destination checker has released its private indexes. The family
    // stays charged to its owner as it is moved into PreparedFamily.
    // The immutable family stores every field of the construction receipt.
    // Validate it against the original occurrence before publishing the owner.
    Require(input.members.size() == family.members.size(), Error::kReceipt);
    for (std::size_t i = 0; i < family.members.size(); ++i) {
      const auto& member = family.members[i];
      const auto& original = input.members[i].function;
      Require(original.Identity() == member.tree.identity && original.Method() == member.tree.method &&
          original.Record() == member.record, Error::kReceipt);
      Require(!ValidateRouteReceipt(ConstructionReceipt(member)), Error::kReceipt);
    }
    Require(!file.CheckReadConsistency(), Error::kFileChanged);
    // No external pointers or mutable input/SSA products survive this boundary.
    // The factory's actual passes, not FamilyWriteFacts counters, authorize it.
    return PreparedFamily(std::make_unique<const Storage>(Storage{std::move(root), std::move(family),
        0,
        0}));
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<PreparedFamily, FamilyPrepareFailure> PreparedFamily::Prepare(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, FunctionContext root,
    FamilyDestination destination,
    RecoveryMode recovery, const ParentModuleInput* root_modules,
    ClassCreator creator, const ClassPrivateInstallation* private_class) {
  try {
    auto input = Take<FamilyPreparation, FamilyPrepareFailure>(FamilyPreparation::Read(file, header, index,
        lookup, roles, sites, std::move(root), destination, recovery, root_modules, creator,
        nullptr, nullptr, ClassRootBinding::kBind, {}, FamilyClassMode::kReject, private_class));
    auto result = Take<PreparedFamily, FamilyPrepareFailure>(Finish(file, header, index, lookup,
        std::move(input), destination, creator));
    return result;
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<FamilyEnclosure, FamilyPrepareFailure> PreparedFamily::CheckDestination(
    FamilyDestination destination) const {
  if (destination.strictness != Strictness::kStrict)
    return FamilyPrepareFailure{Error::kStrictness};
  const auto expected = storage_->context.ClassContext() ? FunctionFragment::kClassMember : FunctionFragment::kFunctionExpression;
  if (destination.fragment != expected) return FamilyPrepareFailure{Error::kPlacement};
  if (storage_->context.ClassContext() &&
      storage_->context.ModuleDomain() == analysis::ModuleDomain::kSendable) {
    for (const auto& member : storage_->family.members) {
      const auto& scope = member.tree.class_scope;
      if (!scope || !scope->Sendable()) continue;
      const auto* cls = destination.sendable_class;
      if (!cls || !cls->sendable_needs_name || cls->identity != scope->Identity() ||
          *scope->Sendable() != SendableClassBinding{cls->creation.creator,
              cls->creation.original_pc.value_or(cls->creation.pc),
              cls->creation.creation.constructor, cls->creation.creation.literal})
        return FamilyPrepareFailure{Error::kPlacement};
    }
  }
  if (storage_->family.root_capture) {
    if (!destination.enclosure) return FamilyPrepareFailure{Error::kPlacement};
    const auto checked = VerifyClassCaptureDestination(*storage_->family.root_capture,
        storage_->family.members[storage_->family.root.value].tree, *destination.enclosure, storage_->context);
    if (const auto* error = std::get_if<CaptureTreeError>(&checked))
      return FamilyPrepareFailure{*error == CaptureTreeError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureTreeError::kWorkLimit ? Error::kWorkLimit : Error::kPlacement};
  }
  auto result = VerifyFamilyDestination(storage_->family, destination.globals);
  if (const auto* failure = std::get_if<FamilyEnclosureFailure>(&result))
    return FamilyPrepareFailure{*failure};
  auto enclosure = std::get<FamilyEnclosure>(std::move(result));
  return enclosure;
}
std::variant<PrintedFamilyDraft, FamilyPrepareFailure, TreePrintFailure> PreparedFamily::PrintDraft(
    FamilyDestination destination, std::ostream& output, std::size_t indent,
    const ClassNames* prepared, const ClassKeyWriter* key, ConcurrentReferenceProof* concurrent,
    const PrivateFieldPrintScope* private_fields) const {
  try {
    auto checked = CheckDestination(destination);
    if (const auto* failure = std::get_if<FamilyPrepareFailure>(&checked)) return *failure;
    const auto& enclosure = std::get<FamilyEnclosure>(checked);
    const auto* member = storage_->context.ClassContext();
    if (!member && indent) return TreePrintError::kUnsupportedContext;
    auto printed = member ? PrintClassFamilyDraft(storage_->family, *member, output, destination.globals, indent, prepared, key, concurrent, private_fields)
                          : PrintFamilyDraft(storage_->family, output, destination.globals);
    if (const auto* failure = std::get_if<TreePrintFailure>(&printed)) return *failure;
    auto result = std::get<PrintedFamilyDraft>(std::move(printed));
    return result;
  }catch(const TreePrintFailure& failure){return failure;}

}
}  // namespace abcd::source

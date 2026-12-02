#include "prepared_family.h"
#include "borrowed_print_trees.h"
#include "class_inner_scope.h"
#include "class_tree.h"
#include "abcd/analysis/detail/prepaid_shared.h"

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
std::size_t PreparedFamily::AllocatedBytes() const { return storage_->allocated_bytes + preparation_bytes_; }
std::uint64_t PreparedFamily::Work() const { return storage_->work + preparation_work_; }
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
class Budget {
 public:
  explicit Budget(analysis::SemanticBudget budget) : left_(budget) {}
  void Account(std::size_t bytes, std::uint64_t work) {
    Require(bytes <= left_.bytes, Error::kResourceLimit);
    Require(work <= left_.work, Error::kWorkLimit);
    left_.bytes -= bytes; left_.work -= work;
  }
  analysis::SemanticBudget Left() const { return left_; }
  void Credit(std::size_t released) { left_.bytes += released; }
 private:
  analysis::SemanticBudget left_;
};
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
    FamilyDestination destination, analysis::SemanticBudget allowance) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    Require(allowance.bytes >= sizeof(Storage), Error::kResourceLimit);
    auto resolution_budget = allowance; resolution_budget.bytes -= sizeof(Storage);
    auto context = Take<CreationTreeContext, CreationContextFailure>(CreationTreeContext::Resolve(
        file, header, index, lookup, roles, sites, site, identity, resolution_budget));
    return Prepare(file, header, index, lookup, roles, sites,
        FunctionContext{std::move(context)}, destination, allowance);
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
    RouteInputIdentity identity, FamilyDestination destination,
    analysis::SemanticBudget allowance, RecoveryMode recovery,
    const ParentModuleInput* modules, ClassCreator creator, const ClassPrivateInstallation* private_class) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    Require(allowance.bytes >= sizeof(Storage), Error::kResourceLimit);
    auto resolution_budget = allowance; resolution_budget.bytes -= sizeof(Storage);
    auto context = Take<ClassTreeContext, ClassContextFailure>(ClassTreeContext::Resolve(
        file, header, index, lookup, roles, classes, site, identity, resolution_budget,
        FamilyReadInput(destination.globals).destination));
    return Prepare(file, header, index, lookup, roles, functions,
        FunctionContext{std::move(context), creator.ModuleDomain()}, destination, allowance, recovery, modules, creator, private_class);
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
    RouteInputIdentity identity, FamilyDestination destination,
    analysis::SemanticBudget allowance, RecoveryMode recovery, const ClassPrivateInstallation* private_class) {
  try {
    Require(allowance.bytes >= sizeof(Storage), Error::kResourceLimit);
    auto resolution = allowance; resolution.bytes -= sizeof(Storage);
    auto context = Take<ClassTreeContext, ClassContextFailure>(ClassTreeContext::ResolveDefinedMember(
        file, header, index, lookup, roles, functions, creator, definition, kind, identity, resolution));
    FunctionContext owner{std::move(context), creator.ModuleDomain()};
    const auto modules = ModuleInputAt(creator, owner);
    return Prepare(file, header, index, lookup, roles, functions,
                   std::move(owner), destination, allowance, recovery,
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
    FamilyDestination destination, analysis::SemanticBudget allowance,
    RecoveryMode recovery, const ClassPrivateInstallation* private_class) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    Require(allowance.bytes >= sizeof(Storage), Error::kResourceLimit);
    auto resolution = allowance; resolution.bytes -= sizeof(Storage);
    auto context = Take<ClassTreeContext, ClassContextFailure>(ClassTreeContext::ResolveConstructor(
        file, header, index, lookup, roles, creator, creation, identity, resolution));
    FunctionContext owner{std::move(context), creator.ModuleDomain()};
    const auto modules = ModuleInputAt(creator, owner);
    return Prepare(file, header, index, lookup, roles, functions,
                   std::move(owner), destination, allowance, recovery,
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
    FamilyDestination destination, analysis::SemanticBudget allowance,
    RecoveryMode recovery, const ParentModuleInput* root_modules,
    ClassCreator creator, const analysis::ClassMethodSites* class_sites,
    const CaptureStorage* creator_storage, ClassRootBinding root_binding,
    FamilyModuleInput record_modules, FamilyClassMode class_mode, const ClassPrivateInstallation* private_class) {
  try {
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    Require(class_mode != FamilyClassMode::kRetainDescendants || root_binding == ClassRootBinding::kRequirements,
        Error::kClassRequirements);
    CheckPlacement(root, destination);
    Require(!file.CheckUnchanged(), Error::kFileChanged);
    Budget budget(allowance);
    budget.Account(sizeof(FamilyPreparation), 0);
    // The active context is stored inline in FamilyPreparation. Its dynamic
    // allocations and work remain a separate charge.
    const auto embedded = root.ClassContext() ? sizeof(ClassTreeContext) :
        root.EntryContext() ? sizeof(EntryTreeContext) : sizeof(CreationTreeContext);
    budget.Account(root.AllocatedBytes() - embedded, root.Work());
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
      Require((module || script) && (!enclosure || enclosure->Identity() == root.Identity()), Error::kModules);
      if (enclosure && record_modules.context)
        Require(record_modules.owner == module_owner &&
            record_modules.context->ForOwner(file, record) == module, Error::kModules);
    }
    auto read = ReadFunctionFamily(file, header, index, lookup, roles, sites, root.Position(), root.Identity(),
        budget.Left(), modules, &root, module_owner, class_mode, root_modules, destination.first_owner,
        creator, class_sites, creator_storage, root_binding,
        read_input.destination, read_input.iterator_surface, read_input.lexical_bindings,
        read_input.sendable_slots ? &*read_input.sendable_slots : nullptr, private_class);
    if (auto* failed = std::get_if<FamilyFileFailure>(&read)) {
      if (auto* phase = std::get_if<PhasedFileFailure>(&failed->cause)) {
        if (auto* input = std::get_if<PhasedInputFailure>(phase)) {
          input->allocated_bytes += allowance.bytes - budget.Left().bytes;
          input->work += allowance.work - budget.Left().work;
        }
        if (auto* frame = std::get_if<PhasedFlowFailure>(phase); frame && IsOmittablePhasedFrame(*frame)) {
          frame->allocated_bytes += allowance.bytes - budget.Left().bytes;
          frame->work += allowance.work - budget.Left().work;
        }
      }
    }
    if (auto* failed = std::get_if<FamilyFileFailure>(&read))
      if (auto* phase = std::get_if<PhasedFileFailure>(&failed->cause))
        if (auto* control = std::get_if<PhasedControlFailure>(phase); control && control->input_gap) {
          control->input_gap->allocated_bytes += allowance.bytes - budget.Left().bytes;
          control->input_gap->work += allowance.work - budget.Left().work;
        }
    if (auto* failed = std::get_if<FamilyFileFailure>(&read)) {
      if (auto* normal = std::get_if<FunctionFileFailure>(&failed->cause))
        if (auto* input = std::get_if<FunctionInputFailure>(normal))
          if (auto* proof = std::get_if<analysis::SemanticProofFailure>(&input->cause)) {
            proof->allocated_bytes += allowance.bytes - budget.Left().bytes;
            proof->work_units += allowance.work - budget.Left().work;
          }
    }
    auto input = Take<FileFamily, FamilyFileFailure>(std::move(read));
    budget.Account(input.allocated_bytes, input.work);
    auto prepared = Take<FamilyTreeInput, FamilyTreeFailure>(FamilyTreeInput::Prepare(
        file, header, index, std::move(input), root, budget.Left(), modules, module_owner, &lookup, recovery,
        creator, creator_storage, destination.globals, class_mode, root_binding));
    budget.Account(prepared.AllocatedBytes(), prepared.Work());
    FamilyPreparation result(std::move(root), std::move(prepared), recovery,
        allowance.bytes - budget.Left().bytes, allowance.work - budget.Left().work);
    result.requirements_only_ = root_binding == ClassRootBinding::kRequirements;
    return result;
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyPreparation::RebindRequirements(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, std::span<const FamilyCellDemand> demands, analysis::SemanticBudget budget) {
  return input_.RebindRequirements(file, header, index, lookup, demands, budget);
}
std::variant<FamilyCellCost, FamilyTreeFailure> FamilyPreparation::PlaceClassOwners(
    FunctionOwnerId first, DescendantClasses&& classes, std::optional<std::uint32_t> family,
    analysis::SemanticBudget budget) {
  auto placed = input_.PlaceClassOwners(first, std::move(classes), budget);
  if (std::holds_alternative<FamilyCellCost>(placed)) class_self_family_ = family;
  return placed;
}
std::variant<FamilyCellCost, FamilyPrepareFailure>
FamilyPreparation::BindCreator(const corpus::AbcFile& file,
                               const abc::Header& header,
                               const abc::MetadataIndex& index,
                               const abc::MethodLookup& lookup,
                               ClassCreator creator,
                               const CaptureStorage* storage,
                               analysis::SemanticBudget budget) {
  // This is the only transition out of requirements-only preparation. A real
  // creation and independently rechecked storage binding precede any AST.
  requirements_only_=true;
  auto bound = input_.BindCreator(file, header, index, lookup, root_, creator, storage, budget);
  if (const auto* error=std::get_if<FamilyTreeFailure>(&bound)) return FamilyPrepareFailure{*error};
  requirements_only_=false;
  return std::get<FamilyCellCost>(bound);
}
std::variant<std::pair<FunctionContext, ConstructedFamily>, FamilyPrepareFailure>
FamilyPreparation::BuildFields(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    FamilyDestination destination, ClassCreator creator, const CaptureStorage* storage,
    analysis::SemanticBudget budget) && {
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
        file, header, index, root_, budget, read_input.context,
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
    FamilyPreparation preparation, FamilyDestination destination,
    analysis::SemanticBudget allowance, ClassCreator creator,
    const CaptureStorage* creator_storage, std::size_t prepaid_input_bytes) {
  try {
    Require(!preparation.requirements_only_, Error::kClassRequirements);
    auto& root = preparation.root_;
    const auto recovery = preparation.recovery_;
    const auto& input = preparation.input_.Input();
    Require(destination.strictness == Strictness::kStrict, Error::kStrictness);
    CheckPlacement(root, destination);
    Require(input.first_owner == destination.first_owner, Error::kPlacement);
    Require(!file.CheckUnchanged(), Error::kFileChanged);
    Budget budget(allowance); budget.Account(sizeof(Storage), 0);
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
    Require(prepaid_input_bytes <= input.released_bytes &&
        prepaid_input_bytes <= std::numeric_limits<std::size_t>::max() - allowance.bytes,
        Error::kResourceLimit);
    FamilyInputRetirement retirement{prepaid_input_bytes};
    auto built=std::move(preparation.input_).Build(
        file, header, index, root, budget.Left(), read_input.context, read_input.owner, &lookup, recovery,
        external ? &*external : nullptr, destination.globals, destination.class_name,
        prepaid_input_bytes ? &retirement : nullptr);
    allowance.bytes += retirement.released_bytes;
    budget.Credit(retirement.released_bytes);
    if(auto* failure=std::get_if<FamilyTreeFailure>(&built);
        failure && failure->omission_refusal && failure->method &&
        recovery==RecoveryMode::kAllowPartial && root.ClassContext() && !root.ClassContext()->Constructor() &&
        IsOmittablePhasedRefusal(*failure->omission_refusal)) {
      // The earlier omission is already safe independently of this body. Keep
      // it as the published alternative; never publish any failed retry tree.
      budget.Account(failure->allocated_bytes,failure->work);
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
      analysis::detail::IdfScratch memory{budget.Left().bytes};std::size_t bytes=0;
      budget.Account(0,1);
      auto retained=std::allocate_shared<FamilyTreeFailure>(
          analysis::detail::PrepaidSharedAllocator<FamilyTreeFailure>{memory,bytes},std::move(*failure));
      budget.Account(bytes,0);
      retained->preparation_cost={preparation.AllocatedBytes(),preparation.Work()};
      retained->allocated_bytes=allowance.bytes-budget.Left().bytes;
      retained->work=allowance.work-budget.Left().work;
      earlier.later_body=std::move(retained);
      return FamilyPrepareFailure{std::move(earlier)};
    }
    auto family=Take<ConstructedFamily,FamilyTreeFailure>(std::move(built));
    budget.Account(family.allocated_bytes, family.work);
    for (const auto& member : family.members) {
      budget.Account(0, 1);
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
      if (member.tree.conditional_binding_join)
        Require(recovery == RecoveryMode::kAllowPartial, Error::kSources);
      if (member.tree.recovery_issues.empty()) {
        Require(member.abi.has_value(), Error::kAbi);
        Require(member.sources.has_value(), Error::kSources);
      } else {
        Require(recovery == RecoveryMode::kAllowPartial && !member.abi && !member.sources,
            Error::kSources);
      }
    }
    const auto enclosure = Take<FamilyEnclosure, FamilyEnclosureFailure>(
        VerifyFamilyDestination(family, destination.globals, budget.Left(),
            ModuleRole::kReader, AdmittedFamilyTrees{family.allocated_bytes}));
    // The destination checker has released its private indexes. The family
    // stays charged to its owner as it is moved into PreparedFamily.
    budget.Account(0, enclosure.work);
    // The immutable family stores every field of the construction receipt.
    // Validate it against the original occurrence before publishing the owner.
    Require(input.members.size() == family.members.size(), Error::kReceipt);
    for (std::size_t i = 0; i < family.members.size(); ++i) {
      budget.Account(0, 1);
      const auto& member = family.members[i];
      const auto& original = input.members[i].function;
      Require(original.Identity() == member.tree.identity && original.Method() == member.tree.method &&
          original.Record() == member.record, Error::kReceipt);
      Require(!ValidateRouteReceipt(ConstructionReceipt(member)), Error::kReceipt);
    }
    Require(!file.CheckUnchanged(), Error::kFileChanged);
    // No external pointers or mutable input/SSA products survive this boundary.
    // The factory's actual passes, not FamilyWriteFacts counters, authorize it.
    return PreparedFamily(std::make_unique<const Storage>(Storage{std::move(root), std::move(family),
        allowance.bytes - budget.Left().bytes, allowance.work - budget.Left().work}));
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<PreparedFamily, FamilyPrepareFailure> PreparedFamily::Prepare(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, FunctionContext root,
    FamilyDestination destination, analysis::SemanticBudget allowance,
    RecoveryMode recovery, const ParentModuleInput* root_modules,
    ClassCreator creator, const ClassPrivateInstallation* private_class) {
  try {
    auto input = Take<FamilyPreparation, FamilyPrepareFailure>(FamilyPreparation::Read(file, header, index,
        lookup, roles, sites, std::move(root), destination, allowance, recovery, root_modules, creator,
        nullptr, nullptr, ClassRootBinding::kBind, {}, FamilyClassMode::kReject, private_class));
    const auto bytes = input.AllocatedBytes(); const auto work = input.Work();
    Budget budget(allowance); budget.Account(bytes, work);
    auto result = Take<PreparedFamily, FamilyPrepareFailure>(Finish(file, header, index, lookup,
        std::move(input), destination, budget.Left(), creator));
    // Immediate callers own both phases; split callers account them separately.
    result.preparation_bytes_ = bytes; result.preparation_work_ = work;
    return result;
  } catch (const FamilyPrepareFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FamilyPrepareFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FamilyPrepareFailure{Error::kResourceLimit}; }
}
std::variant<FamilyEnclosure, FamilyPrepareFailure> PreparedFamily::CheckDestination(
    FamilyDestination destination, analysis::SemanticBudget budget) const {
  if (destination.strictness != Strictness::kStrict)
    return FamilyPrepareFailure{Error::kStrictness};
  const auto expected = storage_->context.ClassContext() ? FunctionFragment::kClassMember : FunctionFragment::kFunctionExpression;
  if (destination.fragment != expected) return FamilyPrepareFailure{Error::kPlacement};
  std::uint64_t class_work = 0;
  if (storage_->context.ClassContext() &&
      storage_->context.ModuleDomain() == analysis::ModuleDomain::kSendable) {
    for (const auto& member : storage_->family.members) {
      if (class_work == budget.work) return FamilyPrepareFailure{Error::kWorkLimit};
      ++class_work;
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
  budget.work -= class_work;
  std::uint64_t capture_work = 0;
  if (storage_->family.root_capture) {
    if (!destination.enclosure) return FamilyPrepareFailure{Error::kPlacement};
    const auto checked = VerifyClassCaptureDestination(*storage_->family.root_capture,
        storage_->family.members[storage_->family.root.value].tree, *destination.enclosure, storage_->context, budget);
    if (const auto* error = std::get_if<CaptureTreeError>(&checked))
      return FamilyPrepareFailure{*error == CaptureTreeError::kResourceLimit ? Error::kResourceLimit :
          *error == CaptureTreeError::kWorkLimit ? Error::kWorkLimit : Error::kPlacement};
    capture_work = std::get<std::uint64_t>(checked); budget.work -= capture_work;
  }
  auto result = VerifyFamilyDestination(storage_->family, destination.globals, budget);
  if (const auto* failure = std::get_if<FamilyEnclosureFailure>(&result))
    return FamilyPrepareFailure{*failure};
  auto enclosure = std::get<FamilyEnclosure>(std::move(result));
  enclosure.work += capture_work + class_work;
  return enclosure;
}
std::variant<PrintedFamilyDraft, FamilyPrepareFailure, TreePrintFailure> PreparedFamily::PrintDraft(
    FamilyDestination destination, std::ostream& output,
    EmitBudget output_budget, analysis::SemanticBudget scratch, std::size_t indent,
    const ClassNames* prepared, const ClassKeyWriter* key, ConcurrentReferenceProof* concurrent,
    const PrivateFieldPrintScope* private_fields) const {
  try {
    auto checked = CheckDestination(destination, scratch);
    if (const auto* failure = std::get_if<FamilyPrepareFailure>(&checked)) return *failure;
    const auto& enclosure = std::get<FamilyEnclosure>(checked);
    // Checker storage is dead. Its unborrowed input is still alive: hold that
    // charge and issue exact-identity borrowing evidence for the nested printer.
    PrintMemory inputs(enclosure.input_bytes);auto input_charge=inputs.Reserve(enclosure.input_bytes);
    if(enclosure.input_bytes>scratch.bytes)return TreePrintError::kResourceLimit;
    scratch.bytes-=enclosure.input_bytes;scratch.work-=enclosure.work;
    PrintMemory index(scratch.bytes);
    std::optional<BorrowedPrintTrees> borrowed;
    if (enclosure.input_bytes) {
      borrowed.emplace(nullptr, &storage_->family, input_charge, index, scratch);
      scratch.bytes = index.Remaining();
      scratch.work -= borrowed->Work();
    }
    const auto* member = storage_->context.ClassContext();
    if (!member && indent) return TreePrintError::kUnsupportedContext;
    auto printed = member ? PrintClassFamilyDraft(storage_->family, *member, output, output_budget,
                              scratch, destination.globals, indent, prepared, key, concurrent, private_fields)
                          : PrintFamilyDraft(storage_->family, output, output_budget, scratch, destination.globals);
    if (const auto* failure = std::get_if<TreePrintFailure>(&printed)) return *failure;
    auto result = std::get<PrintedFamilyDraft>(std::move(printed));
    result.allocated_bytes=std::max(enclosure.allocated_bytes,enclosure.input_bytes+index.Live()+result.allocated_bytes);
    result.work += enclosure.work + (borrowed ? borrowed->Work() : 0);
    return result;
  }catch(const TreePrintFailure& failure){return failure;}

}
}  // namespace abcd::source

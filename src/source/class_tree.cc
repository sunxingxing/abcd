#include "effect_order.h"
#include "class_tree.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/source/global_reference.h"
#include "abcd/source/module_enclosure.h"
#include "abcd/analysis/detail/prepaid_shared.h"
#include "class_self_deferred.h"
#include "class_inner_scope.h"
#include "runtime_name.h"
#include "sendable_class.h"
#include "sendable_types.h"
namespace abcd::source {
std::variant<ClassParentScope, ClassTreeError> CheckClassParentScope(
    const ClassTree& tree, std::uint64_t work) {
  const auto initial = work;
  const auto step = [&](std::uint64_t count = 1) {
    if (count > work) throw ClassTreeError::kWorkLimit;
    work -= count;
  };
  try {
    step(); step(tree.member_sites.size()); step(tree.members.size()); step(tree.definitions.size());
    if (tree.initializer_site || !tree.definitions.empty() || !tree.BodiesPrepared())
      return ClassParentScope{false, initial - work};
    if (tree.instance_fields &&
        (tree.instance_fields->Family() || !tree.instance_fields->Tree().captures.empty() ||
         !tree.instance_fields->Tree().modules.empty()))
      return ClassParentScope{false, initial - work};
    const auto independent = [&](const PreparedFamily& prepared) {
      step(); const auto& family = prepared.Family();
      if ((family.root_capture && !family.root_capture->targets.empty()) ||
          !family.members[family.root.value].tree.captures.empty()) return false;
      for (const auto& member : family.members) {
        step(); if (!member.tree.modules.empty()) return false;
      }
      return true;
    };
    if (!independent(*tree.constructor)) return ClassParentScope{false, initial - work};
    for (const auto& member : tree.members)
      if (!independent(*member)) return ClassParentScope{false, initial - work};
    return ClassParentScope{true, initial - work};
  } catch (ClassTreeError error) { return error; }
}

namespace {
using Error = ClassTreeError;
struct FamilyTimeoutSite {
  MethodTimeout timeout;
  abc::EntityOffset root;
  std::optional<abc::EntityOffset> parent;
  std::optional<abc::CodeOffset> creation_pc;
};

std::optional<FamilyTimeoutSite> FamilyTimeout(const FamilyPrepareFailure& failure) {
  if (const auto* file = std::get_if<FamilyFileFailure>(&failure.cause)) {
    const auto* timeout = std::get_if<MethodTimeout>(&file->cause);
    if (timeout && file->root && file->method == timeout->method &&
        file->parent.has_value() == file->creation_pc.has_value() &&
        (*file->root != timeout->method) == file->parent.has_value())
      return FamilyTimeoutSite{*timeout, *file->root, file->parent, file->creation_pc};
  }
  if (const auto* tree = std::get_if<FamilyTreeFailure>(&failure.cause)) {
    const auto* timeout = std::get_if<MethodTimeout>(&tree->cause);
    if (!timeout || !tree->family_root || tree->method != timeout->method) return {};
    if (tree->member == FileFamily::kRoot && tree->family_root == timeout->method)
      return FamilyTimeoutSite{*timeout, *tree->family_root, {}, {}};
    if (tree->member != FileFamily::kRoot && tree->family_root != timeout->method && tree->timeout_creation)
      return FamilyTimeoutSite{*timeout, *tree->family_root, tree->timeout_creation->parent, tree->timeout_creation->pc};
  }
  return {};
}
struct ClassInputOmission {
  std::variant<const analysis::SemanticProofFailure*, const analysis::ExceptionInputFailure*,
      const PhasedControlFailure*, const PhasedFlowFailure*, const analysis::SemanticFailure*> evidence;
  std::size_t bytes;
  std::uint64_t work;
  std::optional<abc::CodeOffset> working_pc;
  std::optional<abc::CodeOffset> original_pc;

  auto Failure() const -> decltype(ClassMemberOmission::failure) {
    return std::visit([&](const auto* proof) -> decltype(ClassMemberOmission::failure) {
      if constexpr (std::is_same_v<std::decay_t<decltype(*proof)>, analysis::SemanticFailure>) {
        auto located = *proof;
        located.pc = original_pc.value_or(located.pc);
        return located;
      } else return *proof;
    }, evidence);
  }
};

std::optional<ClassInputOmission> FindClassInputOmission(const FamilyFileFailure& family) {
  if (!family.root || !family.method ||
      family.parent.has_value() != family.creation_pc.has_value()) return {};
  if (const auto* phase = std::get_if<PhasedFileFailure>(&family.cause)) {
    if (const auto* flow = std::get_if<PhasedFlowFailure>(phase)) {
      if (const auto* generator = flow->UnnormalizedGeneratorEntry(); generator && flow->working_pc &&
          flow->pc && flow->method == *family.method)
        return ClassInputOmission{generator, flow->allocated_bytes, flow->work, flow->working_pc, flow->pc};
      if (IsOmittablePhasedFrame(*flow))
        return ClassInputOmission{flow, flow->allocated_bytes, flow->work, flow->working_pc};
    }
    if (const auto* control = std::get_if<PhasedControlFailure>(phase);
        control && IsOmittablePhasedControl(*control)) {
      const auto* input = control->input_gap ? &*control->input_gap : nullptr;
      if (!control->allocated_bytes && input)
        return ClassInputOmission{control, input->allocated_bytes, input->work, control->working_pc};
      return ClassInputOmission{control, control->allocated_bytes, control->work, control->working_pc};
    }
    if (const auto* input = std::get_if<PhasedInputFailure>(phase); input &&
        input->cause.kind == analysis::ExceptionInputError::kInternalValue && input->cause.node && input->cause.value)
      return ClassInputOmission{&input->cause, input->allocated_bytes, input->work, input->working_site};
  }
  const auto* normal = std::get_if<FunctionFileFailure>(&family.cause);
  const auto* input = normal ? std::get_if<FunctionInputFailure>(normal) : nullptr;
  if (!input) return {};
  if (const auto* proof = std::get_if<analysis::SemanticProofFailure>(&input->cause);
      proof && proof->kind == analysis::SemanticProofError::kInternalValue)
    return ClassInputOmission{proof, proof->allocated_bytes, proof->work_units, input->working_pc};
  if (const auto* generator = std::get_if<analysis::SemanticFailure>(&input->cause);
      generator && generator->kind == analysis::SemanticError::kUnnormalizedGeneratorEntry && input->working_pc)
    return ClassInputOmission{generator, generator->allocated_bytes, generator->work_units, input->working_pc};
  return {};
}
SendableFailure LocateSendable(SendableFailure failure, ClassCreator creator,
                               analysis::OpId operation) {
  failure.record = creator.Record();
  failure.method = creator.Method();
  const auto& graph = creator.Graph();
  if(operation.value<graph.ops.size() && graph.ops[operation.value].origin.value<graph.origins.size()) {
    const auto site=graph.origins[graph.ops[operation.value].origin.value].site;
    if (site.value < creator.Instructions().size()) {
      const auto& instruction = creator.Instructions()[site.value];
      failure.pc=instruction.origin.value_or(instruction.pc);failure.working_pc=instruction.pc;
    }
  }
  return failure;
}
template<class T, class... U> T Take(std::variant<U...> value) {
  if (auto* result = std::get_if<T>(&value)) return std::move(*result);
  std::visit([](const auto& error) {
    if constexpr (!std::is_same_v<T, std::decay_t<decltype(error)>>) throw ClassTreeFailure{error};
  }, value);
  throw ClassTreeFailure{Error::kCreation};
}
}
bool ClassTree::BodiesPrepared() const {
  if (!omissions.empty()) return false;
  for (const auto& definition : definitions)
    for (const auto& omitted : definition.omissions) if (omitted) return false;
  return DraftPrepared();
}
bool ClassTree::DraftPrepared() const {
  if (!constructor || members.size() != member_sites.size() ||
      initializer.has_value() != initializer_site.has_value()) return false;
  std::size_t gap = 0;
  for (std::size_t i = 0; i < members.size(); ++i) {
    if (members[i]) continue;
    if (gap >= omissions.size()) return false;
    const auto& omitted = omissions[gap++];
    const auto& context = omitted.context;
    if (context.Constructor() || context.DefinedMember() ||
        context.Identity() != identity || context.Occurrence() != member_sites[i] ||
        context.Site().property != i || context.Site().creator != creation.creator ||
        context.Site().pc != creation.original_pc.value_or(creation.pc) ||
        !omitted.InputGap()) return false;
  }
  if (gap != omissions.size()) return false;
  for (const auto& definition : definitions) {
    const auto methods = definition.site.Methods();
    if (definition.site.creation != operation) return false;
    for (std::size_t i = 0; i < methods.size(); ++i) {
      const auto& omitted = definition.omissions[i];
      if (definition.bodies[i] && omitted) return false;
      if ((definition.bodies[i].has_value() || omitted.has_value()) != methods[i].operation.has_value()) return false;
      if (!omitted) continue;
      const auto& context = omitted->context;
      const auto* site = context.DefinedMember();
      if (!site || context.Identity() != identity || site->function.creator != creation.creator ||
          !site->AtOperation(definition.site.definition) || site->kind != methods[i].kind ||
          site->placement != (definition.site.prototype ? abc::ClassPlacement::kPrototype : abc::ClassPlacement::kStatic) ||
          !omitted->InputGap()) return false;
    }
  }
  return true;
}
std::variant<ClassTree, ClassTreeFailure> BuildClassLayout(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::ClassMethodSites& classes, ClassCreator creator,
    analysis::OpId operation, RouteInputIdentity identity,
    analysis::SemanticBudget budget, const ClassInitializerCall* initializer,
    std::span<const ClassDefinitionSite> definitions,
    const ClassProjection* shared_projection) {
  const auto initial = budget;
  try {
    const auto admit = [&](std::size_t count, std::size_t width) {
      if (count > budget.bytes / width) throw ClassTreeFailure{Error::kResourceLimit};
      budget.bytes -= count * width;
    };
    const auto step = [&](std::uint64_t count) {
      if (count > budget.work) throw ClassTreeFailure{Error::kWorkLimit};
      budget.work -= count;
    };
    admit(1, sizeof(ClassTree));
    const auto context = Take<ClassTreeContext>(ClassTreeContext::ResolveConstructor(
        file, header, index, lookup, roles, creator, operation, identity, budget));
    admit(context.AllocatedBytes(), 1); step(context.Work());
    if (!context.Constructor()) return ClassTreeFailure{Error::kCreation};
    const auto site = *context.Constructor();
    const auto resolved = Take<abc::PoolReference>(abc::ResolvePoolReference(file, header, index,
        site.creator, site.creation.literal, abc::PoolEntityKind::kLiteralArray));
    std::optional<abc::ClassBuffer> ordinary;
    std::shared_ptr<const analysis::IndexedSendableLiteral> sendable;
    if(site.creation.kind==abc::ClassKind::kSendable) {
      sendable=classes.SendableLiteral(resolved.offset);
      if (index.methods[context.Position().value].owner_offset !=
          creator.Record()) {
        SendableFailure e;
        e.kind = SendableError::kOwner;
        e.record = creator.Record();
        e.method = site.creator;
        e.pc = site.pc;
        throw ClassTreeFailure{e};
      }
      if(!sendable) {SendableFailure e;e.kind=SendableError::kClassLiteral;e.method=site.creator;e.pc=site.pc;throw ClassTreeFailure{e};}
    } else {
      const auto literal=Take<abc::LiteralArray>(abc::ReadLiteralArray(file,header,resolved.offset,{budget.bytes}));
      admit(literal.entries.capacity(),sizeof(abc::LiteralEntry));step(literal.entries.size());
      ordinary=Take<abc::ClassBuffer>(abc::DecodeClassLiteral(literal,site.creation.kind,{budget.bytes}));
      admit(ordinary->properties.capacity(),sizeof(abc::ClassProperty));
    }
    const auto& buffer=sendable?sendable->members:*ordinary;
    const auto name = RuntimeName(index.methods[context.Position().value]);
    if (!name) return ClassTreeFailure{Error::kName};
    ClassTree tree;
    if (creator.Phase()) {
      tree.phase_point = creator.Point(operation);
      if (!tree.phase_point) return ClassTreeFailure{Error::kCreation};
    }
    tree.identity = identity; tree.creation = site; tree.operation = operation; tree.callable = context.Callable();tree.sendable=std::move(sendable);
    admit(name->size() + 1, sizeof(char16_t)); step(name->size());
    tree.name.assign(name->begin(), name->end());
    admit(tree.name.capacity() - tree.name.size(), sizeof(char16_t));
    admit(buffer.properties.size(), sizeof(analysis::ClassSiteId));
    tree.member_sites.reserve(buffer.properties.size());
    admit(tree.member_sites.capacity() - buffer.properties.size(), sizeof(analysis::ClassSiteId));
    for (std::size_t i = 0; i < buffer.properties.size(); ++i) {
      step(1); const auto& property = buffer.properties[i];
      const auto* method = std::get_if<abc::ClassMethod>(&property.value);
      if (!method || i > UINT32_MAX) return ClassTreeFailure{Error::kMember};
      // Exact creation lookup, never scan every use of a shared method per key.
      step(std::bit_width(classes.AllocatedBytes() / sizeof(analysis::ClassMethodSite)) + 1);
      const auto occurrence = classes.FindOccurrence(
          method->target, site.creator, site.original_pc.value_or(site.pc),
          static_cast<std::uint32_t>(i));
      if (!occurrence) return ClassTreeFailure{Error::kMember};
      const auto* actual = classes.At(*occurrence);
      if (!actual || actual->literal != resolved.offset || actual->kind != method->kind ||
          actual->length != method->length || actual->placement != property.placement)
        return ClassTreeFailure{Error::kMember};
      tree.member_sites.push_back(*occurrence);
    }
    // Layout retains actual wire order. Projection/movement is a separate
    // parent-tree obligation; a metadata inventory grants no executable body.
    const auto* self = creator.Self(operation);
    if (initializer && !definitions.empty() &&
        (!self || self->initialization.Evidence().call != *initializer)) {
      // A normal private installation corridor can compose with a static
      // initializer without a self cell. Recompute its original effects and
      // every pre-initialization observation; layout alone grants no movement.
      std::optional<ClassProjection> local_projection;
      if (!shared_projection) {
        local_projection.emplace(Take<ClassProjection>(
            ProjectClassMembers(creator.Graph(), std::span{initializer, 1},
                                budget, definitions, creator.SelfOrder(), {}, creator.SendableEnvironments())));
        admit(local_projection->allocated_bytes, 1); step(local_projection->work);
        shared_projection = &*local_projection;
      }
      const auto& projection = *shared_projection;
      if (initializer->method.value >= projection.owners.size() ||
          initializer->call.value >= projection.owners.size() ||
          projection.owners[initializer->method.value] != operation ||
          projection.owners[initializer->call.value] != operation)
        return ClassTreeFailure{Error::kCreation};
      tree.installation_order.emplace(ClassInstallationOrder{*initializer});
      auto& installs = tree.installation_order->definitions;
      admit(definitions.size(), sizeof(analysis::OpId));
      installs.reserve(definitions.size());
      admit(installs.capacity() - definitions.size(), sizeof(analysis::OpId));
      for (const auto& definition : definitions) {
        step(1);
        if (definition.definition.value >= projection.owners.size() ||
            projection.owners[definition.definition.value] != operation)
          return ClassTreeFailure{Error::kCreation};
        installs.push_back(definition.definition);
      }
    }
    admit(definitions.size(), sizeof(ClassDefinitionTree));
    tree.definitions.reserve(definitions.size());
    admit(tree.definitions.capacity() - definitions.size(), sizeof(ClassDefinitionTree));
    for (const auto& definition : definitions) {
      step(1);
      if (definition.creation != operation)
        return ClassTreeFailure{Error::kCreation};
      tree.definitions.push_back({definition});
    }
    std::sort(tree.definitions.begin(), tree.definitions.end(), [&](const auto& a, const auto& b) {
      step(1); return a.site.order < b.site.order;
    });
    if (tree.installation_order) {
      for (std::size_t i = 0; i < tree.definitions.size(); ++i) {
        step(1);
        tree.installation_order->definitions[i] = tree.definitions[i].site.definition;
      }
    }
    for (std::size_t i = 1; i < tree.definitions.size(); ++i) {
      step(1); if (tree.definitions[i - 1].site.order == tree.definitions[i].site.order)
        return ClassTreeFailure{Error::kCreation};
    }
    if (initializer) {
      if (initializer->creation != operation) return ClassTreeFailure{Error::kCreation};
      if (self && self->initialization.Evidence().call == *initializer) {
        auto checked =
            VerifyDeferredClassSelf(file, header, index, lookup, roles, classes,
                                    creator, *self, budget);
        if (const auto* error =
                std::get_if<ClassSelfInitializationFailure>(&checked)) {
          if (error->kind == ClassSelfInitializationError::kResourceLimit)
            throw ClassTreeFailure{Error::kResourceLimit};
          if (error->kind == ClassSelfInitializationError::kWorkLimit)
            throw ClassTreeFailure{Error::kWorkLimit};
          throw ClassTreeFailure{Error::kCreation};
        }
        const auto cost = std::get<ClassSelfInitializationCost>(checked);
        admit(cost.bytes, 1);
        step(cost.work);
      }
      tree.initializer_site = *initializer;
    }
    std::uint64_t layout_work=0;
    if(const auto error=VerifySendableClass(tree,false,budget,&layout_work))throw ClassTreeFailure{LocateSendable(*error,creator,operation)};
    step(layout_work);
    if (file.CheckUnchanged()) return ClassTreeFailure{abc::MetadataError::kFileChanged};
    tree.allocated_bytes = initial.bytes - budget.bytes; tree.work = initial.work - budget.work;
    return tree;
  } catch (const ClassTreeFailure& failure) { return failure; }
    catch (const std::bad_alloc&) { return ClassTreeFailure{Error::kResourceLimit}; }
    catch (const std::length_error&) { return ClassTreeFailure{Error::kResourceLimit}; }
}
std::span<ClassPreparation::Body> ClassPreparation::MemberBodies() {
  return shared_members ? std::span{shared_members->members.bodies} : std::span{bodies};
}
std::span<const ClassPreparation::Body> ClassPreparation::MemberBodies() const {
  return shared_members ? std::span<const Body>{shared_members->members.bodies} : std::span<const Body>{bodies};
}
std::variant<ClassPreparation, ClassTreeFailure> PrepareClassTree(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, ClassCreator creator,
    analysis::OpId operation, RouteInputIdentity identity,
    const GlobalScope* globals, analysis::SemanticBudget budget,
    const ClassInitializerCall* initializer,
    std::span<const ClassDefinitionSite> definitions,
    FunctionOwnerId first_owner, RecoveryMode recovery,
    const CaptureStorage* creator_storage, ClassRootBinding root_binding,
    const ClassProjection* shared_projection,
    FamilyModuleInput record_modules, FamilyClassMode class_mode, const ClassPrivateInstallation* private_class,
    StaticFieldInput static_fields) {
  const auto initial = budget;
  try {
    const auto admit = [&](std::size_t count, std::size_t width) {
      if (count > budget.bytes / width) throw ClassTreeFailure{Error::kResourceLimit};
      budget.bytes -= count * width;
    };
    const auto step = [&](std::uint64_t count) {
      if (count > budget.work) throw ClassTreeFailure{Error::kWorkLimit};
      budget.work -= count;
    };
    ClassPreparation result;
    result.recovery = recovery;
    const auto read_input = FamilyReadInput(globals, record_modules);
    admit(1, sizeof(ClassPreparation));
    result.layout = Take<ClassTree>(BuildClassLayout(file, header, index, lookup, roles, classes,
        creator, operation, identity, budget, initializer, definitions, shared_projection));
    // The preparation already reserves its inline layout envelope.
    admit(result.layout.allocated_bytes - sizeof(ClassTree), 1);
    step(result.layout.work);
    if (auto* self = creator.Self(operation); initializer && self &&
        self->initialization.Evidence().call == *initializer) {
      const auto& desired = read_input;
      const auto& previous = self->read_input;
      const auto matching_modules = [&] {
        if (!desired.context || !previous.context) return desired.context == previous.context;
        return desired.context->record() == previous.context->record() &&
            desired.context->ForOwner(file, creator.Record()) ==
                previous.context->ForOwner(file, creator.Record());
      };
      if (previous.owner == desired.owner && matching_modules() &&
          IsModuleFamilyDestination(previous.destination) == IsModuleFamilyDestination(desired.destination) &&
          CanRecompileArkConstructSpread(previous.destination) == CanRecompileArkConstructSpread(desired.destination) &&
          previous.iterator_surface == desired.iterator_surface &&
          previous.lexical_bindings == desired.lexical_bindings &&
          (!previous.sendable_slots || previous.sendable_slots == desired.sendable_slots)) {
        result.shared_members = self;
        result.instance_field_family = self->members.instance_field_family;
        result.next_owner = first_owner.value;
        auto family = std::size_t{1};  // The retained initializer is family zero.
        for (auto& body : result.MemberBodies()) {
          step(1);
          auto* prepared = std::get_if<FamilyPreparation>(&body);
          if (!prepared || !prepared->RequirementsOnly() ||
              (!self->nested.owner_counts.empty() && family >= self->nested.owner_counts.size()))
            throw ClassTreeFailure{Error::kCreation};
          const auto owners = self->Owners(family++, prepared->MemberCount());
          if (owners > std::uint64_t{UINT32_MAX} + 1 - result.next_owner)
            throw ClassTreeFailure{Error::kResourceLimit};
          result.next_owner += owners;
          if (root_binding == ClassRootBinding::kBind) {
            const auto cost = Take<FamilyCellCost>(prepared->BindCreator(file, header, index, lookup,
                creator, creator_storage, budget));
            admit(cost.allocated_bytes, 1); step(cost.work);
          }
        }
        const auto owners = self->InitializerOwners();
        if (owners > SIZE_MAX || owners > std::uint64_t{UINT32_MAX} + 1 - result.next_owner)
          throw ClassTreeFailure{Error::kResourceLimit};
        result.initializer_owners = static_cast<std::size_t>(owners);
        result.next_owner += owners;
        result.allocated_bytes = initial.bytes - budget.bytes; result.work = initial.work - budget.work;
        return result;
      }
    }
    std::size_t count = 1 + result.layout.member_sites.size() + (initializer != nullptr) + !creator.Instances().empty();
    for (const auto& definition : result.layout.definitions)
      for (const auto& method : definition.site.Methods()) { step(1); count += method.operation.has_value(); }
    admit(count, sizeof(decltype(result.bodies)::value_type)); result.bodies.reserve(count);
    admit(result.bodies.capacity() - count, sizeof(decltype(result.bodies)::value_type));
    result.next_owner = first_owner.value;
    const auto read = [&](ClassTreeContext context, bool member = true) {
      if (result.next_owner > UINT32_MAX) throw ClassTreeFailure{Error::kResourceLimit};
      const auto method = context.Target();
      FunctionContext root{std::move(context), creator.ModuleDomain()};
      step(std::bit_width(creator.Instructions().size()) + 1);
      const auto site = creator.Site(root);
      if (!site) throw ClassTreeFailure{Error::kCreation};
      std::optional<ParentModuleInput> modules;
      if (creator.Normal())
        modules.emplace(ParentModuleInput{creator.Normal()->input, *site});
      const FamilyDestination destination{Strictness::kStrict, globals, FunctionFragment::kClassMember,
          {static_cast<std::uint32_t>(result.next_owner)}};
      auto member_modules = record_modules;
      if (member && recovery == RecoveryMode::kAllowPartial && !root.ClassContext()->Constructor() &&
          member_modules.lexical_bindings == LexicalBindingMode::kStrict && read_input.context)
        member_modules.lexical_bindings = LexicalBindingMode::kPartialMember;
      auto body = FamilyPreparation::Read(
          file, header, index, lookup, roles, functions, std::move(root),
          destination, budget, recovery, modules ? &*modules : nullptr, creator,
          &classes, creator_storage, root_binding, member_modules, class_mode, private_class);
      if (const auto* prepared = std::get_if<FamilyPreparation>(&body)) {
        // Its envelope is included in the reserved Body slot.
        admit(prepared->AllocatedBytes() - sizeof(FamilyPreparation), 1);
        step(prepared->Work());
        result.next_owner += prepared->OwnerCount();
      } else {
        const auto& failure = std::get<FamilyPrepareFailure>(body);
        const auto timeout = FamilyTimeout(failure);
        if (member && recovery == RecoveryMode::kAllowPartial && timeout && timeout->root == method) {
          result.bodies.push_back(std::move(body));
          return;
        }
        const auto* family = std::get_if<FamilyFileFailure>(&failure.cause);
        const auto gap = family ? FindClassInputOmission(*family) : std::nullopt;
        if (!member || recovery != RecoveryMode::kAllowPartial || !gap)
          throw ClassTreeFailure{failure};
        // A retained input gap consumed scratch/work too. Charge before reading
        // the next member; the finishing stage must not charge it a second time.
        admit(gap->bytes, 1);
        step(gap->work);
      }
      // Preserve failure ordering and the existing partial-member policy in the
      // finishing stage. A failed input never provides a deferred requirement.
      result.bodies.push_back(std::move(body));
    };
    read(Take<ClassTreeContext>(ClassTreeContext::ResolveConstructor(file, header, index, lookup,
        roles, creator, operation, identity, budget)), false);
    for (const auto occurrence : result.layout.member_sites) {
      step(1); read(Take<ClassTreeContext>(ClassTreeContext::Resolve(file, header, index, lookup,
          roles, classes, occurrence, identity, budget, read_input.destination)));
    }
    for (const auto& definition : result.layout.definitions)
      for (const auto& method : definition.site.Methods()) if (method.operation) {
        step(1); read(Take<ClassTreeContext>(ClassTreeContext::ResolveDefinedMember(file, header, index, lookup,
            roles, functions, creator, definition.site.definition, method.kind, identity, budget)));
      }
    const auto read_fields = [&](FunctionContext context) {
      step(std::bit_width(functions.Size()) + 1);
      const auto& method = index.methods[context.Position().value];
      // A protected initializer needs the family reader's original exception
      // input even when it has no child creations.
      const bool retain = static_fields == StaticFieldInput::kFamily &&
          context.InitializerSite()->kind == ClassInitializerKind::kStatic;
      if (!retain && !functions.HasCreations(context.Target()) && !(method.code && method.code->try_count) &&
          !context.InitializerSite()->sendable_receiver)
        return false;
      if (result.next_owner > UINT32_MAX) throw ClassTreeFailure{Error::kResourceLimit};
      std::optional<ParentModuleInput> modules;
      if (const auto* normal = creator.Normal()) {
        step(std::bit_width(creator.Instructions().size()) + 1);
        const auto site = creator.Site(context);
        if (!site) throw ClassTreeFailure{Error::kCreation};
        modules.emplace(ParentModuleInput{normal->input, *site});
      }
      const FamilyDestination destination{Strictness::kStrict, globals, FunctionFragment::kStaticFields,
          {static_cast<std::uint32_t>(result.next_owner)}};
      auto body = Take<FamilyPreparation>(FamilyPreparation::Read(file, header, index, lookup,
          roles, functions, std::move(context), destination, budget, RecoveryMode::kCompleteOnly,
          modules ? &*modules : nullptr, creator, &classes, creator_storage, root_binding,
          record_modules, class_mode));
      admit(body.AllocatedBytes() - sizeof(FamilyPreparation), 1);
      step(body.Work());
      result.next_owner += body.OwnerCount();
      result.bodies.emplace_back(std::move(body));
      return true;
    };
    if (initializer) {
      const auto* self = creator.Self(operation);
      const bool certified = self && self->initialization.Evidence().call == *initializer;
      if (!certified) {
        const auto* slots = read_input.sendable_slots ? &*read_input.sendable_slots : nullptr;
        const SendableClassStore* receiver = nullptr;
        if (slots && slots->readers && shared_projection && shared_projection->sendable_allocation) {
          // The class projection already checked the canonical stored value
          // and the store's position on the original call corridor.
          const auto& graph = creator.Graph();
          const auto value = graph.ops[operation.value].result;
          const auto& stores = shared_projection->sendable_stores;
          for (auto use = value ? graph.values[value->value].first_use : std::nullopt;
               use; use = graph.uses[use->value].next) {
            step(1);
            const auto* write = std::get_if<analysis::OpId>(&graph.uses[use->value].owner);
            if (!write || !std::holds_alternative<analysis::SendableStore>(graph.ops[write->value].operation)) continue;
            const auto store = std::lower_bound(stores.begin(), stores.end(), *write,
                [&](const auto& row, auto id) { step(1); return row.store < id; });
            if (store != stores.end() && store->store == *write &&
                store->creation == operation && store->initializer_call == initializer->call) {
              receiver = &*store;
              step(std::bit_width(slots->readers->methods.size()) + 1);
              break;
            }
          }
        }
        auto context = Take<FunctionContext>(ResolveClassInitializerContext(file, header, index,
            lookup, roles, functions, creator, *initializer, budget, receiver, slots));
        result.static_field_family = read_fields(std::move(context));
      }
      const auto initializer_owners = certified ? self->InitializerOwners() : !result.static_field_family;
      if (initializer_owners > SIZE_MAX) throw ClassTreeFailure{Error::kResourceLimit};
      result.initializer_owners = static_cast<std::size_t>(initializer_owners);
      if (result.next_owner > std::uint64_t{UINT32_MAX} + 1 ||
          result.initializer_owners > std::uint64_t{UINT32_MAX} + 1 - result.next_owner)
        throw ClassTreeFailure{Error::kResourceLimit};
      result.next_owner += result.initializer_owners;
    }
    step(2 * (std::bit_width(creator.Instances().size()) + 1));
    for (const auto& instance : InstanceInitializersAt(creator.Instances(), operation)) {
      step(1);
      if (result.instance_field_family) throw ClassTreeFailure{Error::kCreation};
      auto context = Take<FunctionContext>(ResolveClassInstanceInitializerContext(file, header, index,
          lookup, roles, functions, *creator.Normal(), instance, budget));
      result.instance_field_family = read_fields(std::move(context));
    }
    if (result.next_owner > std::uint64_t{UINT32_MAX} + 1) throw ClassTreeFailure{Error::kResourceLimit};
    result.allocated_bytes = initial.bytes - budget.bytes; result.work = initial.work - budget.work;
    return result;
  } catch (const ClassTreeFailure& failure) { return failure; }
    catch (const std::bad_alloc&) { return ClassTreeFailure{Error::kResourceLimit}; }
    catch (const std::length_error&) { return ClassTreeFailure{Error::kResourceLimit}; }
}
std::variant<ClassTree, ClassTreeFailure> BuildClassTree(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, ClassCreator creator,
    analysis::OpId operation, RouteInputIdentity identity,
    const GlobalScope* globals, analysis::SemanticBudget budget,
    const ClassInitializerCall* initializer,
    std::span<const ClassDefinitionSite> definitions, RecoveryMode recovery,
    FunctionOwnerId first_owner, const CaptureTree* parent,
    ClassPreparation* preparation, const CaptureStorage* creator_storage,
    ClassStaticFields* certified_initializer, const ClassPrivateInstallation* private_class) {
  auto initial = budget;
  try {
    const auto admit = [&](std::size_t count, std::size_t width) {
      if (count > budget.bytes / width) throw ClassTreeFailure{Error::kResourceLimit};
      budget.bytes -= count * width;
    };
    const auto step = [&](std::uint64_t count) {
      if (count > budget.work) throw ClassTreeFailure{Error::kWorkLimit};
      budget.work -= count;
    };
    auto tree = preparation ? std::move(preparation->layout) : Take<ClassTree>(BuildClassLayout(file, header, index, lookup, roles, classes,
        creator, operation, identity, budget, initializer, definitions));
    if (!preparation) { admit(tree.allocated_bytes, 1); step(tree.work); }
    if(tree.sendable) {
      const auto resolved = Take<abc::PoolReference>(abc::ResolvePoolReference(
          file, header, index, creator.Method(), tree.creation.creation.literal,
          abc::PoolEntityKind::kLiteralArray));
      if(tree.sendable!=classes.SendableLiteral(resolved.offset)) {
        SendableFailure e;
        e.kind = SendableError::kCorrespondence;
        e.record = creator.Record();
        e.method = creator.Method();
        e.pc = tree.creation.pc;
        throw ClassTreeFailure{e};
      }
    }
    if (preparation && preparation->recovery != recovery) throw ClassTreeFailure{Error::kCreation};
    if (tree.identity != identity || tree.operation != operation ||
        tree.creation.creator != creator.Method())
      throw ClassTreeFailure{Error::kCreation};
    if (creator.Phase() &&
        (tree.phase_point != creator.Point(operation) || !tree.phase_binding ||
         !tree.phase_binding->Matches(creator, operation)))
      throw ClassTreeFailure{Error::kCreation};
    std::size_t prepared_body = 0;
    const auto bodies = preparation ? preparation->MemberBodies() : std::span<ClassPreparation::Body>{};
    const auto release_input = [&](std::size_t bytes) {
      if (bytes > std::numeric_limits<std::size_t>::max() - initial.bytes)
        throw ClassTreeFailure{Error::kResourceLimit};
      // The caller prepaid the preparation. Only the consumed family's
      // private arenas are gone. Keep the reported output charge gross so
      // the caller can reconcile its own preparation charge once.
      initial.bytes += bytes;
      budget.bytes += bytes;
    };
    std::uint64_t next_owner = first_owner.value;
    std::optional<ClassCaptureParent> source_parent;
    if (parent) source_parent.emplace(ClassCaptureParent{*parent, operation});
    const auto destination = [&]() -> FamilyDestination {
      if (next_owner > std::numeric_limits<std::uint32_t>::max())
        throw ClassTreeFailure{Error::kResourceLimit};
      FamilyDestination result{Strictness::kStrict, globals, FunctionFragment::kClassMember,
          {static_cast<std::uint32_t>(next_owner)}, source_parent ? &*source_parent : nullptr};
      if (tree.sendable) result.class_name = tree.name;
      return result;
    };
    // A nested initializer and an ordinary member can both consume the
    // enclosing class binding. Only the placed family identifies that scope.
    const auto inherit_class = [&](const FamilyPreparation& body, FamilyDestination& target) {
      if (auto family = body.ClassSelfFamily()) {
        if (!parent || !parent->tree.class_inner || !parent->tree.class_scope ||
            parent->tree.class_inner->name.value >= parent->tree.names.size())
          throw ClassTreeFailure{Error::kCreation};
        target.class_inner = parent->tree.class_scope;
        target.class_family = *family;
        target.class_name = parent->tree.names[parent->tree.class_inner->name.value];
      }
    };
    const auto finish = [&]() -> std::variant<PreparedFamily, FamilyPrepareFailure> {
      if (prepared_body >= bodies.size())
        return FamilyPrepareFailure{FamilyPrepareError::kPlacement};
      auto& input = bodies[prepared_body++];
      if (auto* failure = std::get_if<FamilyPrepareFailure>(&input)) return *failure;
      auto target = destination();
      auto& body = std::get<FamilyPreparation>(input);
      if (tree.class_self && tree.class_self->certificate) {
        target.class_inner = tree.class_self->certificate;
        // The certificate's family zero is the initializer; preparation owns
        // constructor/literal/accessor occurrences in this same verified order.
        target.class_family = static_cast<std::uint32_t>(prepared_body);
        target.class_name = tree.name;
      } else {
        inherit_class(body, target);
      }
      const auto released = preparation->shared_members ? 0 : body.Input().released_bytes;
      auto completed = PreparedFamily::Finish(
          file, header, index, lookup,
          std::move(body), target, budget,
          creator, creator_storage, released);
      release_input(released);
      return completed;
    };
    std::optional<ParentModuleInput> modules;
    if (creator.Normal())
      modules.emplace(ParentModuleInput{
          creator.Normal()->input,
          {creator.Graph()
               .origins[creator.Graph().ops[operation.value].origin.value]
               .site.value}});
    tree.constructor = Take<PreparedFamily>(preparation ? finish() : PreparedFamily::PrepareConstructor(file, header, index, lookup,
        roles, functions, creator, operation, identity, destination(), budget, recovery, private_class));
    admit(tree.constructor->AllocatedBytes(), 1); step(tree.constructor->Work());
    next_owner += tree.constructor->Family().OwnerCount();
    const auto omission = [&](const auto& prepared, const auto& resolve) -> std::optional<ClassMemberOmission> {
      const auto* failed = std::get_if<FamilyPrepareFailure>(&prepared);
      if (!failed || recovery != RecoveryMode::kAllowPartial) return {};
      if (const auto timeout = FamilyTimeout(*failed)) {
        auto context = resolve();
        if (context.Target() != timeout->root) return {};
        admit(context.AllocatedBytes(), 1); step(context.Work());
        ClassMemberOmission gap{std::move(context), timeout->timeout, timeout->root, timeout->timeout.method,
            timeout->parent, timeout->creation_pc, {}};
        const auto* tree_failure = std::get_if<FamilyTreeFailure>(&failed->cause);
        if (tree_failure && tree_failure->first_owner) {
          if (tree_failure->first_owner->value != next_owner)
            throw ClassTreeFailure{Error::kMember};
          admit(tree_failure->allocated_bytes, 1); step(tree_failure->work);
          analysis::detail::IdfScratch scratch{budget.bytes};
          std::size_t bytes = 0;
          gap.later_body = std::allocate_shared<FamilyTreeFailure>(
              analysis::detail::PrepaidSharedAllocator<FamilyTreeFailure>{scratch, bytes},
              *tree_failure);
          admit(bytes, 1);
          next_owner += tree_failure->reserved_owners;
        }
        if (!gap.InputGap()) throw ClassTreeFailure{Error::kMember};
        return gap;
      }
      const auto* family = std::get_if<FamilyFileFailure>(&failed->cause);
      const auto input = family ? FindClassInputOmission(*family) : std::nullopt;
      if (!input) return {};
      // The reader stamps the requested root before traversing validated
      // creation edges. Keep the entire member absent, never splice an unknown
      // child into a prepared family. Other failures cannot become omissions.
      if(family->later_body) {
        if(!preparation) {
          admit(family->later_body->preparation_cost.allocated_bytes,1);
          step(family->later_body->preparation_cost.work);
        }
        admit(family->later_body->allocated_bytes,1);step(family->later_body->work);
      } else if (!preparation) {
        admit(input->bytes, 1);
        step(input->work);
      }
      auto context = resolve();
      admit(context.AllocatedBytes(), 1); step(context.Work());
      ClassMemberOmission gap{std::move(context), input->Failure(), *family->root, *family->method,
          family->parent, family->creation_pc, input->working_pc};
      gap.later_body=family->later_body;
      if (!gap.InputGap()) throw ClassTreeFailure{Error::kMember};
      if(gap.later_body) {
        // Preparation has already assigned disjoint owner IDs to later bodies.
        // Omission reserves these IDs; it creates no tree or source receipt.
        if(gap.later_body->first_owner->value!=next_owner)throw ClassTreeFailure{Error::kMember};
        next_owner+=gap.later_body->reserved_owners;
      }
      return gap;
    };
    admit(tree.member_sites.size(), sizeof(std::optional<PreparedFamily>)); tree.members.reserve(tree.member_sites.size());
    admit(tree.members.capacity() - tree.member_sites.size(), sizeof(std::optional<PreparedFamily>));
    for (const auto occurrence : tree.member_sites) {
      step(1);
      auto prepared =
          preparation
              ? finish()
              : PreparedFamily::PrepareClass(
                    file, header, index, lookup, roles, functions, classes,
                    occurrence, identity, destination(), budget, recovery,
                    modules ? &*modules : nullptr, creator, private_class);
      if (auto gap = omission(prepared, [&] {
            return Take<ClassTreeContext>(ClassTreeContext::Resolve(file, header, index, lookup,
                roles, classes, occurrence, identity, budget, FamilyReadInput(globals).destination));
          })) {
        if (tree.omissions.size() == tree.omissions.capacity()) {
          const auto old = tree.omissions.capacity();
          const auto capacity = old ? old * 2 : 1;
          if (capacity < old || capacity > budget.bytes / sizeof(ClassMemberOmission))
            throw ClassTreeFailure{Error::kResourceLimit};
          tree.omissions.reserve(capacity);
          admit(tree.omissions.capacity() - old, sizeof(ClassMemberOmission));
        }
        tree.omissions.push_back(std::move(*gap));
        tree.members.emplace_back();
        continue;
      }
      auto member = Take<PreparedFamily>(std::move(prepared));
      admit(member.AllocatedBytes(), 1); step(member.Work());
      next_owner += member.Family().OwnerCount();
      tree.members.push_back(std::move(member));
    }
    for (auto& definition : tree.definitions) {
      step(1);
      const auto methods = definition.site.Methods();
      for (std::size_t i = 0; i < methods.size(); ++i) {
        if (!methods[i].operation) continue;
        auto prepared = preparation ? finish() : PreparedFamily::PrepareDefinedMember(file, header, index, lookup, roles,
            functions, creator, definition.site.definition, methods[i].kind, identity, destination(), budget, recovery,
            private_class);
        if (auto gap = omission(prepared, [&] {
              return Take<ClassTreeContext>(ClassTreeContext::ResolveDefinedMember(file, header, index, lookup,
                  roles, functions, creator, definition.site.definition, methods[i].kind, identity, budget));
            })) {
          definition.omissions[i] = std::move(*gap);
          continue;
        }
        auto member = Take<PreparedFamily>(std::move(prepared));
        admit(member.AllocatedBytes(), 1); step(member.Work());
        next_owner += member.Family().OwnerCount();
        definition.bodies[i] = std::move(member);
      }
    }
    const auto finish_fields = [&] {
      if (prepared_body >= bodies.size())
        throw ClassTreeFailure{Error::kMember};
      auto& input = bodies[prepared_body++];
      if (const auto* error = std::get_if<FamilyPrepareFailure>(&input)) throw ClassTreeFailure{*error};
      auto target = destination();
      target.fragment = FunctionFragment::kStaticFields;
      auto& body = std::get<FamilyPreparation>(input);
      inherit_class(body, target);
      const auto released = body.Input().released_bytes;
      auto fields = [&] {
        auto consumed = std::move(body);
        return Take<std::pair<FunctionContext, ConstructedFamily>>(
            std::move(consumed).BuildFields(file, header, index, lookup,
                target, creator, creator_storage, budget));
      }();
      release_input(released);
      admit(fields.second.allocated_bytes, 1); step(fields.second.work);
      next_owner += fields.second.OwnerCount();
      return fields;
    };
    // One initializer body (static or instance) to its field tree and flow.
    const auto build_fields = [&](ClassInitializerFunction& body,
                                  std::optional<CaptureCells>& captures) -> ConstructedFunction {
      std::optional<IncomingCaptureTree> incoming;
      if (!body.function.input.Captures().empty()) {
        if (!parent) throw ClassTreeFailure{Error::kCreation};
        captures.emplace(Take<CaptureCells>(BindClassRootCaptureCells(file, header, index, lookup,
            creator, CaptureChild(body.function.input, body.function.values),
            body.context, budget, creator_storage)));
        admit(captures->allocated_bytes, 1);
        step(captures->work);
        incoming.emplace(IncomingCaptureTree{*captures, *parent, ClassCaptureAnchor{operation, body.context}});
      }
      auto syntax = Take<ResolvedSyntax>(ResolveFunctionSyntax(
          file, header, index, body.context, body.function.body,
          body.function.values.graph, destination().first_owner, budget));
      ++next_owner;
      admit(syntax.allocated_bytes, 1);
      step(syntax.work);
      std::optional<ModuleAliases> aliases;
      if (globals && globals->module_enclosure) {
        const auto& enclosure = *globals->module_enclosure;
        aliases = Take<ModuleAliases>(BindModuleAliases(
            file, header, index, body.function.input, body.function.values,
            enclosure.Context(), enclosure.Owner(),
            {static_cast<std::uint32_t>(syntax.syntax.names.size())},
            budget));
        admit(aliases->allocated_bytes, 1);
        step(aliases->work);
        admit(aliases->aliases.size(), sizeof(ModuleSyntax));
        syntax.syntax.modules = aliases->aliases;
        admit(syntax.syntax.modules.capacity() - aliases->aliases.size(),
              sizeof(ModuleSyntax));
        const auto name_count =
            syntax.syntax.names.size() + aliases->names.size();
        admit(name_count, sizeof(std::u16string));
        syntax.syntax.names.reserve(name_count);
        admit(syntax.syntax.names.capacity() - name_count,
              sizeof(std::u16string));
        for (const auto& name : aliases->names) {
          admit(name.size() + 1, sizeof(char16_t));
          syntax.syntax.names.push_back(name);
          admit(syntax.syntax.names.back().capacity() - name.size(),
                sizeof(char16_t));
        }
      }
      auto constants = syntax.View();
      constants.destination = FamilyReadInput(globals).destination;
      auto control = Take<ControlPlan>(
          BuildControlPlan(body.function.values.graph, budget));
      admit(control.allocated_bytes, 1);
      step(control.work);
      auto writes = analysis::ClosureWrites::kUnknown;
      const auto& input = body.function.input;
      if (body.function.values.cells && body.function.values.classes.classes.empty() &&
          input.Proof().closure_writes == analysis::ClosureWrites::kLanguage) {
        // A direct field body has no family write verifier. Use its input
        // premise only once the file indexes close its census of children,
        // including any methods instantiated by an object buffer. The normal
        // cell proof still checks every store and the original capture binder
        // still owns the incoming cells.
        step(std::bit_width(functions.Size()) + std::bit_width(functions.OpenLiteralCreatorCount()) + 2);
        if (!functions.HasCreations(input.Method()) && !functions.HasOpenLiteralTargets(input.Method()))
          writes = input.Proof().closure_writes;
      }
      auto evaluated = BuildEvaluationPlan(
          body.function.values.graph, budget, incoming ? IncomingCells::kConditional : IncomingCells::kReject, {},
          aliases ? std::span<const ModuleEvaluation>(aliases->evaluations)
                  : std::span<const ModuleEvaluation>{},
          {}, {}, writes, {}, {}, {}, nullptr, {},
          {body.context.Identity().contract, constants, syntax.syntax.names});
      auto evaluation = Take<EvaluationPlan>(std::move(evaluated));
      admit(evaluation.allocated_bytes, 1);
      step(evaluation.work);
      auto built = Take<ConstructedFunction>(
          BuildFunctionTree(body.function.values.graph, control, evaluation,
                            std::move(syntax.syntax), constants, budget,
                            incoming ? &*incoming : nullptr));
      admit(built.RetainedBytes(), 1);
      step(built.work);
      if (aliases)
        step(Take<std::uint64_t>(
            VerifyModuleAliasTree(*aliases, evaluation, built.tree, budget)));
      if (!built.flow) throw ClassTreeFailure{Error::kCreation};
      return built;
    };
    std::optional<ClassStaticFields> fields;
    if (initializer) {
      if (initializer->creation != operation) return ClassTreeFailure{Error::kCreation};
      if (certified_initializer) {
        if (!tree.class_self || !tree.class_self->certificate ||
            certified_initializer->Tree().class_scope !=
                tree.class_self->certificate ||
            certified_initializer->call != *initializer ||
            certified_initializer->Tree().owner != destination().first_owner ||
            !certified_initializer->Flow().original)
          throw ClassTreeFailure{Error::kCreation};
        fields.emplace(std::move(*certified_initializer));
        next_owner += fields->OwnerCount();
      } else if (preparation && preparation->static_field_family) {
        auto [context, family] = finish_fields();
        fields.emplace(*initializer, std::move(context), std::move(family));
      } else {
        auto body = Take<ClassInitializerFunction>(ReadClassInitializerFunction(
            file, header, index, lookup, roles, functions, creator,
            *initializer, budget,
            globals && globals->module_enclosure
                ? &globals->module_enclosure->Context()
                : nullptr, parent ? InputCaptureMode::kConditional : InputCaptureMode::kClosed, private_class));
        admit(body.function.allocated_bytes, 1);
        admit(body.context.AllocatedBytes(), 1);
        step(body.Work());
        std::optional<CaptureCells> captures;
        auto built = build_fields(body, captures);
        fields = ClassStaticFields{
            *initializer, std::move(body.context), std::move(built.tree),
            body.function.input.Record(), std::move(*built.flow), std::move(captures)};
      }
    }
    const auto check_instance_home = [&](const ClassInstanceInitializer& instance,
                                         const analysis::ValueProgram& graph) {
      if (instance.prototype_home) return;
      for (const auto& op : graph.ops) {
        step(1);
        const auto super_lookup = std::visit([](const auto& operation) {
          if constexpr (requires { { operation.lookup == analysis::PropertyLookup::kSuper } -> std::convertible_to<bool>; })
            return operation.lookup == analysis::PropertyLookup::kSuper;
          else return false;
        }, op.operation);
        if (op.life == analysis::ValueLife::kLive && super_lookup) throw ClassTreeFailure{Error::kCreation};
      }
    };
    // The certified base prefix can move across only those field effects
    // which are confined to defining these own private fields on the fresh
    // ordinary instance. Raw operand/call and native field coverage are
    // checked independently. VM resource failures are excluded by the
    // source contract, but coercion, heap observations and user code are not.
    const auto check_private_field_order = [&](const analysis::ValueProgram& graph) {
      const auto* initializer = private_class ? private_class->ConstructorInitializer(tree.creation.target) : nullptr;
      const auto* call = initializer ? std::get_if<BaseInitializationCall>(initializer) : nullptr;
      if (!call || !call->needs_private_field_order) return;
      using namespace analysis;
      for (const auto& effect : graph.ops) {
        step(1);
        if (!HasOrderedEffect(effect)) continue;
        if (const auto* field = std::get_if<ValuePrivateField>(&effect.operation);
            field && field->action == PrivateFieldAction::kDefine) continue;
        const auto* unary = std::get_if<ValueUnary>(&effect.operation);
        if (unary && effect.use_count == 1 && effect.first_use.value < graph.uses.size()) {
          const auto& input = graph.uses[effect.first_use.value].operand;
          if (NumberEvaluation(graph, input) &&
              (unary->op == UnaryOperator::kNegate ||
               (unary->op == UnaryOperator::kLegacyNegate &&
                LegacyNegationEvaluation(graph, input, ArithmeticSemantics::kPinnedRuntime))))
            continue;
        }
        throw ClassTreeFailure{ClassInitializerReadFailure{ClassInitializerError::kFlow}};
      }
    };
    // A stored instance initializer this creation owns is printed as native
    // fields or the class is refused; it is never silently dropped.
    step(2 * (std::bit_width(creator.Instances().size()) + 1));
    for (const auto& instance : InstanceInitializersAt(creator.Instances(), operation)) {
      step(1);
      if (tree.instance_fields) throw ClassTreeFailure{Error::kCreation};
      if (preparation && preparation->instance_field_family) {
        if (private_class) throw ClassTreeFailure{Error::kCreation};
        if (prepared_body >= bodies.size()) throw ClassTreeFailure{Error::kMember};
        const auto* prepared = std::get_if<FamilyPreparation>(&bodies[prepared_body]);
        if (!prepared) throw ClassTreeFailure{Error::kMember};
        check_instance_home(instance, prepared->Input().members.front().function.Graph());
        auto [context, family] = finish_fields();
        tree.instance_fields.emplace(instance, std::move(context), std::move(family));
        continue;
      }
      auto body = Take<ClassInitializerFunction>(ReadClassInstanceInitializer(
          file, header, index, lookup, roles, functions, *creator.Normal(),
          instance, budget,
          globals && globals->module_enclosure
              ? &globals->module_enclosure->Context()
              : nullptr, parent ? InputCaptureMode::kConditional : InputCaptureMode::kClosed, private_class));
      admit(body.function.allocated_bytes, 1);
      admit(body.context.AllocatedBytes(), 1);
      step(body.Work());
      check_instance_home(instance, body.function.values.graph);
      check_private_field_order(body.function.values.graph);
      std::optional<CaptureCells> captures;
      auto built = build_fields(body, captures);
      tree.instance_fields = ClassInstanceFields{instance, std::move(body.context), std::move(built.tree),
          body.function.input.Record(), std::move(*built.flow), std::move(captures)};
    }
    if (private_class && !tree.instance_fields) throw ClassTreeFailure{Error::kCreation};
    if (prepared_body != bodies.size()) throw ClassTreeFailure{Error::kMember};
    if (file.CheckUnchanged()) return ClassTreeFailure{abc::MetadataError::kFileChanged};
    tree.initializer = std::move(fields);
    if(tree.sendable) {
      auto types=PrepareSendableTypes(tree,budget);
      if(const auto* error=std::get_if<SendableFailure>(&types))throw ClassTreeFailure{LocateSendable(*error,creator,operation)};
      const auto cost=std::get<SendableTypeCost>(types);admit(cost.allocated_bytes,1);step(cost.work);
    }
    if (tree.sendable) {
      const auto uses_class = [&](const PreparedFamily& family) {
        for (const auto& member : family.Family().members) {
          step(1);
          if (member.tree.class_scope && member.tree.class_scope->Sendable()) return true;
        }
        return false;
      };
      // The checked static invocation also names its own class storage. Its
      // receiver can be recovered even when no constructor or member reads it.
      const auto static_receiver = tree.initializer && tree.initializer->context.InitializerSite() &&
          tree.initializer->context.InitializerSite()->sendable_receiver.has_value();
      tree.sendable_needs_name = static_receiver || uses_class(*tree.constructor);
      for (const auto& member : tree.members)
        if (member && uses_class(*member)) tree.sendable_needs_name = true;
    }
    std::uint64_t sendable_work=0;
    if(const auto error=VerifySendableClass(tree,true,budget,&sendable_work))throw ClassTreeFailure{LocateSendable(*error,creator,operation)};
    step(sendable_work);
    tree.allocated_bytes = initial.bytes - budget.bytes; tree.work = initial.work - budget.work;
    return tree;
  } catch (const ClassTreeFailure& failure) { return failure; }
    catch (const std::bad_alloc&) { return ClassTreeFailure{Error::kResourceLimit}; }
    catch (const std::length_error&) { return ClassTreeFailure{Error::kResourceLimit}; }
}
}

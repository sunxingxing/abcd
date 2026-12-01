#include "class_initializer_file.h"
#include "phased_function_file.h"
#include "tree_checks.h"
#include <algorithm>
namespace abcd::source {
struct ClassInitializerContextAccess {
  static FunctionContext Make(CreationTreeContext context, ClassInitializerOccurrence occurrence,
      analysis::ModuleDomain inherited_module) {
    return FunctionContext(std::move(context), occurrence, inherited_module);
  }
};
namespace {
std::variant<FunctionContext, ClassInitializerReadFailure> ResolveInitializer(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    ClassInitializerOccurrence initializer, analysis::SemanticBudget budget,
    const SendableClassSlots* slots = nullptr) {
  using Error = ClassInitializerError;
  const auto& graph = parent.Graph();
  if (initializer.method.value >= graph.ops.size()) return ClassInitializerReadFailure{Error::kInput};
  const auto& op = graph.ops[initializer.method.value];
  const auto* creation = std::get_if<analysis::ValueFunctionCreation>(&op.operation);
  if (!creation || op.origin.value >= graph.origins.size()) return ClassInitializerReadFailure{Error::kInput};
  const auto resolved = abc::ResolvePoolReference(file, header, index, parent.Method(),
      creation->method, abc::PoolEntityKind::kMethod);
  const auto* target = std::get_if<abc::PoolReference>(&resolved);
  if (!target) return ClassInitializerReadFailure{std::get<abc::MetadataError>(resolved)};
  const auto& origin = graph.origins[op.origin.value];
  const auto occurrence = sites.FindOccurrence(target->offset, parent.Method(), origin.original.value_or(origin.pc));
  if (!occurrence) return ClassInitializerReadFailure{Error::kInput};
  const auto* site = sites.At(*occurrence);
  if (site->creation.kind != creation->kind || site->creation.method != creation->method ||
      site->creation.length.value != creation->length || site->creation.home_object != creation->home_object ||
      site->creation.cache_slot != creation->cache_slot) return ClassInitializerReadFailure{Error::kInput};
  auto resolved_context = CreationTreeContext::Resolve(file, header, index, lookup, roles, sites,
      *occurrence, parent.Identity(), budget, CreationContextMode::kMethodBody);
  if (const auto* failure = std::get_if<CreationContextFailure>(&resolved_context))
    return ClassInitializerReadFailure{*failure};
  auto context = std::get<CreationTreeContext>(std::move(resolved_context));
  if (initializer.sendable_receiver && (!slots || !slots->Reads(context.Position())))
    initializer.sendable_receiver.reset();
  return ClassInitializerContextAccess::Make(std::move(context), initializer, parent.ModuleDomain());
}
std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadInitializer(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const ClassCreator& parent, std::variant<FunctionContext, ClassInitializerReadFailure> resolved,
    analysis::SemanticBudget budget, const RecordModuleContext* modules, InputCaptureMode mode,
    std::span<const analysis::PrivateFieldSite> fields = {}) {
  using Error = ClassInitializerError;
  if (const auto* failure = std::get_if<ClassInitializerReadFailure>(&resolved)) return *failure;
  auto context = std::get<FunctionContext>(std::move(resolved));
  if (context.AllocatedBytes() > budget.bytes) return ClassInitializerReadFailure{Error::kResourceLimit};
  budget.bytes -= context.AllocatedBytes();
  if (context.Work() > budget.work) return ClassInitializerReadFailure{Error::kWorkLimit};
  budget.work -= context.Work();
  const auto site = parent.Site(context);
  if (!site) return ClassInitializerReadFailure{Error::kInput};
  const auto* normal = parent.Normal();
  // The immutable slot-state ledger is keyed by allocation, so it is sound
  // for an immediate static call and for a later instance initialization.
  const auto entry = normal && !normal->input.InitializedModulesBefore(*site).Empty()
      ? std::optional<ParentModuleInput>{{normal->input, *site}} : std::nullopt;
  const auto inherited = parent.Phase() ? parent.Phase()->ModuleInputBefore(*site) : std::nullopt;
  auto loaded = ReadFunctionValues(file, header, index, context.Position(), context.Identity(),
      mode, budget, modules, &context, entry ? &*entry : nullptr, FunctionBodyMode::kOriginal,
      inherited ? &*inherited : nullptr, nullptr, 0, fields);
  if (const auto* failure = std::get_if<FunctionFileFailure>(&loaded)) return ClassInitializerReadFailure{*failure};
  auto function = std::get<FileFunction>(std::move(loaded));
  std::uint64_t module_work = 0;
  if (entry || inherited) {
    budget.bytes -= function.allocated_bytes;
    const auto checked = entry ? VerifyInitializedModuleReads(entry->parent, *site, function.input, budget)
        : VerifyInheritedModuleReads(inherited->slots, inherited->creator, inherited->pc,
            function.input.EntryModules(), function.input.InitializedModuleReads(), budget);
    if (const auto* error = std::get_if<FunctionInputError>(&checked))
      return ClassInitializerReadFailure{*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit : Error::kInput};
    module_work = std::get<std::uint64_t>(checked);
  }
  return ClassInitializerFunction{std::move(context), std::move(function), module_work};
}
}  // namespace

std::variant<FunctionContext, ClassInitializerReadFailure> ResolveClassInitializerContext(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    const ClassInitializerCall& call, analysis::SemanticBudget budget,
    const SendableClassStore* receiver, const SendableClassSlots* slots) {
  using Error = ClassInitializerError;
  // The creator's calls are found on this same graph (sorted by method).
  if (parent.Normal() && !parent.Normal()->values.initializers.Matches(parent.Graph()))
    return ClassInitializerReadFailure{Error::kInput};
  const auto calls = parent.Initializers();
  const auto found = std::lower_bound(calls.begin(), calls.end(), call.method,
      [](const auto& item, auto method) { return item.method < method; });
  if (found == calls.end() || *found != call) return ClassInitializerReadFailure{Error::kInput};
  const auto sendable_receiver = receiver && slots && parent.Phase() && parent.Phase()->IsModuleEntry() &&
      slots->identity == parent.Identity() && slots->record == parent.Record() &&
      receiver->creation == call.creation && receiver->initializer_call == call.call &&
      receiver->slot.value < slots->count
          ? std::optional{receiver->slot} : std::nullopt;
  return ResolveInitializer(file, header, index, lookup, roles, sites, parent,
      {call.creation, call.method, ClassInitializerKind::kStatic, sendable_receiver}, budget, slots);
}

std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadClassInitializerFunction(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    const ClassInitializerCall& call, analysis::SemanticBudget budget, const RecordModuleContext* modules,
    InputCaptureMode mode) {
  return ReadInitializer(file, header, index, parent, ResolveClassInitializerContext(
      file, header, index, lookup, roles, sites, parent, call, budget), budget, modules, mode);
}

std::variant<FunctionContext, ClassInitializerReadFailure> ResolveClassInstanceInitializerContext(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const FileFunction& parent,
    const ClassInstanceInitializer& instance, analysis::SemanticBudget budget,
    const ClassPrivateInstallation* private_class) {
  using Error = ClassInitializerError;
  const auto& values = parent.values;
  const auto instances = InstanceInitializersAt(values.initializers.instances, instance.creation);
  const auto found = std::lower_bound(instances.begin(), instances.end(), instance.method,
      [](const auto& item, auto method) { return item.method < method; });
  if (!values.initializers.Matches(values.graph) ||
      found == instances.end() || *found != instance)
    return ClassInitializerReadFailure{Error::kInput};
  ClassInitializerOccurrence occurrence{instance.creation, instance.method, ClassInitializerKind::kInstance};
  if (private_class) {
    if (!private_class->Matches(values.graph) || private_class->Creation() != instance.creation ||
        private_class->Store() != instance.store || !private_class->FieldWindow() || !parent.cleanup)
      return ClassInitializerReadFailure{Error::kInput};
    const auto& origin = values.graph.origins[values.graph.ops[instance.creation.value].origin.value];
    occurrence.private_class = origin.original.value_or(origin.pc);
    occurrence.private_field_count = private_class->FieldWindow()->fields;
  }
  return ResolveInitializer(file, header, index, lookup, roles, sites, ClassCreator{parent}, occurrence, budget);
}
std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadClassInstanceInitializer(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const FileFunction& parent,
    const ClassInstanceInitializer& instance, analysis::SemanticBudget budget, const RecordModuleContext* modules,
    InputCaptureMode mode, const ClassPrivateInstallation* private_class) {
  auto resolved = ResolveClassInstanceInitializerContext(
      file, header, index, lookup, roles, sites, parent, instance, budget, private_class);
  const auto* context = std::get_if<FunctionContext>(&resolved);
  if (!private_class || !context)
    return ReadInitializer(file, header, index, parent, std::move(resolved), budget, modules, mode);
  auto bound = ReadClassPrivateFieldSites(parent, *context, *private_class, budget);
  if (const auto* error = std::get_if<ClassInitializerError>(&bound)) return ClassInitializerReadFailure{*error};
  const auto& fields = std::get<ClassPrivateFieldSites>(bound);
  budget.bytes -= fields.sites.capacity() * sizeof(analysis::PrivateFieldSite);
  budget.work -= fields.work;
  auto loaded = ReadInitializer(file, header, index, parent, std::move(resolved), budget, modules, mode, fields.sites);
  if (auto* body = std::get_if<ClassInitializerFunction>(&loaded)) body->verification_work += fields.work;
  return loaded;
}

std::variant<ClassPrivateFieldSites, ClassInitializerError> ReadClassPrivateFieldSites(
    const FileFunction& parent, const FunctionContext& context, const ClassPrivateInstallation& installation,
    analysis::SemanticBudget budget) {
  using Error = ClassInitializerError;
  try {
    const auto& graph = parent.values.graph;
    if (!parent.cleanup || !installation.FieldWindow() || !installation.Matches(graph) ||
        parent.input.Identity() != context.Identity()) return Error::kInput;
    const auto& install = graph.origins[graph.ops[installation.Installation().value].origin.value];
    const auto& proof = parent.cleanup->Proof();
    const auto* site = proof.PrivateNamesAt(install.original.value_or(install.pc));
    if (!site) return Error::kInput;
    TreeCheckBudget checked(budget);
    const auto creator = parent.input.Method();
    const auto& initializer = context.InitializerSite();
    abc::CodeOffset creation = site->class_site;
    analysis::CapturedDepth depth{};
    if (initializer) {
      const auto* occurrence = context.CreationSite();
      if (!occurrence || occurrence->creator != creator || initializer->kind != ClassInitializerKind::kInstance ||
          initializer->creation != installation.Creation() || initializer->private_class != site->class_site ||
          !site->retained_member || occurrence->pc != site->retained_member->creation) return Error::kInput;
      creation = occurrence->pc;
      depth = site->retained_member->class_depth;
    } else {
      const auto* member = context.ClassContext();
      if (!member) return Error::kInput;
      if (const auto* defined = member->DefinedMember()) {
        const auto* live = std::get_if<LiveClassMember>(&defined->definition);
        if (!live || !live->private_depth) return ClassPrivateFieldSites{};
        creation = defined->function.pc;
        depth = *live->private_depth;
      }
      if (member->PrivateFieldOwner() != std::pair{creator, site->class_site}) return Error::kInput;
    }
    const auto accesses = proof.PrivateAccessesFor(context.Position());
    if (accesses.empty() && !initializer) return ClassPrivateFieldSites{};
    const auto targets = proof.PrivateTargetsAt(creation);
    if (!std::ranges::binary_search(targets, context.Position(), [&](auto left, auto right) {
          checked.Step();
          return left < right;
        }, &PrivateCaptureTarget::method)) return Error::kInput;
    const auto& window = *installation.FieldWindow();
    ClassPrivateFieldSites fields;
    checked.Admit(accesses.size(), sizeof(analysis::PrivateFieldSite));
    fields.sites.reserve(accesses.size());
    checked.Admit(fields.sites.capacity() - accesses.size(), sizeof(analysis::PrivateFieldSite));
    bool defines = false;
    for (const auto& access : accesses) {
      checked.Step();
      if (access.cell.depth != depth || access.cell.slot.value < window.first.value) continue;
      const auto ordinal = static_cast<std::uint16_t>(access.cell.slot.value - window.first.value);
      if (ordinal >= window.fields) continue;
      // An action-less observation can only define a field of the retained
      // instance initializer. The bytecode lifter still checks the operands.
      const auto action = access.action.value_or(analysis::PrivateFieldAction::kDefine);
      if (action == analysis::PrivateFieldAction::kDefine) {
        if (!initializer || access.receiver != PrivateReceiver::kEntryThis) return Error::kInput;
        defines = true;
      }
      fields.sites.push_back({access.pc, access.address, {creator, site->class_site, ordinal}, action});
    }
    if (initializer && !defines) return Error::kInput;
    fields.work = checked.Work();
    return fields;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

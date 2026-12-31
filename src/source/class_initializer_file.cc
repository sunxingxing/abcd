// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_initializer_file.h"
#include "private_method_load.h"
#include "phased_function_file.h"
#include "tree_checks.h"
#include "abcd/analysis/value_environment.h"
#include <algorithm>
namespace abcd::source {
struct ClassInitializerContextAccess {
  static FunctionContext Make(CreationTreeContext context, ClassInitializerOccurrence occurrence,
      analysis::ModuleDomain inherited_module) {
    return FunctionContext(std::move(context), occurrence, inherited_module);
  }
  static void PrivateFields(FunctionContext& context, abc::CodeOffset owner, std::uint16_t count) {
    context.initializer_->private_class = owner;
    context.initializer_->private_field_count = count;
  }
};
namespace {

std::variant<FunctionContext, ClassInitializerReadFailure> ResolveInitializer(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    ClassInitializerOccurrence initializer,
    const SendableModuleSlots* slots = nullptr) {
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
  if (!occurrence || !MatchesInitializerCreation(graph, initializer.method, parent.Method(), sites.At(*occurrence)))
    return ClassInitializerReadFailure{Error::kInput};
  auto resolved_context = CreationTreeContext::Resolve(file, header, index, lookup, roles, sites,
      *occurrence, parent.Identity(), CreationContextMode::kMethodBody);
  if (const auto* failure = std::get_if<CreationContextFailure>(&resolved_context))
    return ClassInitializerReadFailure{*failure};
  auto context = std::get<CreationTreeContext>(std::move(resolved_context));
  if (initializer.sendable_receiver && (!slots || !slots->Reads(context.Position())))
    initializer.sendable_receiver.reset();
  return ClassInitializerContextAccess::Make(std::move(context), initializer, parent.ModuleDomain());
}
std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadInitializer(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const ClassCreator& parent, std::variant<FunctionContext, ClassInitializerReadFailure> resolved, const RecordModuleContext* modules, InputCaptureMode mode,
    std::span<const analysis::PrivateFieldSite> fields = {},
    const ClassPrivateInstallation* installation = nullptr) {
  using Error = ClassInitializerError;
  if (const auto* failure = std::get_if<ClassInitializerReadFailure>(&resolved)) return *failure;
  auto context = std::get<FunctionContext>(std::move(resolved));
  const auto site = parent.Site(context);
  if (!site) return ClassInitializerReadFailure{Error::kInput};
  const auto* normal = parent.Normal();
  // The immutable slot-state ledger is keyed by allocation, so it is sound
  // for an immediate static call and for a later instance initialization.
  const auto entry = normal && !normal->input.InitializedModulesBefore(*site).Empty()
      ? std::optional<ParentModuleInput>{{normal->input, *site}} : std::nullopt;
  const auto inherited = parent.Phase() ? parent.Phase()->ModuleInputBefore(*site) : std::nullopt;
  auto loaded = ReadFunctionValues(file, header, index, context.Position(), context.Identity(),
      mode, modules, &context, entry ? &*entry : nullptr, FunctionBodyMode::kOriginal,
      inherited ? &*inherited : nullptr, nullptr, 0, fields, nullptr, installation);
  if (const auto* failure = std::get_if<FunctionFileFailure>(&loaded)) return ClassInitializerReadFailure{*failure};
  auto function = std::get<FileFunction>(std::move(loaded));
  if (entry || inherited) {
    const auto checked = entry ? VerifyInitializedModuleReads(entry->parent, *site, function.input)
        : VerifyInheritedModuleReads(inherited->slots, inherited->creator, inherited->pc,
            function.input.EntryModules(), function.input.InitializedModuleReads());
    if (const auto* error = std::get_if<FunctionInputError>(&checked))
      return ClassInitializerReadFailure{*error == FunctionInputError::kWorkLimit ? Error::kWorkLimit : Error::kInput};
  }
  return ClassInitializerFunction{std::move(context), std::move(function)};
}
}  // namespace

bool MatchesInitializerCreation(const analysis::ValueProgram& graph, analysis::OpId method,
    abc::EntityOffset creator, const analysis::FunctionCreationSite* site) {
  if (!site || site->creator != creator || method.value >= graph.ops.size()) return false;
  const auto& operation = graph.ops[method.value];
  const auto* creation = std::get_if<analysis::ValueFunctionCreation>(&operation.operation);
  if (!creation || operation.origin.value >= graph.origins.size()) return false;
  const auto& origin = graph.origins[operation.origin.value];
  const auto& indexed = site->creation;
  return site->pc == origin.original.value_or(origin.pc) && indexed.kind == creation->kind &&
      indexed.method == creation->method && indexed.length.value == creation->length &&
      indexed.home_object == creation->home_object && indexed.cache_slot == creation->cache_slot;
}

std::variant<FunctionContext, ClassInitializerReadFailure> ResolveClassInitializerContext(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    const ClassInitializerCall& call,
    const SendableClassStore* receiver, const SendableModuleSlots* slots) {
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
  ClassInitializerOccurrence occurrence{call.creation, call.method, ClassInitializerKind::kStatic, sendable_receiver};
  if (const auto* installation = parent.PrivateClassAt(call.creation);
      installation && installation->FieldWindow() && parent.PrivateProof()) {
    const auto& graph = parent.Graph();
    const auto& origin = graph.origins[graph.ops[call.creation.value].origin.value];
    occurrence.private_class = origin.original.value_or(origin.pc);
    occurrence.private_field_count = installation->FieldWindow()->fields;
  }
  return ResolveInitializer(file, header, index, lookup, roles, sites, parent, occurrence, slots);
}

std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadClassInitializerFunction(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    const ClassInitializerCall& call, const RecordModuleContext* modules,
    InputCaptureMode mode, const ClassPrivateInstallation* private_class) {
  auto resolved = ResolveClassInitializerContext(file, header, index, lookup, roles, sites, parent, call);
  auto* context = std::get_if<FunctionContext>(&resolved);
  if (!context || !private_class)
    return ReadInitializer(file, header, index, parent, std::move(resolved), modules, mode);
  auto bound = ReadClassPrivateFieldSites(parent, *context, *private_class);
  if (const auto* error = std::get_if<ClassInitializerError>(&bound)) return ClassInitializerReadFailure{*error};
  const auto& fields = std::get<ClassPrivateFieldSites>(bound);
  if (!fields.sites.empty())
    ClassInitializerContextAccess::PrivateFields(*context, fields.sites.front().field.creation,
                                                private_class->FieldWindow()->fields);
  auto initialized = ReadInitializer(file, header, index, parent, std::move(resolved), modules, mode, fields.sites);
  return initialized;
}

std::variant<FunctionContext, ClassInitializerReadFailure> ResolveClassInstanceInitializerContext(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    const ClassInstanceInitializer& instance,
    const ClassPrivateInstallation* private_class) {
  using Error = ClassInitializerError;
  const auto& graph = parent.Graph();
  const auto instances = InstanceInitializersAt(parent.Instances(), instance.creation);
  const auto found = std::lower_bound(instances.begin(), instances.end(), instance.method,
      [](const auto& item, auto method) { return item.method < method; });
  if (found == instances.end() || *found != instance)
    return ClassInitializerReadFailure{Error::kInput};
  ClassInitializerOccurrence occurrence{instance.creation, instance.method, ClassInitializerKind::kInstance};
  if (private_class) {
    if (!private_class->Matches(graph) || private_class->Creation() != instance.creation ||
        private_class->Store() != instance.store || !private_class->FieldWindow() ||
        !parent.PrivateProof())
      return ClassInitializerReadFailure{Error::kInput};
    const auto& origin = graph.origins[graph.ops[instance.creation.value].origin.value];
    occurrence.private_class = origin.original.value_or(origin.pc);
    occurrence.private_field_count = private_class->FieldWindow()->fields;
  }
  return ResolveInitializer(file, header, index, lookup, roles, sites, parent, occurrence);
}
std::variant<ClassInitializerFunction, ClassInitializerReadFailure> ReadClassInstanceInitializer(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites& sites, const ClassCreator& parent,
    const ClassInstanceInitializer& instance, const RecordModuleContext* modules,
    InputCaptureMode mode, const ClassPrivateInstallation* private_class) {
  auto resolved = ResolveClassInstanceInitializerContext(
      file, header, index, lookup, roles, sites, parent, instance, private_class);
  const auto* context = std::get_if<FunctionContext>(&resolved);
  if (!private_class || !context)
    return ReadInitializer(file, header, index, parent, std::move(resolved), modules, mode);
  auto bound = ReadClassPrivateFieldSites(parent, *context, *private_class);
  if (const auto* error = std::get_if<ClassInitializerError>(&bound)) return ClassInitializerReadFailure{*error};
  const auto& fields = std::get<ClassPrivateFieldSites>(bound);
  auto loaded = ReadInitializer(file, header, index, parent, std::move(resolved), modules, mode, fields.sites, private_class);
  return loaded;
}

bool DefinesStaticPrivateWindow(const analysis::PrivateNameWindow& window,
    std::span<const CapturedPrivateAccess> fields) {
  if (!window.fields || window.methods || window.instance_brand || fields.size() != window.fields) return false;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto& access = fields[i];
    if (i && (access.method != fields.front().method || access.pc <= fields[i - 1].pc)) return false;
    if (access.cell.depth.value || access.cell.slot.value != window.first.value + i ||
        access.receiver != PrivateReceiver::kEntryThis || access.action || access.method_load) return false;
  }
  return true;
}

namespace {
// A public-only instance initializer has no private target. Its class can
// still own a field window when the static initializer defines every slot.
// Bind that initializer to this exact creation and installation frame.
// The two bodies and their final joint declaration census remain mandatory.
bool StaticOwnsPrivateWindow(ClassCreator parent, const ClassPrivateInstallation& installation,
    const EnvironmentCleanup& proof) {
  using namespace analysis;
  const auto& window = *installation.FieldWindow();
  if (!parent.Normal()) return false;
  const auto calls = parent.Initializers();
  const auto event = installation.Installation();
  const auto call = std::ranges::upper_bound(calls, event, {}, &ClassInitializerCall::method);
  if (call == calls.end() || call->creation != installation.Creation()) return false;
  const auto& graph = parent.Graph();
  const auto* topology = parent.Environments();
  if (!topology || topology->revision != graph.revision || topology->cfg_revision != graph.cfg_revision ||
      topology->flow.renewal || topology->flow.demand || event.value >= topology->flow.before.size() ||
      call->method.value >= topology->flow.before.size() || call->method.value >= graph.ops.size()) return false;
  const auto& frame = topology->flow.before[event.value];
  if (!frame || !std::holds_alternative<EnvironmentId>(*frame) || frame != topology->flow.before[call->method.value])
    return false;
  const auto& method = graph.ops[call->method.value];
  if (event.value >= graph.ops.size() || method.origin.value >= graph.origins.size() || method.block != graph.ops[event.value].block) return false;
  const auto& origin = graph.origins[method.origin.value];
  const auto targets = proof.PrivateTargetsAt(origin.original.value_or(origin.pc));
  if (targets.size() != 1) return false;
  return DefinesStaticPrivateWindow(window, proof.PrivateAccessesFor(targets.front().method));
}

std::variant<ClassPrivateFieldSites, ClassInitializerError> BindClassPrivateFieldSites(
    const ClassPrivateFieldScope& scope, std::span<const CapturedPrivateAccess> accesses,
    bool initializer, bool require_definition) {
  using Error = ClassInitializerError;
  const auto& window = *scope.window;
  ClassPrivateFieldSites fields{{}, scope};
  fields.sites.reserve(accesses.size());
  bool defines = false;
  for (const auto& access : accesses) {
    if (access.cell.depth != scope.depth || access.cell.slot.value < window.first.value) continue;
    const auto ordinal = static_cast<std::uint16_t>(access.cell.slot.value - window.first.value);
    if (ordinal >= window.fields) {
      if (auto load = ResolvePrivateMethodLoad(window, scope.methods, access))
        fields.sites.push_back({access.pc, access.address,
            {scope.creator, scope.creation, load->address.slot.value, analysis::PrivateMemberKind::kInstanceMethod},
            analysis::PrivateFieldAction::kRead, load});
      continue;
    }
    // Only the actual initializer may define a new field on the entry receiver.
    // The lifter independently checks the original wire operands.
    const auto action = access.action.value_or(analysis::PrivateFieldAction::kDefine);
    if (action == analysis::PrivateFieldAction::kDefine) {
      if (!initializer || access.receiver != PrivateReceiver::kEntryThis) return Error::kInput;
      defines = true;
    }
    fields.sites.push_back({access.pc, access.address, {scope.creator, scope.creation, ordinal}, action});
  }
  // A methods-only class installs a receiver brand, not a field.
  // ProjectInstanceBrand independently checks its placement and owner.
  if (require_definition && !defines &&
      (window.fields || !window.instance_brand || !window.methods)) return Error::kInput;
  return fields;
}
}  // namespace

std::variant<ClassPrivateFieldSites, ClassInitializerError> ReadClassPrivateFieldSites(
    ClassCreator parent, const FunctionContext& context, const ClassPrivateInstallation& installation) {
  using namespace analysis;
  using Error = ClassInitializerError;
  try {
    if (!parent.PrivateProof()) return Error::kInput;
    const auto& graph = parent.Graph();
    if (!installation.FieldWindow() || !installation.Matches(graph) ||
        parent.Identity() != context.Identity()) return Error::kInput;
    const auto& install = graph.origins[graph.ops[installation.Installation().value].origin.value];
    const auto& proof = *parent.PrivateProof();
    const auto* site = proof.PrivateNamesAt(install.original.value_or(install.pc));
    if (!site) return Error::kInput;
    const auto creator = parent.Method();
    const auto& initializer = context.InitializerSite();
    abc::CodeOffset creation = site->class_site;
    CapturedDepth depth{};
    const auto instance = initializer && initializer->kind == ClassInitializerKind::kInstance;
    const auto accesses = proof.PrivateAccessesFor(context.Position());
    if (initializer) {
      const auto* occurrence = context.CreationSite();
      if (!occurrence || occurrence->creator != creator || initializer->creation != installation.Creation())
        return Error::kInput;
      creation = occurrence->pc;
      if (instance) {
        if (initializer->private_class != site->class_site || !site->retained_member ||
            occurrence->pc != site->retained_member->creation) return Error::kInput;
        depth = site->retained_member->class_depth;
      } else {
        // Resolve the static creation's private ancestor once. Height yields
        // the only possible distance; the ancestry query verifies identity.
        const auto* topology = ClassCreator{parent}.Environments();
        if (!topology || topology->revision != graph.revision || topology->cfg_revision != graph.cfg_revision ||
            topology->flow.renewal || topology->flow.demand ||
            initializer->method.value >= topology->flow.before.size() ||
            installation.Installation().value >= topology->flow.before.size()) {
          if (accesses.empty()) return ClassPrivateFieldSites{};
          return Error::kInput;
        }
        const auto& class_frame = topology->flow.before[installation.Installation().value];
        const auto& capture_frame = topology->flow.before[initializer->method.value];
        if (!class_frame || !capture_frame || !std::holds_alternative<EnvironmentId>(*class_frame)) {
          if (accesses.empty()) return ClassPrivateFieldSites{};
          return Error::kInput;
        }
        const auto& environments = topology->flow.environments;
        const auto klass = environments.Chain(*class_frame);
        const auto captured = environments.Chain(*capture_frame);
        if (!klass || !captured || klass->locals > captured->locals) return ClassPrivateFieldSites{};
        depth = CapturedDepth{captured->locals - klass->locals};
        const auto found = environments.AncestorAt(*capture_frame, depth);
        const auto* ancestor = std::get_if<EnvironmentRef>(&found);
        if (!ancestor || *ancestor != *class_frame) return ClassPrivateFieldSites{};
      }
    } else {
      const auto* member = context.ClassContext();
      if (!member) {
        if (accesses.empty()) return ClassPrivateFieldSites{};
        return Error::kInput;
      }
      if (const auto* method = member->TemplateSite()) {
        const auto* table = installation.Templates();
        if (!table || method->installation != site->installation || method->creation != site->creation ||
            method->ordinal >= table->methods.size()) return Error::kInput;
        // Installed tables are dense. A target shared across occurrences
        // cannot substitute another slot, frame or captured environment.
        const auto& signature = table->methods[method->ordinal];
        if (signature.target != context.Position() || signature.ordinal != method->ordinal ||
            signature.slot != method->slot || signature.kind != method->kind ||
            signature.placement != method->placement || signature.length != method->length ||
            signature.frame != context.Frame() ||
            (signature.function == abc::FunctionKind::kAsync) != (context.Callable() == CallableKind::kAsyncMethod))
          return Error::kInput;
        creation = method->installation;
      } else if (const auto* defined = member->DefinedMember()) {
        const auto* live = std::get_if<LiveClassMember>(&defined->definition);
        if (!live || !live->private_depth) return ClassPrivateFieldSites{};
        creation = defined->function.pc;
        depth = *live->private_depth;
      }
      if (member->PrivateFieldOwner() != std::pair{creator, site->class_site}) {
        if (accesses.empty()) return ClassPrivateFieldSites{};
        return Error::kInput;
      }
    }
    const bool public_instance = instance && accesses.empty() && StaticOwnsPrivateWindow(parent, installation, proof);
    if (!accesses.empty() || (instance && !public_instance)) {
      const auto targets = proof.PrivateTargetsAt(creation);
      if (!std::ranges::binary_search(targets, context.Position(), [&](auto left, auto right) {
            return left < right;
          }, &PrivateCaptureTarget::method)) return Error::kInput;
    }
    ClassPrivateFieldScope scope{&proof, &*installation.FieldWindow(), creator, site->class_site, depth};
    if (const auto* table = installation.Templates()) scope.methods = table->methods;
    return BindClassPrivateFieldSites(scope, accesses, initializer.has_value(), instance && !public_instance);
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<ClassPrivateFieldSites, ClassInitializerError> ReadCapturedPrivateFieldSites(
    const ClassPrivateFieldScope& scope, abc::MethodPosition target) {
  using Error = ClassInitializerError;
  try {
    return BindClassPrivateFieldSites(scope, scope.proof->PrivateAccessesFor(target), false, false);
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

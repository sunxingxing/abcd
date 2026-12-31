// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/skipped_branches.h"
#include "array_pattern_normalize.h"
#include "phased_function_file.h"
#include "private_method_load.h"
#include "function_file.h"
#include "frame_entry.h"
#include "derived_frame.h"
#include "../analysis/semantic_operation.h"
#include "abcd/abc/method_target.h"
#include "abcd/abc/string_entity.h"
#include <set>
#include "stable_frame_children.h"
#include "shared_catch_entry.h"
#include "abcd/source/method_context.h"
#include "phased_creations.h"
#include "class_self_order.h"
#include "class_creator.h"
#include "abcd/analysis/module_initialization.h"
#include "concurrent_async.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "module_aliases.h"
#include "abcd/analysis/exception_flow.h"
#include "abcd/analysis/exception_modules.h"
#include "abcd/analysis/hole_guard.h"
#include "generator_completion.h"

namespace abcd::source {
struct FilePhasedFunction::Storage {
  abc::MethodBody body;
  std::optional<abc::MethodBody> original;
  PhasedBody phases;
  std::shared_ptr<const PhasedParameterDefaults> parameter_defaults;
  analysis::ExceptionLocals locals;
  analysis::GuardedReads guarded;
  GuardedStores guarded_stores;
  std::vector<analysis::InstructionId> children;
  InputCaptureMode mode;
  std::vector<CaptureUse> captures;
  std::vector<InputCaptureAccess> accesses;
  FunctionOccurrence owner;
  ModuleSlotSet entry_modules;
  std::vector<InputModuleRead> module_reads;
  abc::EntityOffset record;
  // Class self-store order certified by the family reader for this creator.
  std::optional<ClassSelfOrder> self_order;
  std::optional<SendableModuleInitialization> sendable_initialization{};
  std::vector<std::shared_ptr<ClassSelfDeferred>> class_self;
  // Module slots initialized before each creation (entry set plus this
  // function's own completed stores), keyed by flow instruction.
  std::vector<analysis::ModuleStateSnapshot> module_creations;
  bool concurrent_projection = false;
  bool ark_async_generator_return = false;
  bool approximate_async_prelude = false;
  bool approximate_resume = false;
  std::vector<abc::CodeOffset> assumed_parent_reads;
  std::optional<abc::CodeOffset> repeated_receiver_frame;
  bool approximate_rest_close = false;
  struct CaptureGap {
    PhasedCaptureGap site;
    std::shared_ptr<const PhasedOmissionRefusal> original_refusal;
  };
  std::unique_ptr<const CaptureGap> capture_gap;
  std::vector<CaptureUse> retained_captures{};
  std::unique_ptr<const DerivedFramePlan> derived_frame{};
};
FilePhasedFunction::FilePhasedFunction(std::unique_ptr<Storage> storage) : storage_(std::move(storage)) {}
FilePhasedFunction::FilePhasedFunction(FilePhasedFunction&&) noexcept = default;
FilePhasedFunction& FilePhasedFunction::operator=(FilePhasedFunction&&) noexcept = default;
FilePhasedFunction::~FilePhasedFunction() = default;
std::variant<std::uint64_t, ExceptionControlError> FilePhasedFunction::RetryLexicalScope(
    LexicalScopeDemand scope) {
  auto result = storage_->phases.RetryLexicalScope(Body(), scope);
  return result;
}
std::variant<std::uint64_t, ForOfPlacementFailure> FilePhasedFunction::RetryIteratorContinuation(
    const TreeCensusFailure& census) {
  auto result = storage_->phases.RetryIteratorContinuation(Body(), census);
  return result;
}
const abc::MethodBody& FilePhasedFunction::Body() const {
  if (const auto source = storage_->phases.ForOfInput()) return source->body;
  return storage_->body;
}
const DerivedFramePlan* FilePhasedFunction::DerivedFrame() const { return storage_->derived_frame.get(); }
const abc::MethodBody& FilePhasedFunction::OriginalBody() const {
  return storage_->original ? *storage_->original : Body();
}
const PhasedCaptureGap* FilePhasedFunction::CaptureGap() const {
  return storage_->capture_gap ? &storage_->capture_gap->site : nullptr;
}
std::shared_ptr<const PhasedOmissionRefusal> FilePhasedFunction::OmissionRefusal() const {
  if (storage_->capture_gap && storage_->capture_gap->original_refusal)
    return storage_->capture_gap->original_refusal;
  return storage_->phases.OmissionRefusal();
}
void FilePhasedFunction::RecordCloseSlotRange(FrameSlotRangeEvidence range) {
  storage_->phases.RecordCloseSlotRange(range);
}
std::span<const analysis::SemanticInstruction> FilePhasedFunction::ConcurrentProjection() const {
  if (!storage_->concurrent_projection) return {};
  return storage_->phases.TreeInput(Body()).input.flow.instructions;
}
ExceptionTreeInput FilePhasedFunction::TreeInput() const {
  auto input = Phases().TreeInput(Body());
  input.ark_async_generator_return = storage_->ark_async_generator_return;
  input.approximate_async_prelude = storage_->approximate_async_prelude;
  input.approximate_resume = storage_->approximate_resume;
  input.assumed_parent_reads = storage_->assumed_parent_reads;
  input.repeated_receiver_frame = storage_->repeated_receiver_frame;
  input.approximate_rest_close = storage_->approximate_rest_close;
  return input;
}
const PhasedBody& FilePhasedFunction::Phases() const { return storage_->phases; }
std::shared_ptr<const PhasedParameterDefaults> FilePhasedFunction::ParameterDefaults() const { return storage_->parameter_defaults; }
const analysis::ExceptionLocals& FilePhasedFunction::Locals() const { return storage_->locals; }
const SendableModuleInitialization* FilePhasedFunction::SendableInitialization() const {
  return storage_->sendable_initialization ? &*storage_->sendable_initialization : nullptr;
}
std::variant<std::uint64_t, ModulePrefixError> FilePhasedFunction::QualifyCapturePrefixes(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const abc::MethodInfo& method,
    const RecordModuleContext* modules) {
  auto built = BuildPhasedCapturePrefixes(file, header, index, lookup, method, modules, *this);
  if (const auto* error = std::get_if<ModulePrefixError>(&built)) return *error;
  auto proof = std::get<PhasedCapturePrefixes>(std::move(built));
  auto& plan = storage_->locals.plan;
  using Prefixes = decltype(proof.initializations);
  storage_->sendable_initialization = std::move(proof.sendable);
  plan.module_prefix_initializations = proof.module_publications ? std::move(proof.initializations) : Prefixes{};
  plan.unexposed_initializations = proof.module_publications ? Prefixes{} : std::move(proof.initializations);
  return std::uint64_t{0};
}
std::span<const CaptureUse> FilePhasedFunction::RetainedCaptures() const {
  return storage_->retained_captures;
}
void FilePhasedFunction::QualifyLocalFrameCaptures(
    const ClassCreator& creator, analysis::OpId creation) {
  const auto frame = Phases().ConditionalBindingJoin();
  if (!frame || !frame->frame_reads || !creator.CaptureChainAt(creation)) return;
  const auto& enclosing = creator.Environments()->flow;
  const auto& graph = Phases().Graph();
  const auto& raw = Phases().TreeInput(Body()).input.flow;
  const auto* cells = Phases().Cells();
  const auto& guards = GuardedReads();
  if (!cells || guards.revision != graph.revision || guards.cfg_revision != graph.cfg_revision) return;
  const auto& reads = frame->frame_reads->reads;
  std::vector<CaptureUse> captures;
  for (const auto& read : reads) {
    const auto& alternate = read.alternate;
    const auto* depth = std::get_if<analysis::CapturedDepth>(&alternate.storage.environment);
    if (!depth) continue;
    const IncomingCell incoming{*depth, alternate.storage.slot};
    if (FindCell(*cells, incoming)) continue;
    const auto binding = enclosing.environments.ResolveCapture(
        *enclosing.before[creation.value], incoming.depth, incoming.slot);
    const auto* local = std::get_if<analysis::LexicalBinding>(&binding);
    // A representative can read past the directly proved creator chain.
    // Preserve the checked partial route until that ancestor is available.
    if (!local || !std::holds_alternative<analysis::EnvironmentId>(local->environment) ||
        alternate.allocation || read.observation.value >= raw.nodes.size()) return;
    const auto& point = raw.nodes[read.observation.value];
    if (point.phase != analysis::ExceptionPhase::kBefore ||
        point.instruction.value >= graph.input.sites.size()) return;
    const auto op = graph.input.sites[point.instruction.value];
    if (!op || op->value >= graph.ops.size() ||
        !std::holds_alternative<analysis::ValueLexicalLoad>(graph.ops[op->value].operation)) return;
    const auto guard = std::ranges::lower_bound(guards.reads, *op, {}, &analysis::GuardedRead::read);
    const auto domain = guard != guards.reads.end() && guard->read == *op
        ? analysis::CaptureDomain::kGuarded : analysis::CaptureDomain::kLanguage;
    const auto& origin = graph.origins[graph.ops[op->value].origin.value];
    if (captures.empty()) captures.reserve(reads.size());
    captures.push_back({{incoming.depth, incoming.slot}, domain,
        CaptureOrigin{Phases().Target(), origin.original.value_or(origin.pc), origin.pc}});
  }
  if (storage_->retained_captures.empty())
    storage_->retained_captures = std::move(captures);
  else
    storage_->retained_captures.insert(storage_->retained_captures.end(),
        captures.begin(), captures.end());
}
const analysis::GuardedReads& FilePhasedFunction::GuardedReads() const { return storage_->guarded; }
const GuardedStores& FilePhasedFunction::GuardedWrites() const { return storage_->guarded_stores; }
std::span<const analysis::InstructionId> FilePhasedFunction::Children() const { return storage_->children; }
InputCaptureMode FilePhasedFunction::Mode() const { return storage_->mode; }
std::span<const CaptureUse> FilePhasedFunction::Captures() const { return storage_->captures; }
std::span<const InputCaptureAccess> FilePhasedFunction::CaptureAccesses() const { return storage_->accesses; }
bool FilePhasedFunction::MatchesOwner(const FunctionContext& context) const {
  return storage_->phases.Identity() == context.Identity() && storage_->phases.Target() == context.Target() &&
      storage_->owner == context.Occurrence();
}
analysis::ModuleDomain FilePhasedFunction::ModuleDomain() const { return storage_->owner.module_domain; }
std::optional<SendableDirective> FilePhasedFunction::SendableFunction() const {
  return storage_->owner.SendableFunction(storage_->phases.Target());
}
std::span<const InputModuleRead> FilePhasedFunction::InitializedModuleReads() const { return storage_->module_reads; }
const ModuleSlotSet& FilePhasedFunction::EntryModules() const { return storage_->entry_modules; }
const ModuleSlotSet& FilePhasedFunction::InitializedModulesBefore(analysis::InstructionId creation) const {
  const auto& states = storage_->module_creations;
  const auto found = std::lower_bound(states.begin(), states.end(), creation,
      [](const auto& state, auto site) { return state.instruction < site; });
  return found != states.end() && found->instruction == creation ? found->slots : storage_->entry_modules;
}
std::optional<InheritedModuleInput> FilePhasedFunction::ModuleInputBefore(analysis::InstructionId creation) const {
  const auto& instructions = Phases().TreeInput(Body()).input.flow.instructions;
  if (creation.value >= instructions.size()) return {};
  const auto& slots = InitializedModulesBefore(creation);
  if (slots.Empty()) return {};
  const auto& instruction = instructions[creation.value];
  return InheritedModuleInput{slots, Phases().Identity(), Record(), Phases().Target(),
                              instruction.origin.value_or(instruction.pc)};
}
std::span<const std::shared_ptr<ClassSelfDeferred>> FilePhasedFunction::ClassSelf() const {
  return storage_->class_self;
}
std::vector<std::shared_ptr<ClassSelfDeferred>>& FilePhasedFunction::ClassSelf() {
  return storage_->class_self;
}
const ClassSelfOrder* FilePhasedFunction::SelfOrder() const {
  return storage_->self_order ? &*storage_->self_order : nullptr;
}
void FilePhasedFunction::SetSelfOrder(ClassSelfOrder order) { storage_->self_order.emplace(std::move(order)); }
bool FilePhasedFunction::MatchesModuleCreation(const FunctionInput& parent, analysis::InstructionId creation) const {
  const auto& owner = storage_->owner;
  if (Phases().Identity() != parent.Identity() || Record() != parent.Record() || owner.creator != parent.Method() ||
      creation.value >= parent.Input().instructions.size() || creation.value >= parent.Proof().environments.before.size() ||
      !parent.Proof().environments.before[creation.value]) return false;
  return owner.MatchesCreation(parent.Input().instructions[creation.value]);
}
bool FilePhasedFunction::IsModuleEntry() const {
  const auto* entry = std::get_if<RecordEntryKind>(&storage_->owner.creation);
  return entry && IsModuleKind(*entry);
}
abc::EntityOffset FilePhasedFunction::Record() const { return storage_->record; }
namespace {
using Error = PhasedFileError;
void Require(bool ok, Error error) { if (!ok) throw PhasedFileFailure{error}; }
template<class T, class... E> T Take(std::variant<T, E...> result) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  std::visit([](const auto& error) {
    using Result = std::decay_t<decltype(error)>;
    if constexpr (!std::is_same_v<T, Result> &&
                  !std::is_same_v<std::shared_ptr<PhasedParameterPrelude>, Result>)
      throw PhasedFileFailure{error};
  }, result);
  throw PhasedFileFailure{Error::kIdentity};
}

std::unique_ptr<DerivedFramePlan> PrepareDerivedFrame(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const abc::MethodInfo& method, const abc::MethodBody& raw,
    const abc::FrameLayout& frame) {
  auto proof = analysis::AnalyzeActivations(raw, frame, header.profile);
  if (!proof || !proof->may_repeat || proof->first_only.empty()) return {};
  auto plan = std::make_unique<DerivedFramePlan>();
  std::set<abc::MethodPosition> seen;
  for (const auto pc : proof->requires_read_only_child) {
    const auto site = std::ranges::lower_bound(raw.instructions, pc, {}, &abc::BodyInstruction::offset);
    if (site == raw.instructions.end() || site->offset != pc) return {};
    const auto lifted = analysis::LiftSemanticInstruction(*site, header.profile, frame.registers);
    const auto* op = std::get_if<analysis::SemanticInstruction>(&lifted);
    if (!op) return {};
    const auto* create = std::get_if<analysis::FunctionCreation>(&op->operation);
    if (!create || create->kind != analysis::CreationKind::kFunction) return {};
    const auto result = abc::ResolveMethodTarget(file, header, index, lookup, method.offset, create->method);
    const auto* target = std::get_if<abc::MethodTarget>(&result);
    if (!target || target->attributes.sendable || target->attributes.kind != abc::FunctionKind::kArrow ||
        !seen.insert(target->position).second) return {};
    const auto& child = index.methods[target->position.value];
    if (child.owner_offset != method.owner_offset || child.offset == method.offset || !child.code) return {};
    const auto call = Take<abc::CallType>(abc::ReadCallType(file, header, index, child.annotations));
    const auto layout = Take<abc::FrameLayout>(abc::BuildFrameLayout(child.code->registers,
        child.code->arguments, abc::DecodeCallFlags(call.value)));
    const auto body = Take<abc::MethodBody>(abc::DecodeMethodBody(file, header.profile, *child.code));
    auto reads = analysis::ReadOnlyActivationLeaf(body, layout, header.profile);
    if (!reads) return {};
    for (const auto slot : reads->global_names) {
      const auto ref = Take<abc::PoolReference>(abc::ResolvePoolReference(
          file, header, index, child.offset, slot, abc::PoolEntityKind::kString));
      const auto name = Take<abc::EncodedStringView>(abc::ReadEncodedStringEntity(file, header, ref.offset));
      if (name.text == "eval") return {};
    }
    plan->children.push_back({pc, child.offset, std::move(*reads)});
  }
  plan->proof = std::move(*proof);
  return plan;
}
}  // namespace
std::variant<FilePhasedFunction, PhasedFileFailure> FilePhasedFunction::Read(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const FunctionContext& context, const PhasedModuleBinding* modules,
    InputCaptureMode mode, const ParentModuleInput* parent_modules, const InheritedModuleInput* inherited,
    analysis::EnvironmentCarryMode carry, IteratorSurface iterator_surface, LexicalBindingMode lexical_bindings,
    const SendableModuleSlots* sendable_slots, analysis::EntryFrameCount entry_frames,
    std::uint32_t instruction_count_hint, std::span<const analysis::PrivateFieldSite> private_fields,
    const ClassPrivateInstallation* private_class, const abc::MethodLookup* lookup, bool private_creator) {
  try {

    constexpr auto release = []<class T>(std::vector<T>& items) { std::vector<T>{}.swap(items); };
    const auto& identity = context.Identity();
    Require(IsSourceContract(identity.contract) && identity.profile == header.profile && identity.abc_version == header.version &&
        identity.file_size == header.file_size, Error::kIdentity);
    Require(file.Size() == header.file_size && !file.CheckReadConsistency(), Error::kChanged);
    const auto position = context.Position().value;
    Require(position < index.methods.size() && index.methods[position].offset == context.Target() &&
        index.methods[position].code.has_value(), Error::kMethod);
    const auto& method = index.methods[position];
    Require(!sendable_slots || (sendable_slots->identity == identity &&
        sendable_slots->record == method.owner_offset && sendable_slots->count &&
        modules && !context.IsModuleEntry()),
        Error::kIdentity);
    if (const auto& initializer = context.InitializerSite(); initializer && initializer->sendable_receiver)
      Require(sendable_slots && sendable_slots->class_storage && initializer->kind == ClassInitializerKind::kStatic &&
          initializer->sendable_receiver->value < sendable_slots->count, Error::kIdentity);
    const analysis::SendableSlotInputs slot_inputs{
        sendable_slots && sendable_slots->class_storage ? std::optional{sendable_slots->count} : std::nullopt,
        {},
        sendable_slots && sendable_slots->readers ? std::span(sendable_slots->readers->initialized_functions) :
            std::span<const analysis::LexicalSlot>{}};
    if (modules) {
      // One reader/binder transaction. A descriptor from another file or
      // metadata snapshot must not smuggle unrelated module aliases into it.
      Require(&modules->file == &file && &modules->header == &header && &modules->index == &index &&
          modules->record.record() == method.owner_offset, Error::kIdentity);
    }
    const auto call = Take<abc::CallType>(abc::ReadCallType(file, header, index, method.annotations));
    const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(call.value)));
    Require(frame == context.Frame(), Error::kFrame);
    auto body = Take<abc::MethodBody>(abc::DecodeMethodBody(file, header.profile, *method.code, instruction_count_hint));
    analysis::ProjectSkippedBranches(body, frame.locals, frame.registers);
    if (private_class) {
      if (auto error = ProjectInstanceBrand(body, header.profile, frame, context, *private_class)) {
        if (*error == PrivateFieldInitializationError::kResourceLimit) throw PhasedFileFailure{Error::kResourceLimit};
        if (*error == PrivateFieldInitializationError::kWorkLimit) throw PhasedFileFailure{Error::kWorkLimit};
        throw PhasedFileFailure{Error::kInitializer};
      }
    }
    Require(ProjectPrivateMethodLoads(body, &context, private_fields) == TemplateProjection::kApplied, Error::kIdentity);
    std::optional<abc::MethodBody> original;
    std::vector<abc::CodeOffset> source_pcs;
    std::vector<analysis::AwaitSite> awaits;
    std::vector<analysis::YieldSite> yields;
    bool concurrent_projection = false;
    std::optional<abc::CodeOffset> generator_invocation_end;
    PhasedSignatureInput signature;
    bool generator_parameter_writes = false;
    bool ark_async_generator_return = false;
    bool approximate_async_prelude = false;
    bool approximate_resume = false;
    std::vector<abc::CodeOffset> assumed_parent_reads;
    const auto* class_method = context.ClassContext();
    if (private_class && class_method && class_method->Constructor()) {
      const auto* initializer = private_class->ConstructorInitializer(method.offset);
      const auto slot = class_method->InstanceInitializer();
      Require(initializer && slot, Error::kInitializer);
      const auto projected = ProjectPrivateInstanceInitialization(body, frame, *initializer,
          context.Callable(), *slot, header.profile);
      if (const auto* error = std::get_if<InstanceInitializationError>(&projected)) {
        throw *error == InstanceInitializationError::kResourceLimit ? Error::kResourceLimit :
            *error == InstanceInitializationError::kWorkLimit ? Error::kWorkLimit : Error::kInitializer;
      }
    }
    if (!private_class && class_method && class_method->Constructor() &&
        context.Callable() == CallableKind::kBaseConstructor && class_method->InstanceInitializer() &&
        identity.contract == SourceContract::kLanguageSourceV10) {
      const auto projected = ProjectInstanceInitialization(body, frame, *class_method->InstanceInitializer(), header.profile);
      if (const auto* error = std::get_if<InstanceInitializationError>(&projected)) {
        throw *error == InstanceInitializationError::kResourceLimit ? Error::kResourceLimit :
            *error == InstanceInitializationError::kWorkLimit ? Error::kWorkLimit : Error::kInitializer;
      }
    }
    const bool native_generator = IsGeneratorCallable(context.Callable());
    // A class buffer's ordinary function remains an ordinary public callable.
    // Its explicitly allocated generator can be normalized independently.
    const bool raw_generator = class_method && class_method->MayHavePrivateGeneratorBody() &&
        !body.tries.empty() && HasRawGeneratorCreation(body);
    if (native_generator || raw_generator) {
      const GeneratorNames names{file, header, index, method.offset, lookup};
      auto normalization = NormalizeGenerator(body, frame, header.profile,
          kSourceResourceFailures, &names,
          context.Callable() == CallableKind::kAsyncGenerator ? GeneratorExecution::kAsynchronous : GeneratorExecution::kSynchronous,
          raw_generator ? GeneratorEntry::kOrdinaryMethod : GeneratorEntry::kNativeFormals,
          ExternalExceptionNoHole(context.Identity().contract));
      if (const auto* error = std::get_if<GeneratorCompletionFailure>(&normalization)) {
        // Preserve the existing typed omission for raw protocols whose entry
        // or continuation has not been proved. Resource failures stay errors.
        if (native_generator || error->kind != FunctionEmitError::kKind) throw PhasedFileFailure{*error};
      } else {
        if (const auto* error = std::get_if<abc::MetadataError>(&normalization)) throw PhasedFileFailure{*error};
        auto normalized = std::get<GeneratorBody>(std::move(normalization));
        if (native_generator) signature.generator_creation = normalized.creation;
        if (raw_generator || normalized.requires_formal_projection) generator_invocation_end = normalized.creation;
        generator_parameter_writes = normalized.writes_parameters;
        ark_async_generator_return = normalized.ark_explicit_return;
        source_pcs = std::move(normalized.source_pcs); yields = std::move(normalized.yields); awaits = std::move(normalized.awaits);
        original.emplace(std::move(body)); body = std::move(normalized.body);
      }
    } else if (IsAsyncCallable(context.Callable())) {
      AsyncCompletion completion = FunctionEmitError::kKind;
      if (context.Concurrent()) {
        auto projected = NormalizeConcurrentAsync(body, frame, header.profile,
            identity.contract == SourceContract::kLanguageSourceV10 ? &approximate_async_prelude : nullptr);
        if (auto* failure = std::get_if<ConcurrentFailure>(&projected)) {
          failure->method = method.offset; failure->record = context.Concurrent()->location.record;
          throw PhasedFileFailure{*failure};
        }
        if (auto* failure = std::get_if<AsyncCompletionFailure>(&projected)) {
          failure->async.location.method = method.offset; throw PhasedFileFailure{*failure};
        }
        auto normalized = std::get<ConcurrentAsyncBody>(std::move(projected));
        concurrent_projection = true;
        // The concurrent route's notification proof and its intermediate
        // body die in the normalizer. Only its result lives across this scope.
        source_pcs = std::move(normalized.origins); awaits = std::move(normalized.awaits);
        completion = std::move(normalized.body);
      } else completion = ProveAsyncCompletion(body, frame, &source_pcs, &awaits,
          header.profile, ResourceFailureScope::kExcluded,
          context.IsModuleEntry() ? AsyncEntry::kModule : AsyncEntry::kFunction,
          identity.contract == SourceContract::kLanguageSourceV10 ? &approximate_async_prelude : nullptr,
          identity.contract == SourceContract::kLanguageSourceV10 ? &approximate_resume : nullptr);
      if (auto* failure = std::get_if<AsyncCompletionFailure>(&completion)) {
        failure->async.location.method = method.offset;
        throw PhasedFileFailure{*failure};
      }
      auto normalized = std::get<abc::MethodBody>(std::move(completion));
      original.emplace(std::move(body)); body = std::move(normalized);
    }
    // Folding compacts WORKING byte offsets; source_pcs keeps immutable original
    // coordinates. Compose every surviving await/yield stream unconditionally,
    // including concurrent async. Origin resume/RETURN-route PCs stay original.
    std::vector<analysis::PatternSite> patterns;
    bool approximate_rest_close = false;
    std::optional<ArrayRestStoreGap> rest_store_gap;
    {
      const GeneratorNames names{file, header, index, method.offset};
      // Exact host operations preserve physical Step dispatch. Only the
      // language-source contract can report a native close approximation.
      const auto rest_close = iterator_surface.ForMethod(context.Target()) == IteratorSurface::kNative &&
          identity.contract == SourceContract::kLanguageSourceV10
          ? RestClosePolicy::kAllowApproximate : RestClosePolicy::kExact;
      auto folded = NormalizeArrayPatterns(body, source_pcs, frame, names, &rest_store_gap, rest_close);
      if (const auto* error = std::get_if<abc::MetadataError>(&folded)) throw PhasedFileFailure{*error};
      // A physical replay must retain the iterator instructions even when
      // they match a destructuring prefix. Keep the rest-store evidence:
      // it governs whether the original close protocol can be represented.
      auto* normalized = iterator_surface.ForMethod(context.Target()) == IteratorSurface::kReplay
          ? nullptr : std::get_if<ArrayPatternBody>(&folded);
      approximate_rest_close = normalized && normalized->approximate_rest_close;
      // The remapper borrows both live bodies; include all returned arenas in
      // the live grant before allocating its verification scratch. Without a
      // fold both sides borrow the original working body and its coordinates.
      const auto& after = normalized ? normalized->body : body;
      const auto& after_origins = normalized ? normalized->source_pcs : source_pcs;
      const auto folds = normalized ? std::span<const FoldRange>(normalized->folds) : std::span<const FoldRange>{};
      const ProtocolRebaseInput relocation{body, after, source_pcs,
          after_origins, folds, awaits, yields, header.profile};
      // File-stage limits follow the existing generic quota convention;
      // semantic relocation refusals retain their own domain and exact value.
      const auto rebase_error = [](ProtocolRebaseError error) -> PhasedFileFailure {
        switch (error) {
          case ProtocolRebaseError::kResourceLimit: return Error::kResourceLimit;
          case ProtocolRebaseError::kWorkLimit: return Error::kWorkLimit;
          case ProtocolRebaseError::kInput:
          case ProtocolRebaseError::kAnchor:
          case ProtocolRebaseError::kCollision:
          case ProtocolRebaseError::kDispatch: return error;
        }
        return error;
      };
      auto remapped = RebaseProtocols(relocation);
      if (const auto* error = std::get_if<ProtocolRebaseError>(&remapped)) throw rebase_error(*error);
      auto protocols = std::get<RebasedProtocols>(std::move(remapped));
      const auto checked = VerifyRebasedProtocols(relocation, protocols);
      if (const auto* error = std::get_if<ProtocolRebaseError>(&checked)) throw rebase_error(*error);
      awaits = std::move(protocols.awaits); yields = std::move(protocols.yields);
      if (normalized) {
        concurrent_projection = false;
        source_pcs = std::move(normalized->source_pcs);
        if (!original) original.emplace(std::move(body));
        body = std::move(normalized->body); patterns = std::move(normalized->sites);
      }
    }
    Require(mode == InputCaptureMode::kClosed || mode == InputCaptureMode::kConditional, Error::kIdentity);
    ModuleSlotSet entry_modules;
    std::vector<analysis::LanguageLoadFact> initialized;
    std::vector<InputModuleRead> module_reads;
    Require(!(parent_modules && inherited), Error::kIdentity);
    if (inherited) {
      Require(mode == InputCaptureMode::kConditional && inherited->Matches(context, method.owner_offset), Error::kIdentity);
      entry_modules = inherited->slots;
    }
    if (parent_modules || inherited) {
      if (parent_modules) {
        Require(mode == InputCaptureMode::kConditional &&
            parent_modules->parent.IsCreatorOf(context, method.owner_offset, parent_modules->creation), Error::kIdentity);
        entry_modules = parent_modules->parent.InitializedModulesBefore(parent_modules->creation);
      }
      std::size_t count = 0;
      const auto candidate = [&](std::size_t i) {
        const auto lifted = analysis::LiftModuleLoad(body.instructions[i].decoded);
        const auto* load = std::get_if<analysis::ModuleLoad>(&lifted);
        if (!load || load->space != analysis::ModuleSpace::kLocal || !entry_modules.Contains(load->slot))
          return std::optional<analysis::ModuleSlot>{};
        if (analysis::GuardedAfterCopies(i, body.instructions.size(),
            [&](std::size_t k) {
              const auto copy = analysis::LiftScalarInstruction(body.instructions[k].decoded, frame.registers);
              return analysis::AccumulatorCopy(std::get_if<analysis::ScalarAssignment>(&copy));
            },
            [&](std::size_t k) {
              const auto guard = analysis::LiftHoleInstruction(body.instructions[k].decoded, frame.registers);
              return analysis::AccumulatorGuard(std::get_if<analysis::HoleGuard>(&guard));
            }))
          return std::optional<analysis::ModuleSlot>{};
        return std::optional{load->slot};
      };
      for (std::size_t i = 0; i < body.instructions.size(); ++i) {count += candidate(i).has_value();}
      initialized.reserve(count);
      module_reads.reserve(count);
      for (std::size_t i = 0; i < body.instructions.size(); ++i) {
        const auto slot = candidate(i); if (!slot) continue;
        const analysis::InstructionId site{static_cast<std::uint32_t>(i)};
        initialized.push_back({site});
        if (inherited) { module_reads.push_back({site, *slot, inherited->creator, inherited->pc, std::nullopt}); continue; }
        module_reads.push_back({site, *slot, parent_modules->parent.Method(),
            parent_modules->parent.Input().instructions[parent_modules->creation.value].pc,
            parent_modules->parent.ModuleStoreBefore(*slot, parent_modules->creation)});
      }
    }
    // File families retain the same Language-write premise in Locals below;
    // VerifyFamilyWrites must discharge every descendant store. The lower-level
    // standalone builder keeps Unknown, and no cell read becomes a snapshot.
    std::optional<RetainedPrivateNames> retained;
    if (private_creator && lookup && source_pcs.empty()) {
      retained = PrepareRetainedPrivateNames(file, header, index, *lookup, method, body, frame);
      if (retained) signature.installations = retained->sites;
    }
    auto lexical_allocations = analysis::LexicalAllocationFailures::kObservable;
    const auto build_once = [&](bool allow_caller_cleanup, bool prepare_parameter_prelude,
                                ConstructorReturnRetry* returns) {
      return PhasedBody::Build(context, body, modules,
          mode == InputCaptureMode::kConditional ? analysis::CapturedValues::kLanguage : analysis::CapturedValues::kReject,
          analysis::ClosureWrites::kLanguage, awaits, source_pcs, yields, initialized, &entry_modules, patterns,
          carry, iterator_surface, lexical_bindings, slot_inputs, entry_frames, generator_invocation_end,
          private_fields, allow_caller_cleanup, prepare_parameter_prelude, returns,
          rest_store_gap ? &*rest_store_gap : nullptr, lexical_allocations, signature);
    };
    const auto build_phases = [&](bool allow_caller_cleanup, bool prepare_parameter_prelude = false,
                                  ConstructorReturnRetry* returns = nullptr) {
      auto analyzed = build_once(allow_caller_cleanup, prepare_parameter_prelude, returns);
      const auto* failure = std::get_if<PhasedInputFailure>(&analyzed);
      if (kSourceResourceFailures != ResourceFailureScope::kExcluded || returns ||
          lexical_allocations != analysis::LexicalAllocationFailures::kObservable)
        return analyzed;
      // A lexical allocation can introduce a handler input before a local
      // has a committed store. This can fail value construction before
      // VerifyExceptionInputs can report the resource-only reachability.
      const auto* stage = std::get_if<PhasedMethodError>(&analyzed);
      const bool value_gap = stage && *stage == PhasedMethodError::kValues &&
          !body.tries.empty() && std::ranges::any_of(body.instructions, [](const auto& instruction) {
            using Op = abc::Opcode;
            const auto op = instruction.decoded.opcode;
            return op == Op::kNEWLEXENV_IMM8 || op == Op::kNEWLEXENVWITHNAME_IMM8_ID16 ||
                op == Op::kWIDE_NEWLEXENV_PREF_IMM16 || op == Op::kWIDE_NEWLEXENVWITHNAME_PREF_IMM16_ID16;
          });
      if (!value_gap && (!failure || failure->cause.kind != analysis::ExceptionInputError::kResourceReachability))
        return analyzed;

      // The failed graph and its SSA have been released. Rebuild them
      // together under the resource premise already used by renewal.
      lexical_allocations = analysis::LexicalAllocationFailures::kExcluded;
      auto replay = build_once(allow_caller_cleanup, prepare_parameter_prelude, nullptr);
      if (std::holds_alternative<PhasedBody>(replay) ||
          std::holds_alternative<std::shared_ptr<PhasedParameterPrelude>>(replay))
        return replay;

      lexical_allocations = analysis::LexicalAllocationFailures::kObservable;
      return analyzed;
    };
    auto analyzed = build_phases(true, true);
    std::unique_ptr<DerivedFramePlan> derived_frame;
    if (const auto* failed = std::get_if<PhasedFlowFailure>(&analyzed);
        failed && failed->kind == PhasedMethodError::kEnvironment && failed->renewal &&
        failed->renewal->frame_join && failed->working_pc == failed->renewal->pc &&
        context.Callable() == CallableKind::kDerivedConstructor && context.ConstructorSite() &&
        class_method && !class_method->InstanceInitializer() && !context.Concurrent() &&
        mode == InputCaptureMode::kConditional && context.ModuleDomain() == analysis::ModuleDomain::kOrdinary &&
        identity.contract == SourceContract::kLanguageSourceV10 &&
        kSourceResourceFailures == ResourceFailureScope::kExcluded && lookup &&
        !original && !private_class && !private_creator && private_fields.empty() &&
        !sendable_slots && !concurrent_projection && source_pcs.empty() && patterns.empty() && initialized.empty()) {
      // Restart from the original instructions, before skipped-branch normalization.
      auto raw = Take<abc::MethodBody>(abc::DecodeMethodBody(file, header.profile, *method.code));
      auto plan = PrepareDerivedFrame(file, header, index, *lookup, method, raw, frame);
      if (plan) {
        auto trial = raw;
        if (ProjectDerivedFrame(trial, frame, plan->proof)) {
          const auto previous = lexical_allocations;
          std::swap(body, trial);
          auto retry = build_phases(true, true);
          if (std::holds_alternative<PhasedBody>(retry)) {
            original.emplace(std::move(raw));
            derived_frame = std::move(plan);
            analyzed = std::move(retry);
          } else {
            std::swap(body, trial);
            lexical_allocations = previous;
          }
        }
      }
    }
    if (const auto* failed = std::get_if<PhasedInputFailure>(&analyzed);
        failed && failed->cause.kind == analysis::ExceptionInputError::kInternalValue &&
        (context.Callable() == CallableKind::kMethod || context.Callable() == CallableKind::kArrow) && !context.Concurrent() &&
        context.ModuleDomain() == analysis::ModuleDomain::kOrdinary &&
        identity.contract == SourceContract::kLanguageSourceV10 &&
        kSourceResourceFailures == ResourceFailureScope::kExcluded && lookup &&
        !original && !private_class && !private_creator && private_fields.empty() &&
        !sendable_slots && !concurrent_projection && source_pcs.empty() && patterns.empty()) {
      auto trial = body;
      if (ProjectInitialSnapshot(trial, frame, failed->cause.pc)) {
        (void)SplitSharedCatchEntries(trial);
        const auto previous = lexical_allocations;
        std::swap(body, trial);
        auto retry = build_phases(true, true);
        if (std::holds_alternative<PhasedBody>(retry)) {
          original.emplace(std::move(trial));
          analyzed = std::move(retry);
        } else {
          std::swap(body, trial);
          lexical_allocations = previous;
        }
      }
    }
    // Retain the original graph refusal unless an ordinary method can be
    // completely rebuilt. A frame-local proof alone cannot discharge reads
    // and writes through closures created in previous iterations.
    std::optional<abc::CodeOffset> repeated_receiver_frame;
    if (const auto* failed = std::get_if<PhasedFlowFailure>(&analyzed);
        failed && failed->kind == PhasedMethodError::kEnvironment && failed->renewal &&
        failed->renewal->frame_join && failed->working_pc == failed->renewal->pc &&
        context.Callable() == CallableKind::kMethod && !context.Concurrent() &&
        context.ModuleDomain() == analysis::ModuleDomain::kOrdinary &&
        identity.contract == SourceContract::kLanguageSourceV10 &&
        kSourceResourceFailures == ResourceFailureScope::kExcluded && lookup &&
        !original && !private_class && !private_creator && private_fields.empty() &&
        !sendable_slots && !concurrent_projection && source_pcs.empty() && patterns.empty()) {
      auto trial = body;
      const auto allocation = ProjectReceiverFrame(trial, frame);
      if (allocation && Take<bool>(VerifyStableFrameChildren(
              MethodConstants(file, header, index, method.offset), *lookup, body))) {
        (void)SplitSharedCatchEntries(trial);
        const auto previous = lexical_allocations;
        std::swap(body, trial);
        auto retry = build_phases(true, true);
        if (std::holds_alternative<PhasedBody>(retry)) {
          repeated_receiver_frame = allocation;
          original.emplace(std::move(trial));
          analyzed = std::move(retry);
        } else {
          std::swap(body, trial);
          lexical_allocations = previous;
        }
      }
    }
    // A malformed receiver is not evidence that any other operand changed
    // scope. Retry only those reads witnessed in the same environment family.
    // The original failure and working body survive every unsuccessful retry.
    if (const auto* failed = std::get_if<PhasedFlowFailure>(&analyzed);
        failed && failed->renewal && !failed->renewal->parent_receivers.empty() &&
        failed->renewal->kind == analysis::EnvironmentRenewalError::kSlotMap &&
        failed->working_pc == failed->renewal->pc && !concurrent_projection &&
        !context.IsModuleEntry() && identity.contract == SourceContract::kLanguageSourceV10) {
      auto trial = body;
      std::vector<abc::CodeOffset> origins;
      const auto& sites = failed->renewal->parent_receivers;
      for (const auto pc : sites) {
        auto it = std::ranges::lower_bound(trial.instructions, pc, {}, &abc::BodyInstruction::offset);
        if (it == trial.instructions.end() || it->offset != pc) break;
        using Op = abc::Opcode;
        auto& instruction = it->decoded;
        if ((instruction.opcode != Op::kLDLEXVAR_IMM4_IMM4 && instruction.opcode != Op::kLDLEXVAR_IMM8_IMM8 &&
             instruction.opcode != Op::kWIDE_LDLEXVAR_PREF_IMM16_IMM16) || instruction.operands[0].raw_bits) break;
        const auto index = static_cast<std::size_t>(it - trial.instructions.begin());
        if (!source_pcs.empty() && index >= source_pcs.size()) break;
        origins.push_back(source_pcs.empty() ? pc : source_pcs[index]);
        instruction.operands[0].raw_bits = 1;
      }
      if (origins.size() == sites.size()) {
        const auto allocations = lexical_allocations;
        std::swap(body, trial);
        auto retry = build_phases(true, true);
        if (std::holds_alternative<PhasedBody>(retry)) {
          assumed_parent_reads = std::move(origins);
          analyzed = std::move(retry);
        } else {
          std::swap(body, trial);
          lexical_allocations = allocations;
        }
      }
    }
    std::optional<Storage::CaptureGap> capture_gap;
    if (auto* failure = std::get_if<PhasedFlowFailure>(&analyzed); failure && failure->capture_gap) {
      const auto cut = *failure->capture_gap;
      const bool module_chain = cut.kind == PhasedCaptureGapKind::kModuleChain ||
          cut.kind == PhasedCaptureGapKind::kFrameSelection;
      const auto matches = [&](const abc::BodyInstruction& instruction) {
        const auto lifted = analysis::LiftSemanticInstruction(instruction, header.profile, frame.registers, &frame);
        const auto* semantic = std::get_if<analysis::SemanticInstruction>(&lifted);
        const auto* load = semantic ? std::get_if<analysis::LexicalLoad>(&semantic->operation) : nullptr;
        return load && load->address.depth == cut.address.depth && load->address.slot == cut.address.slot;
      };
      const auto site = std::ranges::lower_bound(body.instructions, cut.working_pc, {}, &abc::BodyInstruction::offset);
      const auto& raw = original ? *original : body;
      const auto raw_site = std::ranges::lower_bound(raw.instructions, cut.pc, {}, &abc::BodyInstruction::offset);
      if ((!module_chain || IsOmittablePhasedFrame(*failure)) &&
          site != body.instructions.end() && site->offset == cut.working_pc &&
          raw_site != raw.instructions.end() && raw_site->offset == cut.pc &&
          matches(*site) && matches(*raw_site)) {
        const auto index = static_cast<std::size_t>(site - body.instructions.begin());
        const auto origin = source_pcs.empty() ? site->offset : source_pcs[index];
        Require(origin == cut.pc, Error::kIdentity);
        if (!original) {
          const auto retain = [&](const auto& items) {
            using T = typename std::decay_t<decltype(items)>::value_type;
          };
          retain(body.instructions); retain(body.tries); retain(body.handlers);
          original = body;
        }
        // Same offsets, dispatch and other instructions. End only the paths
        // that reach this observation; the tree will replace the check-only
        // exit with a gap after the remaining family is verified.
        const auto instruction = *site;
        *site = abc::BodyInstruction{.offset = site->offset,
            .decoded = {.opcode = abc::Opcode::kRETURNUNDEFINED, .size = site->decoded.size}};
        auto retained = build_phases(false);
        if (const auto* phases = std::get_if<PhasedBody>(&retained)) {
          std::shared_ptr<const PhasedOmissionRefusal> refusal;
          if (module_chain) {
            // The original refusal remains the fallback if the verified
            // prefix later cannot be represented by the local function tree.
            failure->framed_values.reset();
            refusal = std::make_shared<PhasedOmissionRefusal>(std::move(*failure));
          }
          capture_gap = Storage::CaptureGap{cut, std::move(refusal)};
          analyzed = std::move(retained);
        } else {
          *site = instruction;
        }
      }
    }
    if (const auto* failure = std::get_if<PhasedControlFailure>(&analyzed);
        failure && failure->constructor_returns) {
      // Only unpublished topology survives. Rebuild the reachability-sensitive
      // SSA and environment proofs after changing the constructor's exits.
      auto retry = failure->constructor_returns;
      analyzed = build_phases(false, false, retry.get());
    }
    if (const auto* failure = std::get_if<PhasedControlFailure>(&analyzed);
        failure && failure->retry_caller_cleanup) {
      concurrent_projection = false;
      const auto& projected = failure->caller_cleanup_regions;
      // Dispatch and catch reachability changed. Rebuild the affected phase
      // and SSA facts from the working body; original instructions and PCs
      // remain available for occurrence and ABI correspondence.
      if (!original) {
        const auto count = body.instructions.size();
        auto instructions = body.instructions;
        std::vector<abc::TryRegion> tries;
        std::vector<abc::CatchHandler> handlers;
        if (!projected.empty()) {
          tries = body.tries;
          handlers = body.handlers;
        }
        original.emplace(std::move(body));
        body = {std::move(instructions), std::move(tries), std::move(handlers)};
      }
      if (projected.empty()) {
        std::vector<abc::TryRegion>{}.swap(body.tries);
        std::vector<abc::CatchHandler>{}.swap(body.handlers);
      } else {
        for (const auto region : projected) {
          body.tries[region.value].length = 0;
        }
      }
      analyzed = build_phases(false);
    }
    std::shared_ptr<const PhasedParameterDefaults> parameter_defaults;
    const auto residual_body = [&] {
      signature.retained_captures = std::ranges::any_of(parameter_defaults->Evidence().defaults,
          [](const auto& entry) { return std::holds_alternative<SignatureCapture>(entry.fallback); });
      return Take<PhasedParameterResidual>(parameter_defaults->Residual()).body;
    };
    if (auto* prelude = std::get_if<std::shared_ptr<PhasedParameterPrelude>>(&analyzed)) {
      concurrent_projection = false;
      parameter_defaults = Take<std::shared_ptr<const PhasedParameterDefaults>>(
          PhasedParameterDefaults::Build(std::move(*prelude), std::move(body), frame));
      body = residual_body();
      analyzed = build_phases(false);
    }
    auto phases = Take<PhasedBody>(std::move(analyzed));
    // An existing rest signature or invocation-forwarding call owns the
    // frame/length mismatch. Only the remaining legacy ABI route projects
    // defaults. Forwarding still needs the original slots for its proof.
    bool legacy_rest = false;
    bool forwarding_frame = false;
    if (!parameter_defaults && context.Length() < frame.parameters) for (const auto& op : phases.Graph().ops) {
      if (op.life != analysis::ValueLife::kLive) continue;
      if (const auto* rest = std::get_if<analysis::ValueRestArguments>(&op.operation))
        legacy_rest |= rest->first_argument == context.Length() &&
            static_cast<std::uint32_t>(rest->first_argument) + 1 == frame.parameters;
      if (const auto* super = std::get_if<analysis::ValueSuperCall>(&op.operation))
        forwarding_frame |= context.Callable() == CallableKind::kDerivedConstructor &&
            super->source == analysis::SuperArgumentSource::kInvocationFrame;
    }
    // These discovery flags grant no rest syntax or permission to suppress
    // the signature, operand, or ABI verification.
    if (!parameter_defaults && context.Length() < frame.parameters && !legacy_rest && !forwarding_frame) {
      concurrent_projection = false;
      // Decode and normalization prepaid all three current body arenas.
      parameter_defaults = Take<std::shared_ptr<const PhasedParameterDefaults>>(
          PhasedParameterDefaults::Build(std::move(phases), std::move(body), frame,
                                        context.Length()));
      // The native protocol owns its immutable body snapshot. When the
      // certificate uses that input, Build has destroyed the supplied copy.
      body = residual_body();
      phases = Take<PhasedBody>(build_phases(false));
    }
    if (generator_parameter_writes) {
      Require(generator_invocation_end && source_pcs.size() == body.instructions.size() &&
          phases.Graph().ops.size() == body.instructions.size(), Error::kIdentity);
      // Invocation writes to ABI formals must already have moved through the
      // native default certificate. A live body write is still a prefix gap.
      for (std::size_t i = 0; i < source_pcs.size() && source_pcs[i] < *generator_invocation_end; ++i) {
        if (phases.Graph().ops[i].life != analysis::ValueLife::kLive) continue;
        const auto lifted = analysis::LiftRegisterEffect(body.instructions[i].decoded, frame.registers);
        const auto* effect = std::get_if<analysis::RegisterEffect>(&lifted);
        Require(effect, Error::kIdentity);
        if (effect->write) if (const auto* destination = std::get_if<abc::RegisterId>(&*effect->write);
            destination && *destination >= frame.first_parameter)
          throw PhasedFileFailure{GeneratorCompletionFailure{FunctionEmitError::kKind,
              GeneratorCompletionCheck::kPrelude, source_pcs[i]}};
      }
    }
    const auto input = phases.TreeInput(body).input;
    auto guarded_result = analysis::ProveGuardedReads(phases.Graph());
    if (const auto* error = std::get_if<analysis::GuardedReadError>(&guarded_result)) {
      if (*error == analysis::GuardedReadError::kResourceLimit) throw PhasedFileFailure{Error::kResourceLimit};
      if (*error == analysis::GuardedReadError::kWorkLimit) throw PhasedFileFailure{Error::kWorkLimit};
      throw PhasedFileFailure{*error};
    }
    auto guarded = std::get<analysis::GuardedReads>(std::move(guarded_result));
    const auto& graph = phases.Graph();
    for (const auto& slot : phases.GuardedSendableSlots()) {
      // Raw input facts enable value propagation only. Publication still
      // needs the exact pair in the verified working graph, including
      // identity, Guard Commit dominance and the same exception destination.
      const auto operation = [&](analysis::InstructionId site) {
        return site.value < graph.input.sites.size() ? graph.input.sites[site.value] : std::nullopt;
      };
      const auto read = operation(slot.load);
      const auto guard = operation(slot.guard);
      if (!read || !guard) throw PhasedFileFailure{analysis::GuardedReadError::kCorrespondence};
      const auto found = std::ranges::lower_bound(guarded.reads, *read, [&](auto a, auto b) {
        return a < b;
      }, &analysis::GuardedRead::read);
      if (found == guarded.reads.end() || found->read != *read || found->guard != *guard ||
          found->handler.has_value() != slot.handler.has_value() ||
          (found->handler && (found->handler->entry.value >= graph.phases.size() ||
              graph.phases[found->handler->entry.value].input != slot.handler)))
        throw PhasedFileFailure{analysis::GuardedReadError::kCorrespondence};
    }
    GuardedStores checked_stores{graph.revision, graph.cfg_revision};
    // Every guarded write needs a proved read/guard pair from this graph.
    const bool covered_capture_store = !guarded.reads.empty() && !body.tries.empty() &&
        std::ranges::any_of(input.environments.bindings, [&](const auto& binding) {
          const auto site = input.flow.nodes[binding.instruction].instruction;
          return std::holds_alternative<analysis::CapturedDepth>(binding.binding.environment) &&
              std::holds_alternative<analysis::LexicalStore>(input.flow.instructions[site.value].operation);
        });
    if (covered_capture_store && phases.CellEnvironments()) {
      // Only raw, identity-bound guarded writes may add a TDZ exception under
      // a user handler. All other captured stores retain Language admission.
      // Dispatch checks both boundaries and sorts/sweeps region events. Prepay
      // the shared index once, including handler-boundary binary searches.
      for (const auto& region : body.tries) {
        (void)region;
      }
      for (const auto& handler : body.handlers) {
        (void)handler;
      }
      auto selected = analysis::BuildExceptionDispatch(body, identity.profile);
      if (const auto* failure = std::get_if<analysis::DispatchFailure>(&selected)) {
        if (failure->kind == analysis::DispatchError::kResourceLimit) throw PhasedFileFailure{Error::kResourceLimit};
        throw PhasedFileFailure{GuardedStoreError::kCatchState};
      }
      const auto& dispatch = std::get<analysis::ExceptionDispatch>(selected);
      checked_stores = BuildGuardedStores(graph, *phases.CellEnvironments(), guarded, dispatch);
      VerifyGuardedStores(graph, *phases.CellEnvironments(), guarded, dispatch, checked_stores);
      // Keep only the verified rows. The capture census and later planning
      // can refer to the same guard, write, value and completion identities.
    }
    std::size_t next_guarded = 0;
    // Retain the conditional scope proof once per method. This does NOT
    // discharge descendants' writes or admit source publication on its own.
    const auto* sendable_environment = phases.SendableEnvironments().get();
    const auto sendable_scopes = context.IsModuleEntry() && sendable_environment &&
        sendable_environment->flow.allocations.size() == 1
        ? analysis::SendableStoreScopes::kRetain : analysis::SendableStoreScopes::kOmit;
    std::vector<std::uint32_t> guarded_stores;
    for (const auto& [owner, pc] : iterator_surface.guarded_stores)
      if (owner == context.Target().value) guarded_stores.push_back(pc);
    auto locals = Take<analysis::ExceptionLocals>(analysis::ProveExceptionLocals(input.flow,
        input.environments, {}, analysis::ClosureWrites::kLanguage, sendable_scopes, guarded_stores));
    if (!locals.deferred_initializations.empty() || !guarded_stores.empty())
      Take<std::uint64_t>(analysis::VerifyExceptionDeferredInitializations(input.flow,
          input.environments, locals, {}, analysis::ClosureWrites::kLanguage, sendable_scopes, guarded_stores));
    std::size_t count = 0;
    bool module_stores = false;
    for (std::size_t i = 0; i < input.flow.instructions.size(); ++i) {
      count += IsPhasedCreationBarrier(graph, {static_cast<std::uint32_t>(i)});
      module_stores |= std::holds_alternative<analysis::ModuleStore>(input.flow.instructions[i].operation);
    }
    std::vector<analysis::InstructionId> children;
    children.reserve(count);
    for (std::size_t i = 0; i < input.flow.instructions.size(); ++i) {
      const analysis::InstructionId site{static_cast<std::uint32_t>(i)};
      if (IsPhasedCreationBarrier(graph, site)) children.push_back(site);
    }
    // Exception bindings name Before nodes, not instruction IDs. Record both
    // reads and writes in original instruction order for the common binder.
    std::size_t capture_count = 0;
    for (const auto& binding : input.environments.bindings) {
      capture_count += std::holds_alternative<analysis::CapturedDepth>(binding.binding.environment);
    }
    std::vector<CaptureUse> uses;
    std::vector<InputCaptureAccess> accesses;
    uses.reserve(capture_count); accesses.reserve(capture_count);
    // Under the approved source TDZ premise, an access is a source access when
    // the normalized body keeps no handler: only the proven async/generator
    // completion protocol remains, which turns an early TDZ throw into the
    // same rejection or throw as the source. User handlers keep the strict rule.
    const auto domain = body.tries.empty()
        ? analysis::CaptureDomain::kSourceAccess : analysis::CaptureDomain::kLanguage;
    for (const auto& binding : input.environments.bindings) {
      const auto* depth = std::get_if<analysis::CapturedDepth>(&binding.binding.environment);
      if (!depth) continue;
      Require(binding.instruction < input.flow.nodes.size(), Error::kMethod);
      const auto& before = input.flow.nodes[binding.instruction];
      Require(before.phase == analysis::ExceptionPhase::kBefore &&
          before.instruction.value < input.flow.instructions.size(), Error::kMethod);
      const auto& operation = input.flow.instructions[before.instruction.value].operation;
      const bool load = std::holds_alternative<analysis::LexicalLoad>(operation);
      Require(load || std::holds_alternative<analysis::LexicalStore>(operation), Error::kMethod);
      Require(accesses.empty() || accesses.back().instruction < before.instruction, Error::kMethod);
      const auto& instruction = input.flow.instructions[before.instruction.value];
      const auto working = phases.Graph().input.sites[before.instruction.value];
      while (working && next_guarded < guarded.reads.size() && guarded.reads[next_guarded].read < *working) {
        ++next_guarded;
      }
      const bool checked = load && working && next_guarded < guarded.reads.size() &&
          guarded.reads[next_guarded].read == *working;
      bool checked_store = false;
      if (!load && working && !checked_stores.stores.empty()) {
        checked_store = checked_stores.Find(graph, *working) != nullptr;
      }
      uses.push_back({{*depth, binding.binding.slot}, checked_store ? analysis::CaptureDomain::kSourceAccess :
          checked && domain == analysis::CaptureDomain::kLanguage ? analysis::CaptureDomain::kGuarded : domain,
          CaptureOrigin{method.offset, instruction.origin.value_or(instruction.pc), instruction.pc},
          checked ? CaptureReadGuard::kNamedTdz : CaptureReadGuard::kUnproved});
      accesses.push_back({before.instruction, load ? analysis::LocalAccessKind::kLoad : analysis::LocalAccessKind::kStore});
    }
    analysis::ModuleInitialization states;
    // Empty inherited state with no local stores stays empty on both exits.
    // The checked creation and Before/Commit correspondence remain in Phases.
    if (module_stores || !entry_modules.Empty()) {
      auto creations = analysis::ExceptionCreationModuleStates(input.flow, entry_modules);
      if (const auto* error = std::get_if<analysis::ModuleInitializationError>(&creations))
        throw PhasedFileFailure{*error == analysis::ModuleInitializationError::kWorkLimit ? Error::kWorkLimit :
            *error == analysis::ModuleInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kMethod};
      states = std::get<analysis::ModuleInitialization>(std::move(creations));
    }
    Require(!file.CheckReadConsistency(), Error::kChanged);
    if (phases.ForOfInput()) {
      // The sealed protocol owns the identical working body already used by
      // Body(). An independently normalized original snapshot remains owned.
      release(body.instructions);
      release(body.tries);
      release(body.handlers);
    }
    auto storage = std::make_unique<Storage>(Storage{std::move(body), std::move(original), std::move(phases), std::move(parameter_defaults),
        std::move(locals), std::move(guarded), std::move(checked_stores), std::move(children), mode, std::move(uses), std::move(accesses), context.Occurrence(), std::move(entry_modules), std::move(module_reads), method.owner_offset});
    storage->module_creations = std::move(states.states);
    storage->concurrent_projection = concurrent_projection;
    storage->ark_async_generator_return = ark_async_generator_return;
    storage->approximate_async_prelude = approximate_async_prelude;
    storage->approximate_resume = approximate_resume;
    storage->assumed_parent_reads = std::move(assumed_parent_reads);
    storage->repeated_receiver_frame = repeated_receiver_frame;
    storage->derived_frame = std::move(derived_frame);
    storage->approximate_rest_close = approximate_rest_close;
    if (storage->parameter_defaults) {
      const auto& original = storage->parameter_defaults->Original().Graph();
      for (const auto& entry : storage->parameter_defaults->Evidence().defaults) {
        if (const auto* capture = std::get_if<SignatureCapture>(&entry.fallback)) {
          const auto& origin = original.origins[original.ops[capture->read.value].origin.value];
          storage->retained_captures.push_back({{capture->storage.depth, capture->storage.slot},
              analysis::CaptureDomain::kGuarded,
              CaptureOrigin{method.offset, origin.original.value_or(origin.pc), origin.pc},
              CaptureReadGuard::kNamedTdz});
        }
      }
    }
    if (capture_gap) storage->capture_gap = std::make_unique<const Storage::CaptureGap>(std::move(*capture_gap));
    FilePhasedFunction result(std::move(storage));
    if (retained) {
      auto bound = BindPrivateNames(file, header, index, *lookup, ClassCreator{result}, frame, retained->original, {});
      auto* sites = std::get_if<std::shared_ptr<const ClassPrivateInstallations>>(&bound);
      Require(sites && *sites, Error::kIdentity);
      result.private_installations = std::move(*sites);
      result.private_proof = std::make_shared<const EnvironmentCleanup>(std::move(retained->original).TakeProof());
    }
    return result;
  } catch (GuardedStoreError error) { return PhasedFileFailure{error};
  } catch (TreeStructureError error) {
    return PhasedFileFailure{error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit};
  } catch (const PhasedFileFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return PhasedFileFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return PhasedFileFailure{Error::kResourceLimit}; }
}
std::variant<std::uint64_t, FunctionInputError> VerifyInitializedModuleReads(
    const FunctionInput& parent, analysis::InstructionId creation, const FilePhasedFunction& child) {
  using Error = FunctionInputError;
  try {
    const auto premises = child.InitializedModuleReads();
    if (premises.empty() && child.EntryModules().Empty()) return std::uint64_t{0};
    if (!child.MatchesModuleCreation(parent, creation) ||
        !child.EntryModules().Same(parent.InitializedModulesBefore(creation))) throw Error::kModuleOwner;
    const auto input = child.Phases().TreeInput(child.Body()).input;
    if (premises.size() != input.proof.initialized_modules.size() || parent.Input().flow.blocks.empty())
      throw Error::kModuleOwner;
    const auto& entry = parent.Input().flow.blocks.front();
    for (std::size_t i = 0; i < premises.size(); ++i) {
      const auto& premise = premises[i];
      if (premise.instruction != input.proof.initialized_modules[i].instruction ||
          premise.creator != parent.Method() || premise.creation_pc != parent.Input().instructions[creation.value].pc ||
          premise.instruction.value >= input.flow.instructions.size() || entry.first_instruction != 0 ||
          !child.EntryModules().Contains(premise.slot) ||
          premise.store != parent.ModuleStoreBefore(premise.slot, creation)) throw Error::kModuleOwner;
      const auto* load = std::get_if<analysis::ModuleLoad>(&input.flow.instructions[premise.instruction.value].operation);
      if (!load || load->space != analysis::ModuleSpace::kLocal || load->slot != premise.slot) throw Error::kModuleOwner;
      if (!premise.store) continue;
      if (premise.store->value >= entry.instruction_count || *premise.store >= creation) throw Error::kModuleOwner;
      const auto* store = std::get_if<analysis::ModuleStore>(&parent.Input().instructions[premise.store->value].operation);
      if (!store || store->slot != premise.slot) throw Error::kModuleOwner;
      const auto reads = parent.Input().ssa.Reads(*premise.store);
      const auto kinds = reads.size() == 1 ? parent.Proof().values.At(reads.front().value) : std::nullopt;
      if (!kinds || !kinds->IsLanguage()) throw Error::kModuleOwner;
    }
    return std::uint64_t{0};
  } catch (Error error) {return error;}
}
}  // namespace abcd::source

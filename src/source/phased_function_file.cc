// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "array_pattern_normalize.h"
#include "phased_function_file.h"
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
#include "abcd/analysis/detail/prepaid_shared.h"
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
  std::size_t bytes;
  std::uint64_t work;
  // Class self-store order certified by the family reader for this creator.
  std::optional<ClassSelfOrder> self_order;
  std::optional<SendableModuleInitialization> sendable_initialization{};
  std::vector<std::shared_ptr<ClassSelfDeferred>> class_self;
  // Module slots initialized before each creation (entry set plus this
  // function's own completed stores), keyed by flow instruction.
  std::vector<analysis::ModuleStateSnapshot> module_creations;
  bool concurrent_projection = false;
  bool ark_async_generator_return = false;
  struct CaptureGap {
    PhasedCaptureGap site;
    std::shared_ptr<const PhasedOmissionRefusal> original_refusal;
  };
  std::unique_ptr<const CaptureGap> capture_gap;
  std::vector<CaptureUse> frame_captures{};
};
FilePhasedFunction::FilePhasedFunction(std::unique_ptr<Storage> storage) : storage_(std::move(storage)) {}
FilePhasedFunction::FilePhasedFunction(FilePhasedFunction&&) noexcept = default;
FilePhasedFunction& FilePhasedFunction::operator=(FilePhasedFunction&&) noexcept = default;
FilePhasedFunction::~FilePhasedFunction() = default;
std::variant<std::uint64_t, ExceptionControlError> FilePhasedFunction::RetryLexicalScope(
    LexicalScopeDemand scope, analysis::SemanticBudget budget) {
  const auto bytes = storage_->phases.AllocatedBytes();
  auto result = storage_->phases.RetryLexicalScope(Body(), scope, budget);
  if (const auto* work = std::get_if<std::uint64_t>(&result)) {
    storage_->bytes += storage_->phases.AllocatedBytes() - bytes;
    storage_->work += *work;
  }
  return result;
}
std::variant<std::uint64_t, ForOfPlacementFailure> FilePhasedFunction::RetryIteratorContinuation(
    const TreeCensusFailure& census, analysis::SemanticBudget budget) {
  const auto bytes = storage_->phases.AllocatedBytes();
  const auto work = storage_->phases.Work();
  auto result = storage_->phases.RetryIteratorContinuation(Body(), census, budget);
  storage_->bytes += storage_->phases.AllocatedBytes() - bytes;
  storage_->work += storage_->phases.Work() - work;
  return result;
}
const abc::MethodBody& FilePhasedFunction::Body() const {
  if (const auto source = storage_->phases.ForOfInput()) return source->body;
  return storage_->body;
}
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
    const RecordModuleContext* modules, analysis::SemanticBudget budget) {
  auto built = BuildPhasedCapturePrefixes(file, header, index, lookup, method, modules, *this, budget);
  if (const auto* error = std::get_if<ModulePrefixError>(&built)) return *error;
  auto proof = std::get<PhasedCapturePrefixes>(std::move(built));
  auto& plan = storage_->locals.plan;
  using Prefixes = decltype(proof.initializations);
  storage_->bytes -= (plan.module_prefix_initializations.capacity() + plan.unexposed_initializations.capacity()) *
      sizeof(Prefixes::value_type);
  if (storage_->sendable_initialization)
    storage_->bytes -= storage_->sendable_initialization->stores.capacity() * sizeof(SendableModuleInitialization::Store);
  storage_->bytes += proof.bytes;
  storage_->work += proof.work;
  storage_->sendable_initialization = std::move(proof.sendable);
  plan.module_prefix_initializations = proof.module_publications ? std::move(proof.initializations) : Prefixes{};
  plan.unexposed_initializations = proof.module_publications ? Prefixes{} : std::move(proof.initializations);
  return proof.work;
}
std::span<const CaptureUse> FilePhasedFunction::FrameCaptures() const {
  return storage_->frame_captures;
}
void FilePhasedFunction::QualifyLocalFrameCaptures(
    const ClassCreator& creator, analysis::OpId creation, analysis::SemanticBudget budget) {
  const auto frame = Phases().ConditionalBindingJoin();
  if (!frame || !frame->frame_reads || !creator.CaptureChainAt(creation)) return;
  const auto& enclosing = creator.Environments()->flow;
  const auto& graph = Phases().Graph();
  const auto& raw = Phases().TreeInput(Body()).input.flow;
  const auto* cells = Phases().Cells();
  const auto& guards = GuardedReads();
  if (!cells || guards.revision != graph.revision || guards.cfg_revision != graph.cfg_revision) return;
  const auto cost = std::numeric_limits<std::uint32_t>::digits +
      std::bit_width(cells->cells.size()) + std::bit_width(guards.reads.size()) + 3;
  const auto& reads = frame->frame_reads->reads;
  if (reads.size() > budget.work / cost || reads.size() > budget.bytes / sizeof(CaptureUse)) return;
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
  storage_->work += reads.size() * cost;
  storage_->bytes += captures.capacity() * sizeof(CaptureUse);
  storage_->frame_captures = std::move(captures);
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
  return entry && *entry == RecordEntryKind::kModule;
}
abc::EntityOffset FilePhasedFunction::Record() const { return storage_->record; }
std::size_t FilePhasedFunction::AllocatedBytes() const { return storage_->bytes; }
std::uint64_t FilePhasedFunction::Work() const { return storage_->work; }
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
}  // namespace
std::variant<FilePhasedFunction, PhasedFileFailure> FilePhasedFunction::Read(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const FunctionContext& context, analysis::SemanticBudget budget, const PhasedModuleBinding* modules,
    InputCaptureMode mode, const ParentModuleInput* parent_modules, const InheritedModuleInput* inherited,
    analysis::EnvironmentCarryMode carry, IteratorSurface iterator_surface, LexicalBindingMode lexical_bindings,
    const SendableModuleSlots* sendable_slots, analysis::EntryFrameCount entry_frames,
    std::uint32_t instruction_count_hint, std::span<const analysis::PrivateFieldSite> private_fields,
    const ClassPrivateInstallation* private_class) {
  try {
    auto left = budget;
    const auto admit = [&](std::size_t count, std::size_t width = 1) {
      Require(count <= left.bytes / width, Error::kResourceLimit); left.bytes -= count * width;
    };
    const auto step = [&](std::uint64_t work) {
      Require(work <= left.work, Error::kWorkLimit); left.work -= work;
    };
    const auto arena = [&]<class T>(const std::vector<T>& values) { admit(values.capacity(), sizeof(T)); };
    const auto release = [&]<class T>(std::vector<T>& items) {
      const auto bytes = items.capacity() * sizeof(T);
      std::vector<T>{}.swap(items);
      left.bytes += bytes;
    };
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
    admit(sizeof(Storage));
    const auto call = Take<abc::CallType>(abc::ReadCallType(file, header, index, method.annotations, {left.bytes}));
    const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(call.value)));
    Require(frame == context.Frame(), Error::kFrame);
    step(method.code->instruction_bytes);
    auto body = Take<abc::MethodBody>(abc::DecodeMethodBody(file, header.profile, *method.code,
        {left.bytes, instruction_count_hint}));
    arena(body.instructions); arena(body.tries); arena(body.handlers);
    std::optional<abc::MethodBody> original;
    std::vector<abc::CodeOffset> source_pcs;
    std::vector<analysis::AwaitSite> awaits;
    std::vector<analysis::YieldSite> yields;
    bool concurrent_projection = false;
    std::optional<abc::CodeOffset> generator_invocation_end;
    bool generator_parameter_writes = false;
    bool ark_async_generator_return = false;
    const auto* class_method = context.ClassContext();
    if (private_class && class_method && class_method->Constructor()) {
      const auto* initializer = private_class->ConstructorInitializer(method.offset);
      const auto slot = class_method->InstanceInitializer();
      Require(initializer && slot, Error::kInitializer);
      const auto projected = ProjectPrivateInstanceInitialization(body, *initializer, context.Callable(), *slot, left);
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
      const GeneratorNames names{file, header, index, method.offset};
      auto normalization = NormalizeGenerator(body, frame, header.profile,
          kSourceResourceFailures, left.bytes, &names,
          context.Callable() == CallableKind::kAsyncGenerator ? GeneratorExecution::kAsynchronous : GeneratorExecution::kSynchronous,
          raw_generator ? GeneratorEntry::kOrdinaryMethod : GeneratorEntry::kNativeFormals);
      if (const auto* error = std::get_if<GeneratorCompletionFailure>(&normalization)) {
        // Preserve the existing typed omission for raw protocols whose entry
        // or continuation has not been proved. Resource failures stay errors.
        if (native_generator || error->kind != FunctionEmitError::kKind) throw PhasedFileFailure{*error};
      } else {
        if (const auto* error = std::get_if<abc::MetadataError>(&normalization)) throw PhasedFileFailure{*error};
        auto normalized = std::get<GeneratorBody>(std::move(normalization));
        arena(normalized.body.instructions); arena(normalized.source_pcs); arena(normalized.yields); arena(normalized.awaits);
        arena(normalized.body.tries); arena(normalized.body.handlers);
        if (raw_generator || normalized.requires_formal_projection) generator_invocation_end = normalized.creation;
        generator_parameter_writes = normalized.writes_parameters;
        ark_async_generator_return = normalized.ark_explicit_return;
        source_pcs = std::move(normalized.source_pcs); yields = std::move(normalized.yields); awaits = std::move(normalized.awaits);
        original.emplace(std::move(body)); body = std::move(normalized.body);
      }
    } else if (IsAsyncCallable(context.Callable())) {
      AsyncCompletion completion = FunctionEmitError::kKind;
      if (context.Concurrent()) {
        auto projected = NormalizeConcurrentAsync(body, frame, header.profile, left);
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
        step(normalized.work);
        source_pcs = std::move(normalized.origins); awaits = std::move(normalized.awaits);
        completion = std::move(normalized.body);
      } else completion = ProveAsyncCompletion(body, frame, left.bytes, &source_pcs, &awaits,
          header.profile, ResourceFailureScope::kExcluded);
      if (auto* failure = std::get_if<AsyncCompletionFailure>(&completion)) {
        failure->async.location.method = method.offset;
        throw PhasedFileFailure{*failure};
      }
      auto normalized = std::get<abc::MethodBody>(std::move(completion));
      arena(normalized.instructions); arena(normalized.tries); arena(normalized.handlers);
      arena(source_pcs); arena(awaits);
      original.emplace(std::move(body)); body = std::move(normalized);
    }
    // Folding compacts WORKING byte offsets; source_pcs keeps immutable original
    // coordinates. Compose every surviving await/yield stream unconditionally,
    // including concurrent async. Origin resume/RETURN-route PCs stay original.
    std::vector<analysis::PatternSite> patterns;
    std::optional<ArrayRestStoreGap> rest_store_gap;
    {
      const GeneratorNames names{file, header, index, method.offset};
      auto folded = NormalizeArrayPatterns(body, source_pcs, frame, names, left.bytes, &rest_store_gap);
      if (const auto* error = std::get_if<abc::MetadataError>(&folded)) throw PhasedFileFailure{*error};
      auto* normalized = std::get_if<ArrayPatternBody>(&folded);
      // The remapper borrows both live bodies; include all returned arenas in
      // the live grant before allocating its verification scratch. Without a
      // fold both sides borrow the original working body and its coordinates.
      if (normalized) {
        arena(normalized->body.instructions); arena(normalized->body.tries); arena(normalized->body.handlers);
        arena(normalized->source_pcs); arena(normalized->sites); arena(normalized->folds);
      }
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
      auto remapped = RebaseProtocols(relocation, left);
      if (const auto* error = std::get_if<ProtocolRebaseError>(&remapped)) throw rebase_error(*error);
      auto protocols = std::get<RebasedProtocols>(std::move(remapped));
      admit(protocols.allocated_bytes); step(protocols.work);
      const auto checked = VerifyRebasedProtocols(relocation, protocols, left);
      if (const auto* error = std::get_if<ProtocolRebaseError>(&checked)) throw rebase_error(*error);
      step(std::get<std::uint64_t>(checked));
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
        step(parent_modules->parent.ModuleInitializationWork());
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
      for (std::size_t i = 0; i < body.instructions.size(); ++i) {step(ModuleSlotSet::kPathWork + 2); count += candidate(i).has_value();}
      admit(count, sizeof(analysis::LanguageLoadFact)); initialized.reserve(count);
      admit(initialized.capacity() - count, sizeof(analysis::LanguageLoadFact));
      admit(count, sizeof(InputModuleRead)); module_reads.reserve(count);
      admit(module_reads.capacity() - count, sizeof(InputModuleRead));
      for (std::size_t i = 0; i < body.instructions.size(); ++i) {
        step(ModuleSlotSet::kPathWork + 2);
        const auto slot = candidate(i); if (!slot) continue;
        const analysis::InstructionId site{static_cast<std::uint32_t>(i)};
        initialized.push_back({site});
        if (inherited) { module_reads.push_back({site, *slot, inherited->creator, inherited->pc, std::nullopt}); continue; }
        step(parent_modules->parent.ModuleInitializationWork());
        module_reads.push_back({site, *slot, parent_modules->parent.Method(),
            parent_modules->parent.Input().instructions[parent_modules->creation.value].pc,
            parent_modules->parent.ModuleStoreBefore(*slot, parent_modules->creation)});
      }
    }
    // File families retain the same Language-write premise in Locals below;
    // VerifyFamilyWrites must discharge every descendant store. The lower-level
    // standalone builder keeps Unknown, and no cell read becomes a snapshot.
    auto lexical_allocations = analysis::LexicalAllocationFailures::kObservable;
    const auto build_once = [&](bool allow_caller_cleanup, bool prepare_parameter_prelude,
                                ConstructorReturnRetry* returns) {
      return PhasedBody::Build(context, body, left, modules,
          mode == InputCaptureMode::kConditional ? analysis::CapturedValues::kLanguage : analysis::CapturedValues::kReject,
          analysis::ClosureWrites::kLanguage, awaits, source_pcs, yields, initialized, &entry_modules, patterns,
          carry, iterator_surface, lexical_bindings, slot_inputs, entry_frames, generator_invocation_end,
          private_fields, allow_caller_cleanup, prepare_parameter_prelude, returns,
          rest_store_gap ? &*rest_store_gap : nullptr, lexical_allocations);
    };
    const auto build_phases = [&](bool allow_caller_cleanup, bool prepare_parameter_prelude = false,
                                  ConstructorReturnRetry* returns = nullptr) {
      auto analyzed = build_once(allow_caller_cleanup, prepare_parameter_prelude, returns);
      const auto* failure = std::get_if<PhasedInputFailure>(&analyzed);
      if (kSourceResourceFailures != ResourceFailureScope::kExcluded || returns ||
          lexical_allocations != analysis::LexicalAllocationFailures::kObservable ||
          !failure || failure->cause.kind != analysis::ExceptionInputError::kResourceReachability ||
          failure->work > left.work)
        return analyzed;

      // The failed graph and its SSA have been released. Rebuild them
      // together under the resource premise already used by renewal.
      const auto remaining = left.work;
      step(failure->work);
      lexical_allocations = analysis::LexicalAllocationFailures::kExcluded;
      auto replay = build_once(allow_caller_cleanup, prepare_parameter_prelude, nullptr);
      if (std::holds_alternative<PhasedBody>(replay) ||
          std::holds_alternative<std::shared_ptr<PhasedParameterPrelude>>(replay))
        return replay;

      left.work = remaining;
      lexical_allocations = analysis::LexicalAllocationFailures::kObservable;
      return analyzed;
    };
    auto analyzed = build_phases(true, true);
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
        step(failure->work);
        if (!original) {
          const auto retain = [&](const auto& items) {
            using T = typename std::decay_t<decltype(items)>::value_type;
            admit(items.size(), sizeof(T)); step(items.size());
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
        const auto refusal_bytes = module_chain ? failure->allocated_bytes : 0;
        if (refusal_bytes > left.bytes) return PhasedFileFailure{std::move(*failure)};
        admit(refusal_bytes);
        auto retained = build_phases(false);
        if (const auto* phases = std::get_if<PhasedBody>(&retained)) {
          std::shared_ptr<const PhasedOmissionRefusal> refusal;
          if (module_chain) {
            // The original refusal remains the fallback if the verified
            // prefix later cannot be represented by the local function tree.
            if (phases->AllocatedBytes() > left.bytes) return PhasedFileFailure{std::move(*failure)};
            analysis::detail::IdfScratch memory{left.bytes - phases->AllocatedBytes()};
            std::size_t bytes = 0;
            failure->framed_values.reset();
            refusal = std::allocate_shared<PhasedOmissionRefusal>(
                analysis::detail::PrepaidSharedAllocator<PhasedOmissionRefusal>{memory, bytes},
                std::move(*failure));
            admit(bytes);
          }
          capture_gap = Storage::CaptureGap{cut, std::move(refusal)};
          analyzed = std::move(retained);
        } else {
          left.bytes += refusal_bytes;
          *site = instruction;
        }
      }
    }
    if (const auto* failure = std::get_if<PhasedControlFailure>(&analyzed);
        failure && failure->constructor_returns) {
      // Only unpublished topology survives. Rebuild the reachability-sensitive
      // SSA and environment proofs after changing the constructor's exits.
      auto retry = failure->constructor_returns;
      step(retry->work);
      analyzed = build_phases(false, false, retry.get());
    }
    if (const auto* failure = std::get_if<PhasedControlFailure>(&analyzed);
        failure && failure->caller_cleanup_work) {
      concurrent_projection = false;
      step(*failure->caller_cleanup_work);
      const auto& projected = failure->caller_cleanup_regions;
      admit(projected.capacity(), sizeof(analysis::TryId));
      // Dispatch and catch reachability changed. Rebuild the affected phase
      // and SSA facts from the working body; original instructions and PCs
      // remain available for occurrence and ABI correspondence.
      if (!original) {
        const auto count = body.instructions.size();
        admit(count, sizeof(abc::BodyInstruction));
        step(count);
        auto instructions = body.instructions;
        admit(instructions.capacity() - count, sizeof(abc::BodyInstruction));
        std::vector<abc::TryRegion> tries;
        std::vector<abc::CatchHandler> handlers;
        if (!projected.empty()) {
          admit(body.tries.size(), sizeof(abc::TryRegion));
          admit(body.handlers.size(), sizeof(abc::CatchHandler));
          step(body.tries.size() + body.handlers.size());
          tries = body.tries;
          handlers = body.handlers;
          admit(tries.capacity() - body.tries.size(), sizeof(abc::TryRegion));
          admit(handlers.capacity() - body.handlers.size(), sizeof(abc::CatchHandler));
        }
        original.emplace(std::move(body));
        body = {std::move(instructions), std::move(tries), std::move(handlers)};
      }
      if (projected.empty()) {
        std::vector<abc::TryRegion>{}.swap(body.tries);
        std::vector<abc::CatchHandler>{}.swap(body.handlers);
      } else {
        for (const auto region : projected) {
          step(1);
          body.tries[region.value].length = 0;
        }
      }
      analyzed = build_phases(false);
    }
    std::shared_ptr<const PhasedParameterDefaults> parameter_defaults;
    if (auto* prelude = std::get_if<std::shared_ptr<PhasedParameterPrelude>>(&analyzed)) {
      concurrent_projection = false;
      admit((*prelude)->AllocatedBytes()); step((*prelude)->Work());
      parameter_defaults = Take<std::shared_ptr<const PhasedParameterDefaults>>(
          PhasedParameterDefaults::Build(std::move(*prelude), std::move(body), frame, left));
      admit(parameter_defaults->AllocatedBytes()); step(parameter_defaults->Work());
      auto residual = Take<PhasedParameterResidual>(parameter_defaults->Residual(left));
      admit(residual.allocated_bytes); step(residual.work); body = std::move(residual.body);
      analyzed = build_phases(false);
    }
    if (auto* failure = std::get_if<PhasedInputFailure>(&analyzed)) {
      failure->allocated_bytes += budget.bytes - left.bytes;
      failure->work += budget.work - left.work;
    }
    if (auto* failure = std::get_if<PhasedFlowFailure>(&analyzed);
        failure && (IsOmittablePhasedFrame(*failure) || failure->UnnormalizedGeneratorEntry())) {
      failure->allocated_bytes += budget.bytes - left.bytes;
      failure->work += budget.work - left.work;
    }
    if (auto* failure = std::get_if<PhasedControlFailure>(&analyzed)) {
      if (failure->input_gap) {
        failure->input_gap->allocated_bytes += budget.bytes - left.bytes;
        failure->input_gap->work += budget.work - left.work;
      }
      if (iterator_surface == IteratorSurface::kNative && rest_store_gap &&
          failure->pc && *failure->pc >= rest_store_gap->begin &&
          *failure->pc < rest_store_gap->end && failure->completion_ports_failure) {
        const auto* close = std::get_if<CloseCompletionFailure>(&failure->completion_ports_failure->cause);
        if (close && close->derivation && close->derivation->kind == CloseEntryError::kLoop) {
          const auto store = rest_store_gap->store;
          std::optional<abc::CodeOffset> working_store;
          if (source_pcs.empty()) working_store = store;
          else if (source_pcs.size() == body.instructions.size()) {
            const auto found = std::lower_bound(source_pcs.begin(), source_pcs.end(), store);
            if (found != source_pcs.end() && *found == store)
              working_store = body.instructions[found - source_pcs.begin()].offset;
          }
          if (working_store) {
            failure->rest_store_gap = rest_store_gap;
            failure->pc = store;
            failure->working_pc = *working_store;
            failure->allocated_bytes += budget.bytes - left.bytes;
            failure->work += budget.work - left.work;
          }
        }
      }
    }
    auto phases = Take<PhasedBody>(std::move(analyzed));
    admit(phases.AllocatedBytes()); step(phases.Work());
    // An existing rest signature or invocation-forwarding call owns the
    // frame/length mismatch. Only the remaining legacy ABI route projects
    // defaults. Forwarding still needs the original slots for its proof.
    bool legacy_rest = false;
    bool forwarding_frame = false;
    if (!parameter_defaults && context.Length() < frame.parameters) for (const auto& op : phases.Graph().ops) {
      step(1);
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
      const auto supplied_body = body.instructions.capacity() * sizeof(abc::BodyInstruction) +
          body.tries.capacity() * sizeof(abc::TryRegion) +
          body.handlers.capacity() * sizeof(abc::CatchHandler);
      parameter_defaults = Take<std::shared_ptr<const PhasedParameterDefaults>>(
          PhasedParameterDefaults::Build(std::move(phases), std::move(body), frame,
                                        context.Length(), left));
      // The native protocol owns its immutable body snapshot. When the
      // certificate uses that input, Build has destroyed the supplied copy.
      if (!parameter_defaults->body_) left.bytes += supplied_body;
      admit(parameter_defaults->AllocatedBytes()); step(parameter_defaults->Work());
      auto residual = Take<PhasedParameterResidual>(parameter_defaults->Residual(left));
      admit(residual.allocated_bytes); step(residual.work); body = std::move(residual.body);
      phases = Take<PhasedBody>(build_phases(false));
      admit(phases.AllocatedBytes()); step(phases.Work());
    }
    if (generator_parameter_writes) {
      Require(generator_invocation_end && source_pcs.size() == body.instructions.size() &&
          phases.Graph().ops.size() == body.instructions.size(), Error::kIdentity);
      // Invocation writes to ABI formals must already have moved through the
      // native default certificate. A live body write is still a prefix gap.
      for (std::size_t i = 0; i < source_pcs.size() && source_pcs[i] < *generator_invocation_end; ++i) {
        step(1);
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
    auto guarded_result = analysis::ProveGuardedReads(phases.Graph(), left);
    if (const auto* error = std::get_if<analysis::GuardedReadError>(&guarded_result)) {
      if (*error == analysis::GuardedReadError::kResourceLimit) throw PhasedFileFailure{Error::kResourceLimit};
      if (*error == analysis::GuardedReadError::kWorkLimit) throw PhasedFileFailure{Error::kWorkLimit};
      throw PhasedFileFailure{*error};
    }
    auto guarded = std::get<analysis::GuardedReads>(std::move(guarded_result));
    admit(guarded.RetainedBytes()); step(guarded.work);
    const auto& graph = phases.Graph();
    for (const auto& slot : phases.GuardedSendableSlots()) {
      step(1);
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
        step(1);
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
          step(1);
          const auto site = input.flow.nodes[binding.instruction].instruction;
          return std::holds_alternative<analysis::CapturedDepth>(binding.binding.environment) &&
              std::holds_alternative<analysis::LexicalStore>(input.flow.instructions[site.value].operation);
        });
    if (covered_capture_store && phases.CellEnvironments()) {
      // Only raw, identity-bound guarded writes may add a TDZ exception under
      // a user handler. All other captured stores retain Language admission.
      // Dispatch checks both boundaries and sorts/sweeps region events. Prepay
      // the shared index once, including handler-boundary binary searches.
      step(body.instructions.size());
      for (const auto& region : body.tries) {
        (void)region;
        step(2 * (std::bit_width(body.instructions.size()) + 1) +
             8 * (std::bit_width(body.tries.size()) + 1));
      }
      for (const auto& handler : body.handlers) {
        (void)handler;
        step(2 * (std::bit_width(body.instructions.size()) + 1));
      }
      auto selected = analysis::BuildExceptionDispatch(body, identity.profile, {left.bytes});
      if (const auto* failure = std::get_if<analysis::DispatchFailure>(&selected)) {
        if (failure->kind == analysis::DispatchError::kResourceLimit) throw PhasedFileFailure{Error::kResourceLimit};
        throw PhasedFileFailure{GuardedStoreError::kCatchState};
      }
      const auto& dispatch = std::get<analysis::ExceptionDispatch>(selected);
      TreeCheckBudget checked(left);
      checked.Admit(dispatch.spans.capacity(), sizeof(analysis::DispatchSpan));
      checked_stores = BuildGuardedStores(graph, *phases.CellEnvironments(), guarded, dispatch, checked);
      VerifyGuardedStores(graph, *phases.CellEnvironments(), guarded, dispatch, checked_stores, checked);
      // Keep only the verified rows. The capture census and later planning
      // can refer to the same guard, write, value and completion identities.
      arena(checked_stores.stores); step(checked.Work());
    }
    std::size_t next_guarded = 0;
    // Retain the conditional scope proof once per method. This does NOT
    // discharge descendants' writes or admit source publication on its own.
    const auto* sendable_environment = phases.SendableEnvironments().get();
    const auto sendable_scopes = context.IsModuleEntry() && sendable_environment &&
        sendable_environment->flow.allocations.size() == 1
        ? analysis::SendableStoreScopes::kRetain : analysis::SendableStoreScopes::kOmit;
    auto locals = Take<analysis::ExceptionLocals>(analysis::ProveExceptionLocals(input.flow,
        input.environments, left, {}, analysis::ClosureWrites::kLanguage, sendable_scopes));
    admit(locals.AllocatedBytes()); step(locals.plan.work_units);
    if (!locals.deferred_initializations.empty())
      step(Take<std::uint64_t>(analysis::VerifyExceptionDeferredInitializations(input.flow,
          input.environments, locals, left, {}, analysis::ClosureWrites::kLanguage, sendable_scopes)));
    const auto captures = [](const analysis::SemanticOperation& op) {
      return std::holds_alternative<analysis::FunctionCreation>(op) ||
          std::holds_alternative<analysis::ClassCreation>(op) ||
          std::holds_alternative<analysis::BufferedObjectCreation>(op) ||
          std::holds_alternative<analysis::BufferedArrayCreation>(op);
    };
    std::size_t count = 0;
    bool module_stores = false;
    for (std::size_t i = 0; i < input.flow.instructions.size(); ++i) {
      step(1); count += phases.Graph().ops[i].life == analysis::ValueLife::kLive &&
          captures(input.flow.instructions[i].operation);
      module_stores |= std::holds_alternative<analysis::ModuleStore>(input.flow.instructions[i].operation);
    }
    std::vector<analysis::InstructionId> children;
    admit(count, sizeof(analysis::InstructionId)); children.reserve(count);
    admit(children.capacity() - count, sizeof(analysis::InstructionId));
    for (std::size_t i = 0; i < input.flow.instructions.size(); ++i) {
      step(1);
      if (phases.Graph().ops[i].life == analysis::ValueLife::kLive &&
          captures(input.flow.instructions[i].operation)) children.push_back({static_cast<std::uint32_t>(i)});
    }
    // Exception bindings name Before nodes, not instruction IDs. Record both
    // reads and writes in original instruction order for the common binder.
    std::size_t capture_count = 0;
    for (const auto& binding : input.environments.bindings) {
      step(1); capture_count += std::holds_alternative<analysis::CapturedDepth>(binding.binding.environment);
    }
    std::vector<CaptureUse> uses;
    std::vector<InputCaptureAccess> accesses;
    admit(capture_count, sizeof(CaptureUse) + sizeof(InputCaptureAccess));
    uses.reserve(capture_count); accesses.reserve(capture_count);
    admit(uses.capacity() - capture_count, sizeof(CaptureUse));
    admit(accesses.capacity() - capture_count, sizeof(InputCaptureAccess));
    // Under the approved source TDZ premise, an access is a source access when
    // the normalized body keeps no handler: only the proven async/generator
    // completion protocol remains, which turns an early TDZ throw into the
    // same rejection or throw as the source. User handlers keep the strict rule.
    const auto domain = body.tries.empty()
        ? analysis::CaptureDomain::kSourceAccess : analysis::CaptureDomain::kLanguage;
    for (const auto& binding : input.environments.bindings) {
      step(1);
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
        step(1); ++next_guarded;
      }
      const bool checked = load && working && next_guarded < guarded.reads.size() &&
          guarded.reads[next_guarded].read == *working;
      bool checked_store = false;
      if (!load && working && !checked_stores.stores.empty()) {
        step(std::bit_width(checked_stores.stores.size()));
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
      auto creations = analysis::ExceptionCreationModuleStates(input.flow, entry_modules, left);
      if (const auto* error = std::get_if<analysis::ModuleInitializationError>(&creations))
        throw PhasedFileFailure{*error == analysis::ModuleInitializationError::kWorkLimit ? Error::kWorkLimit :
            *error == analysis::ModuleInitializationError::kResourceLimit ? Error::kResourceLimit : Error::kMethod};
      states = std::get<analysis::ModuleInitialization>(std::move(creations));
      admit(states.allocated_bytes, 1); step(states.work);
    }
    Require(!file.CheckReadConsistency(), Error::kChanged);
    if (phases.ForOfInput()) {
      // The sealed protocol owns the identical working body already used by
      // Body(). An independently normalized original snapshot remains owned.
      release(body.instructions);
      release(body.tries);
      release(body.handlers);
    }
    if (capture_gap) admit(1, sizeof(Storage::CaptureGap));
    auto storage = std::make_unique<Storage>(Storage{std::move(body), std::move(original), std::move(phases), std::move(parameter_defaults),
        std::move(locals), std::move(guarded), std::move(checked_stores), std::move(children), mode, std::move(uses), std::move(accesses), context.Occurrence(), std::move(entry_modules), std::move(module_reads), method.owner_offset,
        budget.bytes - left.bytes, budget.work - left.work});
    storage->module_creations = std::move(states.states);
    storage->concurrent_projection = concurrent_projection;
    storage->ark_async_generator_return = ark_async_generator_return;
    if (capture_gap) storage->capture_gap = std::make_unique<const Storage::CaptureGap>(std::move(*capture_gap));
    return FilePhasedFunction(std::move(storage));
  } catch (GuardedStoreError error) { return PhasedFileFailure{error};
  } catch (TreeStructureError error) {
    return PhasedFileFailure{error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit};
  } catch (const PhasedFileFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return PhasedFileFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return PhasedFileFailure{Error::kResourceLimit}; }
}
std::variant<std::uint64_t, FunctionInputError> VerifyInitializedModuleReads(
    const FunctionInput& parent, analysis::InstructionId creation, const FilePhasedFunction& child,
    analysis::SemanticBudget budget) {
  using Error = FunctionInputError;
  try {
    std::uint64_t work = 0;
    const auto step = [&](std::uint64_t count = 1) {
      if (count > budget.work - work) throw Error::kWorkLimit;
      work += count;
    };
    const auto premises = child.InitializedModuleReads();
    if (premises.empty() && child.EntryModules().Empty()) return work;
    step(parent.ModuleInitializationWork());
    if (!child.MatchesModuleCreation(parent, creation) ||
        !child.EntryModules().Same(parent.InitializedModulesBefore(creation))) throw Error::kModuleOwner;
    const auto input = child.Phases().TreeInput(child.Body()).input;
    if (premises.size() != input.proof.initialized_modules.size() || parent.Input().flow.blocks.empty())
      throw Error::kModuleOwner;
    const auto& entry = parent.Input().flow.blocks.front();
    for (std::size_t i = 0; i < premises.size(); ++i) {
      const auto& premise = premises[i];
      const auto cost = std::bit_width(parent.Input().instructions.size()) + 1;
      step(cost + ModuleSlotSet::kPathWork);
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
      step(cost);
      const auto reads = parent.Input().ssa.Reads(*premise.store);
      const auto kinds = reads.size() == 1 ? parent.Proof().values.At(reads.front().value) : std::nullopt;
      if (!kinds || !kinds->IsLanguage()) throw Error::kModuleOwner;
    }
    return work;
  } catch (Error error) {return error;}
}
}  // namespace abcd::source

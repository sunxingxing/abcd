// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/verified_function.h"

#include "abcd/analysis/transparent_rethrow.h"
#include "abcd/analysis/module_load.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/source/value_stage.h"
#include "abcd/source/module_enclosure.h"
#include "module_aliases.h"
#include "class_tree_context.h"
#include "function_context.h"
#include "function_file.h"
#include "environment_cleanup.h"
#include "abcd/source/async_completion.h"
#include "generator_completion.h"
#include "cell_plan.h"
#include "cell_lifetime.h"
#include "cell_initialization.h"
#include "default_signature.h"
#include "function_tree.h"
#include "lexical_super.h"
#include "family_route_failure.h"
#include "function_abi.h"
#include "syntax_resolution.h"
#include "phased_method.h"
#include "prefix_capture.h"
#include "tree_semantics.h"
#include "tree_globals.h"

namespace abcd::source {
struct VerifiedFunction::Storage {
  FunctionContext context;
  FunctionTree tree;
  MethodRouteReceipt receipt;
  FunctionAbi abi;
  TreeFlow flow;
};
VerifiedFunction::VerifiedFunction(std::unique_ptr<const Storage> storage) : storage_(std::move(storage)) {}
VerifiedFunction::VerifiedFunction(VerifiedFunction&&) noexcept = default;
VerifiedFunction& VerifiedFunction::operator=(VerifiedFunction&&) noexcept = default;
VerifiedFunction::~VerifiedFunction() = default;
const FunctionTree& VerifiedFunction::Tree() const { return storage_->tree; }
const TreeFlow& VerifiedFunction::Flow() const { return storage_->flow; }
std::u16string_view VerifiedFunction::Name() const { return storage_->context.Name(); }
const analysis::ClassMethodSite* VerifiedFunction::ClassCreation() const { return storage_->context.ClassSite(); }
const ClassTreeContext* VerifiedFunction::ClassContext() const { return storage_->context.ClassContext(); }
const analysis::FunctionCreationSite* VerifiedFunction::FunctionCreation() const { return storage_->context.CreationSite(); }
const MethodRouteReceipt& VerifiedFunction::Receipt() const { return storage_->receipt; }
const abc::FrameLayout& VerifiedFunction::Frame() const { return storage_->context.Frame(); }
const FunctionAbi& VerifiedFunction::Abi() const { return storage_->abi; }
std::size_t VerifiedFunction::AllocatedBytes() const { return 0; }

namespace {
using Error = FunctionPrepareError;
DefaultBody DefaultParameters(const analysis::ValueProgram& graph,
    std::uint32_t count, std::uint32_t length) {
  auto planned = BuildParameterPlan(graph, count);
  const auto* parameters = std::get_if<ParameterPlan>(&planned);
  if (!parameters) {
    const auto error = std::get<ParameterPlanError>(planned);
    if (error == ParameterPlanError::kResourceLimit) throw Error::kResourceLimit;
    if (error == ParameterPlanError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kParameters;
  }
  auto found = FindDefaultCandidates(graph, *parameters, length);
  const auto* candidates = std::get_if<DefaultCandidates>(&found);
  if (!candidates) {
    const auto error = std::get<DefaultCandidateError>(found);
    if (error == DefaultCandidateError::kResourceLimit) throw Error::kResourceLimit;
    if (error == DefaultCandidateError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kParameters;
  }
  auto projected = DefaultBody::Build(graph, *parameters, *candidates, length);
  auto* result = std::get_if<DefaultBody>(&projected);
  if (!result) {
    const auto error = std::get<DefaultBodyError>(projected);
    if (error == DefaultBodyError::kResourceLimit) throw Error::kResourceLimit;
    if (error == DefaultBodyError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kParameters;
  }
  return std::move(*result);
}
template <class Failure> FunctionPrepareFailure ContextFailure(const Failure& failure) {
  const auto kind = std::visit([](const auto& error) {
    using T = std::decay_t<decltype(error)>;
    if constexpr (std::is_same_v<T, ClassContextError> || std::is_same_v<T, CreationContextError>) {
      if (error == T::kResourceLimit) return Error::kResourceLimit;
      if (error == T::kWorkLimit) return Error::kWorkLimit;
    } else if constexpr (std::is_same_v<T, abc::MetadataError>) {
      if (error == T::kResourceLimit) return Error::kResourceLimit;
      if (error == T::kFileChanged) return Error::kFileChanged;
    }
    return Error::kContext;
  }, failure.error);
  return {kind, {}, {}};
}
}  // namespace

std::variant<VerifiedFunction, FunctionPrepareFailure> VerifiedFunction::PrepareClass(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::ClassMethodSites& sites,
    analysis::ClassSiteId site, RouteInputIdentity identity, const GlobalScope* scope) {
  try {

    auto resolved = ClassTreeContext::Resolve(file, header, index, lookup, roles, sites, site, identity);
    auto* context = std::get_if<ClassTreeContext>(&resolved);
    if (!context) return ContextFailure(std::get<ClassContextFailure>(resolved));
    return Prepare(file, header, index, std::make_unique<Storage>(Storage{
        FunctionContext(std::move(*context)), {}, {}, {}}), scope);
  } catch (Error error) { return FunctionPrepareFailure{error, {}, {}};
  } catch (const std::bad_alloc&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}};
  } catch (const std::length_error&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}}; }
}

std::variant<VerifiedFunction, FunctionPrepareFailure> VerifiedFunction::PreparePrivateClassMember(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    ClassTreeContext&& context, std::span<const analysis::PrivateFieldSite> fields, std::span<const PrefixCaptureBinding> prefix_captures,
    const GlobalScope* scope) {
  try {
    if ((fields.empty() && !context.TemplateSite()) || !context.PrivateFieldOwner() ||
        (context.Callable() != CallableKind::kMethod && context.Callable() != CallableKind::kGeneratorMethod &&
         !(context.TemplateSite() && context.Callable() == CallableKind::kAsyncMethod)))
      throw Error::kContext;
    if (!prefix_captures.empty()) {
      const auto* defined = context.DefinedMember();
      const auto* method = context.TemplateSite();
      if (!defined && !method && !context.Occurrence()) throw Error::kContext;
      const auto creator = method ? method->creator : defined ? defined->function.creator : context.Site().creator;
      const auto creation = method ? method->installation : defined ? defined->function.pc : context.Site().pc;
      const auto* prefix = prefix_captures.front().prefix;
      if (!prefix || prefix->identity != context.Identity() || prefix->method != creator) throw Error::kContext;
      std::optional<decltype(PrefixCaptureKey({}))> previous;
      for (const auto& binding : prefix_captures) {
        const auto key = PrefixCaptureKey(binding.address);
        if (binding.prefix != prefix || binding.creation != creation || binding.target.owner != prefix->owner ||
            (previous && *previous >= key)) throw Error::kContext;
        previous = key;
      }
    }
    return Prepare(file, header, index, std::make_unique<Storage>(Storage{
        FunctionContext(std::move(context)), {}, {}, {}}), scope, fields, nullptr, {}, prefix_captures);
  } catch (Error error) { return FunctionPrepareFailure{error, {}, {}};
  } catch (const std::bad_alloc&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}}; }
}

std::variant<VerifiedFunction, FunctionPrepareFailure> VerifiedFunction::PreparePrivateClassConstructor(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const PrivateClassSignature& signature, RouteInputIdentity identity, abc::EntityOffset creator,
    std::span<const analysis::PrivateFieldSite> fields) {
  try {
    if (signature.Constructor().value >= index.methods.size()) throw Error::kContext;
    const auto& method = index.methods[signature.Constructor().value];
    if (!method.code || !signature.Matches(identity, creator, method.offset)) throw Error::kContext;
    auto context = ClassTreeContext::PrivateConstructor(identity, creator, method.offset, signature);
    return Prepare(file, header, index, std::make_unique<Storage>(Storage{
        FunctionContext(std::move(context)), {}, {}, {}}), nullptr, fields, &signature);
  } catch (Error error) { return FunctionPrepareFailure{error, {}, {}};
  } catch (const std::bad_alloc&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}}; }
}

std::variant<VerifiedFunction, FunctionPrepareFailure> VerifiedFunction::PreparePrivateKeyInput(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, RouteInputIdentity identity, const FileFunction& parent,
    std::size_t member_ordinal, const GlobalScope* scope) {
  try {
    if (!parent.cleanup || !parent.record_prefix_gap || parent.frame.parameters ||
        position.value >= index.methods.size()) throw Error::kContext;
    const auto& method = index.methods[position.value];
    if (!method.code || parent.input.Identity() != identity || parent.input.Method() != method.offset ||
        parent.input.Record() != method.owner_offset) throw Error::kContext;
    const auto& gap = *parent.record_prefix_gap;
    const auto& cleanup = parent.cleanup->Proof();
    const auto* site = cleanup.PrivateNamesAt(gap.failed_pc);
    if (!site || site->allocation_site != gap.begin) throw Error::kContext;
    const auto members = cleanup.PrivateMemberCreationsAt(site->class_site);
    if (member_ordinal >= members.size()) throw Error::kContext;
    const auto* key = std::get_if<ComputedPrivateMemberKey>(&members[member_ordinal].key);
    if (!key || !key->conversion ||
        !(*key->conversion > site->allocation_site && *key->conversion < site->class_site))
      throw Error::kContext;
    const auto& raw = parent.cleanup->Original().instructions;

    const auto find = [&](abc::CodeOffset pc) {
      return std::ranges::lower_bound(raw, pc, [&](auto left, auto right) {
        return left < right;
      }, &abc::BodyInstruction::offset);
    };
    const auto begin = find(site->allocation_site);
    const auto end = find(*key->conversion);
    if (begin == raw.end() || end == raw.end() || begin->offset != site->allocation_site ||
        end->offset != *key->conversion) throw Error::kBody;
    const auto lifted = analysis::LiftSemanticInstruction(*end, header.profile, parent.frame.registers, &parent.frame);
    const auto* operation = std::get_if<analysis::SemanticInstruction>(&lifted);
    const auto* scalar = operation ? std::get_if<analysis::ScalarAssignment>(&operation->operation) : nullptr;
    const auto* unary = scalar ? std::get_if<analysis::UnaryExpression>(&scalar->expression) : nullptr;
    if (!unary || unary->op != analysis::UnaryOperator::kToPropertyKey ||
        !std::holds_alternative<analysis::Accumulator>(unary->input)) throw Error::kBody;
    // Projection begins with the original class-frame allocation. An external
    // branch may enter only there. Before the single conversion, only verified
    // cleanup handlers can leave by throwing; no earlier return can supply a
    // different key. Closed input analysis separately refuses missing values.
    for (const auto& instruction : raw) {
      const bool in = instruction.offset >= begin->offset && instruction.offset < end->offset;
      if (in) {
        const auto transfer = abc::GetControlTransfer(instruction.decoded.opcode);
        if (!transfer || *transfer == abc::ControlTransfer::kReturn || *transfer == abc::ControlTransfer::kSuspend ||
            (instruction.branch_target &&
             (*instruction.branch_target < begin->offset || *instruction.branch_target > end->offset)))
          throw Error::kBody;
      } else if (instruction.branch_target && *instruction.branch_target > begin->offset &&
                 *instruction.branch_target <= end->offset) {
        throw Error::kBody;
      }
    }
    const auto count = static_cast<std::size_t>(end - begin) + 1;
    abc::MethodBody body;
    body.instructions.reserve(count);
    const auto rebase = [first = begin->offset](abc::CodeOffset pc) {
      return abc::CodeOffset{pc.value - first.value};
    };
    for (auto instruction = begin; instruction != end; ++instruction) {
      auto& copy = body.instructions.emplace_back(*instruction);
      copy.offset = rebase(copy.offset);
      if (copy.branch_target) copy.branch_target = rebase(*copy.branch_target);
    }
    body.instructions.push_back({.offset=rebase(end->offset),
        .decoded={.opcode=abc::Opcode::kRETURN, .size=end->decoded.size, .accumulator_read=true}});
    // Prepare owns the same projected arena from here and charges it once.
    auto prepared = Prepare(file, header, index, std::make_unique<Storage>(Storage{
        FunctionContext(EntryTreeContext{identity,position,method.offset,parent.frame}), {}, {}, {}}), scope, {}, nullptr, std::move(body));
    if (const auto* verified = std::get_if<VerifiedFunction>(&prepared)) {
      const auto& abi = verified->Abi();
      if (abi.receiver.operands || abi.receiver.references || abi.frame_receiver_reads || abi.frame_function_reads ||
          abi.self_references || abi.callable != AbiObservation::kUnobserved ||
          abi.new_target != AbiObservation::kUnobserved || abi.arguments != AbiObservation::kUnobserved)
        throw Error::kAbi;
    }
    return prepared;
  } catch (Error error) { return FunctionPrepareFailure{error, {}, {}};
  } catch (const std::bad_alloc&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}};
  } catch (const std::length_error&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}}; }
}

std::variant<VerifiedFunction, FunctionPrepareFailure> VerifiedFunction::PrepareCreated(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
    analysis::FunctionSiteId site, RouteInputIdentity identity, const GlobalScope* scope) {
  try {

    auto resolved = CreationTreeContext::Resolve(file, header, index, lookup, roles, sites, site, identity);
    auto* context = std::get_if<CreationTreeContext>(&resolved);
    if (!context) return ContextFailure(std::get<CreationContextFailure>(resolved));
    return Prepare(file, header, index, std::make_unique<Storage>(Storage{
        FunctionContext(std::move(*context)), {}, {}, {}}), scope);
  } catch (Error error) { return FunctionPrepareFailure{error, {}, {}};
  } catch (const std::bad_alloc&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}};
  } catch (const std::length_error&) { return FunctionPrepareFailure{Error::kResourceLimit, {}, {}}; }
}

std::variant<VerifiedFunction, FunctionPrepareFailure> VerifiedFunction::Prepare(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, std::unique_ptr<Storage> storage, const GlobalScope* scope,
    std::span<const analysis::PrivateFieldSite> private_fields,
    const PrivateClassSignature* private_constructor, std::optional<abc::MethodBody> projected_body,
    std::span<const PrefixCaptureBinding> prefix_captures) {
  std::optional<MethodRouteReceipt> receipt;
  try {

    const auto* context = &storage->context;
    const auto identity = context->Identity();
    const auto& method = index.methods[context->Position().value];
    auto decoded = projected_body
        ? std::variant<abc::MethodBody, abc::BodyFailure>{std::move(*projected_body)}
        : abc::DecodeMethodBody(file, header.profile, *method.code);
    auto* body = std::get_if<abc::MethodBody>(&decoded);
    if (!body) {
      const auto& failure = std::get<abc::BodyFailure>(decoded);
      const auto kind = failure.kind == abc::BodyError::kResourceLimit
          ? Error::kResourceLimit
          : failure.file_error == corpus::FileError::kChanged
              ? Error::kFileChanged : Error::kBody;
      return FunctionPrepareFailure{kind, {}, failure.offset};
    }
    // Preserve the original throwing brand check. The capture proof
    // established an unobserved accumulator carried to this exact load.
    // Its verified, immutable template value now comes from that check.
    for (const auto& field : private_fields) {
      if (!field.method_load) {
        if (field.field.kind != analysis::PrivateMemberKind::kField) throw Error::kContext;
        continue;
      }
      const auto& load = *field.method_load;
      if (!context->ClassContext() || !context->ClassContext()->TemplateSite() ||
          field.field.kind != analysis::PrivateMemberKind::kInstanceMethod ||
          field.action != analysis::PrivateFieldAction::kRead ||
          field.field.ordinal != load.address.slot.value) throw Error::kContext;
      auto site = std::ranges::lower_bound(body->instructions,load.pc,
          [](auto left, auto right) { return left < right; },&abc::BodyInstruction::offset);
      if (site == body->instructions.end() || site->offset != load.pc) throw Error::kBody;
      const auto decoded_load = analysis::LiftLexicalInstruction(site->decoded,context->Frame().registers);
      const auto* lexical = std::get_if<analysis::LexicalLoad>(&decoded_load);
      if (!lexical || lexical->address.depth != load.address.depth || lexical->address.slot != load.address.slot)
        throw Error::kBody;
      const auto size = site->decoded.size;
      site->decoded = {};
      site->decoded.opcode = abc::Opcode::kNOP;
      site->decoded.size = size;
    }
    if (private_constructor) {
      const auto* initializer = std::get_if<BaseInitializationCall>(&private_constructor->Initializer());
      if (!initializer || !ApplyBaseInstanceInitialization(*body, *initializer)) throw Error::kBody;
    }
    // No caller-supplied graph/certificate can bypass this fresh input proof.
    std::optional<GeneratorBody> generator;
    const auto* member = context->ClassContext();
    const bool async_template = member && member->TemplateSite() && context->Callable() == CallableKind::kAsyncMethod;
    std::vector<abc::CodeOffset> origins;
    std::vector<analysis::AwaitSite> awaits;
    const bool raw_generator = !private_fields.empty() && member && member->MayHavePrivateGeneratorBody() &&
        !body->tries.empty() && HasRawGeneratorCreation(*body);
    if (async_template) {
      // Preserve original private access PCs across async protocol removal.
      auto completion = ProveAsyncCompletion(*body, context->Frame(), &origins, &awaits,
          header.profile, kSourceResourceFailures);
      if (const auto* failure = std::get_if<AsyncCompletionFailure>(&completion)) {
        if (failure->kind == FunctionEmitError::kResourceLimit) throw Error::kResourceLimit;
        return FunctionPrepareFailure{Error::kValues, {}, failure->async.location.pc};
      }
      *body = std::get<abc::MethodBody>(std::move(completion));
    } else if (raw_generator || (!private_fields.empty() && context->Callable() == CallableKind::kGeneratorMethod)) {
      const GeneratorNames names{file, header, index, method.offset};
      auto normalized = NormalizeGenerator(*body, context->Frame(), header.profile,
          kSourceResourceFailures, &names, GeneratorExecution::kSynchronous,
          raw_generator ? GeneratorEntry::kOrdinaryMethod : GeneratorEntry::kNative);
      auto* checked = std::get_if<GeneratorBody>(&normalized);
      if (!checked) {
        if (const auto* error = std::get_if<GeneratorCompletionFailure>(&normalized)) {
          return FunctionPrepareFailure{error->kind == FunctionEmitError::kResourceLimit
              ? Error::kResourceLimit : Error::kValues, {}, error->pc};
        }
        throw Error::kValues;
      }
      generator.emplace(std::move(*checked));
      *body = std::move(generator->body);
    } else {
      // Exception-transparent rethrow regions are semantically absent.
      static_cast<void>(analysis::EraseTransparentRethrowRegions(*body));
    }
    const auto fragment_captures = !generator && body->tries.empty() ? prefix_captures :
        std::span<const PrefixCaptureBinding>{};
    const auto incoming_cells = fragment_captures.empty() ? IncomingCells::kReject : IncomingCells::kConditional;
    ValueMethod values;
    std::optional<PhasedMethod> phased;
    // A detached value graph has no module alias owner. Share the phased
    // module guard and destination proofs even without an exception region.
    const bool module_template = member && member->TemplateSite() && scope && scope->module_enclosure &&
        std::ranges::any_of(body->instructions, [](const auto& instruction) {
          return std::holds_alternative<analysis::ModuleLoad>(analysis::LiftModuleLoad(instruction.decoded));
        });
    if (async_template || generator || !body->tries.empty() || module_template) {
      receipt = MethodRouteReceipt{};
      receipt->identity = identity; receipt->method = method.offset; receipt->record = method.owner_offset;
      receipt->route = SourceRoute::kValueTree; receipt->stage = SourceStage::kDecoded;
      receipt->coverage = Coverage::kUnsupported;
      std::optional<PhasedModuleBinding> modules;
      if (scope && scope->module_enclosure) {
        const auto& enclosure = *scope->module_enclosure;
        if (enclosure.Identity() != identity || enclosure.Context().record() != method.owner_offset ||
            !enclosure.Context().ForOwner(file, method.owner_offset)) {
          receipt->failure = RouteFailure{RouteFailureClass::kUnproved, ValueRouteError::kContextStage, {}};
          throw Error::kContext;
        }
        modules.emplace(PhasedModuleBinding{file, header, index, enclosure.Context(), enclosure.Owner()});
      }
      auto built = generator
          ? PhasedMethod::Build(*context, *body, modules ? &*modules : nullptr,
                generator->awaits, generator->source_pcs, generator->yields,
                raw_generator ? std::optional{generator->creation} : std::nullopt, private_fields)
          : PhasedMethod::Build(*context, *body, modules ? &*modules : nullptr,
                awaits, origins, {}, {}, private_fields, fragment_captures);
      auto* result = std::get_if<PhasedMethod>(&built);
      if (!result) {
        if (const auto* failure = std::get_if<EvaluationFailure>(&built)) throw *failure;
        const auto error = std::get<PhasedMethodError>(built);
        const auto category = error == PhasedMethodError::kResourceLimit ? RouteFailureClass::kMemoryLimit
            : error == PhasedMethodError::kWorkLimit ? RouteFailureClass::kWorkLimit : RouteFailureClass::kUnproved;
        // The owner publishes no intermediate mutable product on failure.
        // Keep the last retained stage at decoded, with a matching refusal.
        receipt->failure = RouteFailure{category, ValueRouteError::kInputStage, {}};
        if (error == PhasedMethodError::kResourceLimit) throw Error::kResourceLimit;
        if (error == PhasedMethodError::kWorkLimit) throw Error::kWorkLimit;
        if (error == PhasedMethodError::kControl || error == PhasedMethodError::kRegion) throw Error::kControl;
        if (error == PhasedMethodError::kEvaluation) throw Error::kEvaluation;
        throw Error::kValues;
      }
      phased.emplace(std::move(*result));
      receipt->stage = SourceStage::kValuesVerified;
      receipt->coverage = Coverage::kIncomplete;
    } else {
      values = BuildValueStage(identity, method.offset, method.owner_offset, *body, context->Frame(), private_fields.empty() && !private_constructor && !(member && member->TemplateSite()) ? nullptr : context, private_fields,
          fragment_captures);
      receipt = values.receipt;
      if (!values.graph || values.receipt.stage != SourceStage::kValuesVerified || values.receipt.failure)
        throw Error::kValues;
    }
    std::optional<DefaultBody> defaults;
    if (phased && context->Frame().parameters != context->Length()) throw Error::kParameters;
    if (!phased && context->Frame().parameters != context->Length())
      defaults.emplace(DefaultParameters(*values.graph, context->Frame().parameters,
                                         context->Length()));
    const auto& graph = phased ? phased->Graph() : defaults ? defaults->Graph() : *values.graph;
    receipt->work_revision = graph.revision.value;
    std::optional<CellPlan> cells;
    std::optional<CellInitializations> initialization;
    if (values.environments) {
      // A projected default body has a new identity. Never reuse a topology or
      // cell plan across that boundary merely because the PCs look unchanged.
      if (values.environments->revision != graph.revision || values.environments->cfg_revision != graph.cfg_revision) {
        auto rebuilt = analysis::BuildValueEnvironments(graph);
        auto* environments = std::get_if<analysis::ValueEnvironments>(&rebuilt);
        if (!environments) {
          const auto error = std::get<analysis::ValueEnvironmentError>(rebuilt);
          if (error == analysis::ValueEnvironmentError::kResourceLimit) throw Error::kResourceLimit;
          if (error == analysis::ValueEnvironmentError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kValues;
        }
        values.environments = std::move(*environments);
      }
      auto planned = BuildCellPlan(graph, *values.environments);
      auto* plan = std::get_if<CellPlan>(&planned);
      if (!plan) {
        const auto error = std::get<CellError>(planned);
        if (error == CellError::kResourceLimit) throw Error::kResourceLimit;
        if (error == CellError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kValues;
      }
      cells = std::move(*plan);
      auto initialized = BuildCellInitializations(graph, *values.environments, *cells,
          analysis::ClosureWrites::kUnknown);
      auto* initializations = std::get_if<CellInitializations>(&initialized);
      if (!initializations) {
        const auto error = std::get<CellInitializationError>(initialized);
        if (error == CellInitializationError::kResourceLimit) throw Error::kResourceLimit;
        if (error == CellInitializationError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kValues;
      }
      initialization = std::move(*initializations);
      // Binding topology alone does not authorize source cell reads/stores.
      // Evaluation remains gated until lifetime and AST correspondence close.
    }
    std::optional<ControlResult> regions;
    if (!phased) regions = BuildControlPlan(graph);
    const auto* control = phased ? &phased->Control() : std::get_if<ControlPlan>(&*regions);
    if (!control) {
      const auto error = ControlResultError(*regions);
      if (error == ControlError::kResourceLimit) throw Error::kResourceLimit;
      if (error == ControlError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kControl;
    }
    std::optional<CellLifetimes> lifetimes;
    if (cells) {
      auto placed = BuildCellLifetimes(graph, *values.environments, *cells, *control);
      auto* scopes = std::get_if<CellLifetimes>(&placed);
      if (!scopes) {
        const auto error = std::get<CellLifetimeError>(placed);
        if (error == CellLifetimeError::kResourceLimit) throw Error::kResourceLimit;
        if (error == CellLifetimeError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kControl;
      }
      lifetimes = std::move(*scopes);
    }
    receipt->stage = SourceStage::kControlFrozen;
    std::optional<std::variant<EvaluationPlan, EvaluationFailure>> evaluated;
    // A template fragment can preserve a callee snapshot across an
    // argument effect only when the printer can bind the receiver call.
    HostOperationSet host;
    if (member && member->TemplateSite() && scope &&
        AvailableHostOperations(scope).Contains(HostOperation::kCallReceiver))
      host.Add(HostOperation::kCallReceiver);
    if (!phased) evaluated = BuildEvaluationPlan(graph, incoming_cells, {}, {}, {}, {},
        analysis::ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {}, nullptr, {}, {}, {},
        EvaluationPlan::CellCoverage::kAccesses, SelectReceiverUses(host));
    const auto* evaluation = phased ? &phased->Evaluation() : std::get_if<EvaluationPlan>(&*evaluated);
    if (!evaluation) {
      auto error = std::get<EvaluationFailure>(*evaluated);
      error.evaluation.location.method = context->Target();
      throw error;
    }
    // Detached preparation cannot publish child creations. Conditional cells
    // are allowed only for a marked fragment backed by the checked prefix.
    if (!evaluation->functions.empty() ||
        (!evaluation->modules.empty() && (!phased || !phased->Modules())) ||
        (evaluation->cells && evaluation->cells->incoming != incoming_cells))
      throw Error::kEvaluation;
    auto syntax_result = ResolveFunctionSyntax(
        file, header, index, *context, *body, graph,
        {context->Position().value},
        defaults ? defaults->SignatureConstants() : std::span<const SignatureConstant>{},
        evaluation->cells ? &evaluation->cells->cells : nullptr,
        evaluation->cells ? evaluation->cells->environments.get() : nullptr,
        nullptr, nullptr, phased ? phased->Modules() : nullptr);
    auto* resolved_syntax = std::get_if<ResolvedSyntax>(&syntax_result);
    if (!resolved_syntax) {
      const auto& failure = std::get<SyntaxResolutionFailure>(syntax_result);
      std::visit([](const auto& error) {
        using T = std::decay_t<decltype(error)>;
        if constexpr (std::is_same_v<T, SyntaxResolutionError>) {
          switch (error) {
            case SyntaxResolutionError::kContext: throw Error::kContext;
            case SyntaxResolutionError::kParameters: throw Error::kParameters;
            case SyntaxResolutionError::kResourceLimit: throw Error::kResourceLimit;
            case SyntaxResolutionError::kWorkLimit: throw Error::kWorkLimit;
          }
        } else if constexpr (std::is_same_v<T, TreeConstantError>) {
          if (error == TreeConstantError::kResourceLimit) throw Error::kResourceLimit;
          if (error == TreeConstantError::kWorkLimit) throw Error::kWorkLimit;
        } else if constexpr (std::is_same_v<T, SyntaxRestFailure>) {
          throw Error::kParameters;
        } else if constexpr (std::is_same_v<T, ConcurrentFailure>) {
          if(error.kind==ConcurrentError::kResourceLimit)throw Error::kResourceLimit;
          if(error.kind==ConcurrentError::kWorkLimit)throw Error::kWorkLimit;
          throw Error::kContext;
        } else {
          static_assert(std::is_same_v<T, abc::MetadataError>);
          if (error == abc::MetadataError::kResourceLimit) throw Error::kResourceLimit;
          if (error == abc::MetadataError::kFileChanged) throw Error::kFileChanged;
        }
      }, failure);
      throw Error::kConstants;
    }
    if (phased && phased->Modules()) {
      const auto& modules = *phased->Modules();
      auto& syntax = resolved_syntax->syntax;
      if (!syntax.modules.empty() || modules.first_name.value != 0 ||
          syntax.names.size() > std::numeric_limits<std::uint32_t>::max() ||
          modules.names.size() > std::numeric_limits<std::uint32_t>::max() - syntax.names.size())
        throw Error::kTree;
      const auto first = static_cast<std::uint32_t>(syntax.names.size());
      // Admit replacement vector storage before reserve; the old arena can
      // coexist during reallocation. Conservative charges stay method-local.
      syntax.names.reserve(syntax.names.size() + modules.names.size());
      for (const auto& name : modules.names) {
        syntax.names.push_back(name);
      }
      syntax.modules = modules.aliases;
      for (auto& alias : syntax.modules) { alias.name.value += first; }
    }
    auto& fragment = resolved_syntax->syntax;
    if (!fragment_captures.empty() && evaluation->cells) {
      const auto parent = fragment_captures.front().target.owner;
      if (fragment.owner == parent) fragment.owner = {parent.value == 0 ? 1U : 0U};
      const auto grow = [&]<class T>(std::vector<T>& rows) {
        if (rows.size() < rows.capacity()) return;
        const auto capacity = rows.size() + rows.size()/2 + 1;
        rows.reserve(capacity);
      };
      const auto& cells = evaluation->cells->cells.cells;
      for (std::size_t i = 0; i < cells.size(); ++i) {
        const auto* incoming = std::get_if<IncomingCell>(&cells[i].storage);
        if (!incoming) continue;
        const auto* capture = FindPrefixCapture(fragment_captures,{incoming->depth,incoming->slot});
        if (!capture || capture->target.owner != parent || capture->name.empty() ||
            fragment.names.size() >= std::numeric_limits<std::uint32_t>::max())
          throw Error::kContext;
        grow(fragment.captures);
        grow(fragment.names);
        fragment.captures.push_back({{static_cast<std::uint32_t>(i)},capture->target,
            {static_cast<std::uint32_t>(fragment.names.size())}});
        const auto& name = fragment.names.emplace_back(capture->name);
      }
    }
    const auto capture_count = fragment.captures.size();
    auto constant_view = resolved_syntax->View();
    if (member && member->TemplateSite() && scope) {
      constant_view.host_operations = host;
      constant_view.destination = scope->family_destination;
    }
    auto syntax = std::move(resolved_syntax->syntax);

    auto constructed = [&]() -> std::variant<ConstructedFunction, FunctionTreeFailure> {
      if (!phased) return BuildFunctionTree(graph, *control, *evaluation,
          std::move(syntax), constant_view);
      auto drafted = BuildExceptionFunctionDraft(graph, phased->TreeInput(*body), *evaluation,
          std::move(syntax), constant_view);
      if (auto* result = std::get_if<ExceptionFunctionDraft>(&drafted))
        return ConstructedFunction{std::move(result->tree), std::move(result->flow)};
      return std::get<FunctionTreeFailure>(drafted);
    }();
    auto* function = std::get_if<ConstructedFunction>(&constructed);
    if (!function) {
      const auto error = std::get<FunctionTreeFailure>(constructed);
      if (error == FunctionTreeError::kResourceLimit) throw Error::kResourceLimit;
      if (error == FunctionTreeError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kTree;
    }
    if (function->tree.capture_scope.has_value() != (capture_count != 0) ||
        function->tree.captures.size() != capture_count ||
        function->tree.parameters.size() != context->Frame().parameters ||
        function->tree.module_domain != context->ModuleDomain() ||
        function->tree.home_object != (context->ClassContext() ? HomeObjectBinding::kClass : HomeObjectBinding::kNone) ||
        function->tree.callable != context->Callable() || function->tree.strictness != context->Mode() ||
        function->tree.method != context->Target() || function->tree.identity != context->Identity()) throw Error::kTree;
    if (phased && phased->Modules()) {
      const auto aliases = VerifyModuleAliasTree(*phased->Modules(), *evaluation, function->tree);
      const auto* checked = std::get_if<std::uint64_t>(&aliases);
      if (!checked) {
        const auto error = std::get<ModuleAliasTreeError>(aliases);
        if (error == ModuleAliasTreeError::kResourceLimit) throw Error::kResourceLimit;
        if (error == ModuleAliasTreeError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kTree;
      }
    }
    const auto destination = VerifyModuleDestination(function->tree, method.owner_offset, scope);
    const auto* checked_destination = std::get_if<ModuleDestination>(&destination);
    if (!checked_destination) {
      const auto error = std::get<ModuleEnclosureError>(destination);
      if (error == ModuleEnclosureError::kResourceLimit) throw Error::kResourceLimit;
      if (error == ModuleEnclosureError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kContext;
    }
    if (defaults) {
      // Keep original and residual IR alive until BOTH signature migration and
      // residual body correspondence succeed. No caller-supplied certificate
      // or legacy writer can fill a gap in this publication boundary.
      const DefaultSignatureContext signature_context{*control,*evaluation,&constant_view};
      const auto signature = BuildDefaultSignature(*defaults, function->tree, &signature_context);
      const auto* proof = std::get_if<DefaultSignatureProof>(&signature);
      if (!proof) {
        const auto error = std::get<DefaultSignatureError>(signature);
        if (error == DefaultSignatureError::kResourceLimit) throw Error::kResourceLimit;
        if (error == DefaultSignatureError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kParameters;
      }
      auto semantics = VerifyTreeSemantics(graph, *control, *evaluation,
          function->tree, constant_view);
      auto* verified = std::get_if<TreeSemantics>(&semantics);
      if (!verified) {
        const auto error = std::get<TreeSemanticError>(semantics);
        if (error == TreeSemanticError::kResourceLimit) throw Error::kResourceLimit;
        if (error == TreeSemanticError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kTree;
      }
      function->flow = std::move(verified->flow);
    }
    if (!function->flow) throw Error::kTree;
    const auto super = VerifyStandaloneSuper(function->tree, function->flow->original.get());
    if (const auto* error = std::get_if<FamilyError>(&super)) {
      if (*error == FamilyError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == FamilyError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kTree;
    }
    const auto globals = VerifyTreeGlobals(function->tree, scope);
    const auto* checked_globals = std::get_if<TreeGlobals>(&globals);
    if (!checked_globals) {
      const auto error = std::get<TreeGlobalError>(globals);
      if (error == TreeGlobalError::kResourceLimit) throw Error::kResourceLimit;
      if (error == TreeGlobalError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kContext;
    }
    const auto for_of=phased?phased->TreeInput(*body).for_of:std::optional<ForOfEvaluationInput>{};
    const RestAbiInput rest_input{*body,
        evaluation->cells ? evaluation->cells->environments.get() : nullptr,
        nullptr, phased ? phased->Modules() : nullptr};
    auto census = phased ? BuildPhasedFunctionAbi(graph, *evaluation, function->tree,
        context->Frame(), context->Length(),for_of?&*for_of:nullptr, &rest_input) :
        BuildFunctionAbi(graph, function->tree, context->Frame(), context->Length(),
                         &rest_input, evaluation);
    auto* abi = std::get_if<ConstructedAbi>(&census);
    if (!abi) {
      const auto error = std::get<FunctionAbiError>(census);
      if (error == FunctionAbiError::kResourceLimit) throw Error::kResourceLimit;
      if (error == FunctionAbiError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kAbi;
    }
    if (file.CheckReadConsistency()) throw Error::kFileChanged;
    receipt->stage = SourceStage::kTreeVerified;
    receipt->coverage = Coverage::kIncomplete;  // No printer/publication ran.
    storage->tree = std::move(function->tree); storage->receipt = *receipt;
    storage->flow = std::move(*function->flow);
    storage->abi = std::move(abi->abi);
    return VerifiedFunction(std::move(storage));
  } catch (const EvaluationFailure& error) {
    const auto kind = error.kind == EvaluationError::kResourceLimit ? Error::kResourceLimit :
        error.kind == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kEvaluation;
    if (receipt) {
      receipt->failure = FamilyRouteFailure(error);
      // Standalone phased preparation retains only its decoded receipt on
      // refusal. Preserve that stage contract while retaining the typed leaf.
      if (receipt->stage == SourceStage::kDecoded)
        receipt->failure->reason = ValueRouteError::kInputStage;
    }
    return FunctionPrepareFailure{kind, receipt, error.evaluation.location.pc, error};
  } catch (Error error) { return FunctionPrepareFailure{error, receipt, {}};
  } catch (const std::bad_alloc&) { return FunctionPrepareFailure{Error::kResourceLimit, receipt, {}};
  } catch (const std::length_error&) { return FunctionPrepareFailure{Error::kResourceLimit, receipt, {}}; }
}
}  // namespace abcd::source

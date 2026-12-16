// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "concurrent_completion.h"
#include "syntax_resolution.h"
#include "rest_ownership.h"

#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "debug_names.h"
#include "parameter_cell_names.h"
#include "cell_names.h"
#include "phased_function_file.h"
#include "abcd/analysis/rest_arguments.h"
#include "abcd/corpus/abc_file.h"

namespace abcd::source {
namespace {
using Error = SyntaxResolutionError;
void Require(bool condition, Error error) { if (!condition) throw error; }
}  // namespace
std::variant<ResolvedSyntax, SyntaxResolutionFailure> ResolveFunctionSyntax(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const FunctionContext& context,
    const abc::MethodBody& body, const analysis::ValueProgram& graph,
    FunctionOwnerId owner,
    std::span<const SignatureConstant> signature, const CellPlan* cells,
    const analysis::ValueEnvironments* environments,
    const ObjectDescriptorPlan* object_descriptors, const FilePhasedFunction* phases,
    const ModuleAliases* modules,
    std::optional<ConcurrentParameterCapture> concurrent_parameter) {
  try {
    const auto& identity = context.Identity();
    Require(context.Position().value < index.methods.size() &&
        index.methods[context.Position().value].offset == context.Target() &&
        identity.profile == header.profile && identity.abc_version == header.version &&
        identity.file_size == header.file_size, Error::kContext);
    const auto& method = index.methods[context.Position().value];
    auto resolved = ResolveTreeConstants(file, header, index, method.offset, graph, signature, {}, object_descriptors);
    if (const auto* error = std::get_if<TreeConstantError>(&resolved)) return SyntaxResolutionFailure{*error};
    if (const auto* error = std::get_if<abc::MetadataError>(&resolved)) return SyntaxResolutionFailure{*error};
    ResolvedSyntax result;
    auto constants = std::get<TreeConstants>(std::move(resolved));
    result.value_revision = constants.value_revision; result.cfg_revision = constants.cfg_revision;
    result.operations = std::move(constants.operations);
    result.number_type_text = constants.number_type_text;
    result.properties = std::move(constants.properties);
    result.object_keys = std::move(constants.object_keys);
    result.object_descriptors = constants.object_descriptors;
    auto& syntax = result.syntax;
    syntax.identity = identity; syntax.method = method.offset; syntax.owner = owner;
    syntax.callable = context.Callable(); syntax.strictness = context.Mode();
    syntax.module_domain = context.ModuleDomain();
    syntax.module_entry = context.IsModuleEntry();
    if(const auto* site=context.ConstructorSite();site && site->creation.kind==abc::ClassKind::kSendable) {
      Require(SendableOutput(identity.contract)==SendableOutputPolicy::kArkDirectiveV1,Error::kContext);
      syntax.sendable=SendableDirective{method.offset,site->creator,site->pc,site->creation.constructor,site->creation.literal};
    }
    if (context.IsSendableFunction()) {
      syntax.sendable = context.Occurrence().SendableFunction(method.offset);
      Require(syntax.sendable.has_value(), Error::kContext);
      // Sendable functions do not capture the creator's ordinary lexical frame.
      // A module Sendable slot is available only through the proved clone/head
      // receipt. Family and operand validation still bind its source symbol.
      if (cells) for (const auto& cell : cells->cells) {
        Require(!std::holds_alternative<IncomingCell>(cell.storage), Error::kContext);
      }
      for (const auto& op : graph.ops) {
        if (op.life != analysis::ValueLife::kLive) continue;
        if (std::holds_alternative<analysis::SendableLoad>(op.operation)) {
          const analysis::InstructionId site{graph.origins[op.origin.value].site.value};
          const auto initialized = phases ? phases->Phases().InitializedSendableLoads()
                                          : std::span<const analysis::InstructionId>{};
          // FilePhasedFunction verified guard identity and dispatch against
          // this graph. A class binding still performs its TDZ check at use.
          Require(std::ranges::binary_search(initialized, site) ||
              (phases && std::ranges::binary_search(phases->Phases().GuardedSendableSlots(),
                  site, {}, &analysis::GuardedSendableSlot::load)), Error::kContext);
          continue;
        }
        // STMODULEVAR writes an ESM slot, distinct from SendableStore.
        // BindModuleAliases proves initialization and exact slot ownership
        // after syntax resolution. Preserve the original load domain too.
        Require(!std::holds_alternative<analysis::ValueDynamicImport>(op.operation) &&
            !std::holds_alternative<analysis::SendableStore>(op.operation) &&
            !std::holds_alternative<analysis::SendableClassLoad>(op.operation), Error::kContext);
      }
    }
    if(context.Concurrent()) {
      if (!IsAsyncCallable(context.Callable())) {
        auto proof=BuildConcurrentCompletion(graph);
        if(const auto* e=std::get_if<ConcurrentFailure>(&proof)) {
          auto failure=context.Concurrent()->location;failure.kind=e->kind;failure.operation=e->operation;failure.use=e->use;failure.returned=e->returned;failure.pc=e->pc;failure.working_pc=e->working_pc;
          return SyntaxResolutionFailure{failure};
        }
      }
      auto directive=ProveConcurrentDirective(context,graph,&body,phases,concurrent_parameter);
      if(const auto* e=std::get_if<ConcurrentFailure>(&directive))return SyntaxResolutionFailure{*e};
      syntax.concurrent=std::get<ConcurrentDirective>(std::move(directive));
    }
    // Only a validated class creation/member occurrence supplies this binding.
    // DEFINEFUNC/arrow inheritance is deliberately not inferred from spelling.
    syntax.home_object = context.ClassContext() ? HomeObjectBinding::kClass : HomeObjectBinding::kNone;
    syntax.names = std::move(constants.names);
    syntax.texts = std::move(constants.texts);
    // Method runtime names do not introduce a named-function self binding. An
    // object-literal method keeps its runtime name only so shorthand printing
    // can require it to equal the key (no self binding is derived from it).
    if (context.CreationSite() && (context.ObjectDefinition() || !IsMethodCallable(context.Callable()) ||
        context.CreationSite()->property != analysis::kNoLiteralProperty)) {
      Require(syntax.names.size() < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      syntax.names.reserve(syntax.names.size() + 1);
      const auto name = context.Name();
      syntax.inferred_name = NameId{static_cast<std::uint32_t>(syntax.names.size())};
      syntax.names.emplace_back(name);
    }
    const auto& frame = context.Frame();
    syntax.parameters.resize(frame.parameters);
    if (method.debug_info) {
      abc::DebugScopes scopes;
      const auto recovered = RecoverParameterNames(file, header, method, frame, body, {}, ParameterNameDomain::kSourceTree, &scopes);
      if (const auto error = ResolveDebugNames(file, header, frame, body, graph, scopes,
              syntax.names, syntax.debug_names)) return SyntaxResolutionFailure{*error};
      if (const auto* error = std::get_if<abc::MetadataError>(&recovered)) {
        if (*error == abc::MetadataError::kResourceLimit || *error == abc::MetadataError::kFileChanged)
          return SyntaxResolutionFailure{*error};
        return SyntaxResolutionFailure{Error::kParameters};
      }
      if (const auto* error = std::get_if<ParameterNameError>(&recovered)) {
        // Lack of debug proof keeps synthesized names, never guessed register
        // aliases. Resource failure is not permission to change the naming plan.
        switch (*error) {
          case ParameterNameError::kUnproven: break;
          case ParameterNameError::kResourceLimit: throw Error::kResourceLimit;
        }
      } else {
        const auto& parameters = std::get<RecoveredParameters>(recovered);
        Require(parameters.names.size() == frame.parameters, Error::kParameters);
        constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
        Require(syntax.names.size() <= kMaxId - frame.parameters, Error::kResourceLimit);
        syntax.names.reserve(syntax.names.size() + frame.parameters);
        for (std::size_t i = 0; i < parameters.names.size(); ++i) {
          if (!parameters.names[i]) continue;
          const auto& name = *parameters.names[i];
          const NameId id{static_cast<std::uint32_t>(syntax.names.size())};
          syntax.names.emplace_back(name.begin(), name.end());
          syntax.parameters[i] = {id, NameEvidence::kDebugRange};
        }
      }
    }
    std::optional<std::uint16_t> rest_argument;
    for (const auto& op : graph.ops) {
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto* rest = std::get_if<analysis::ValueRestArguments>(&op.operation);
      if (!rest) continue;
      rest_argument = rest->first_argument;
      break;
    }
    if (rest_argument) {
      // Hoist only an allocation owned by this argument frame. CFG effects
      // and SSA origins establish this; compiler copy order and local numbers
      // do not define native rest. Independent arrays/scalar slots stay distinct.
      // The ABI verifies source length after default initializers are attached.
      RestOwnershipFailure location;
      const auto* guarded = phases ? &phases->GuardedReads() : nullptr;
      const RestFrameEvidence frame_evidence{syntax.strictness, cells,
          phases ? phases->Phases().Modules() : modules};
      const auto ownership =
          ProveRestOwnership(graph, body, frame, *rest_argument,
                             &location, environments, guarded, frame_evidence);
      if (const auto* error = std::get_if<RestOwnershipError>(&ownership)) {
        if (*error == RestOwnershipError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == RestOwnershipError::kWorkLimit) throw Error::kWorkLimit;
        return SyntaxResolutionFailure{SyntaxRestFailure{
            Error::kParameters, *error, location.operation, location.pc}};
      }
      const auto& proof = std::get<RestOwnership>(ownership);
      if (!proof.declarations.empty()) {
        const auto verified =
            VerifyRestOwnership(graph, body, frame, *rest_argument, proof, environments, guarded, frame_evidence);
        if (const auto* error = std::get_if<RestOwnershipError>(&verified)) {
          if (*error == RestOwnershipError::kResourceLimit)
            throw Error::kResourceLimit;
          if (*error == RestOwnershipError::kWorkLimit) throw Error::kWorkLimit;
          return SyntaxResolutionFailure{
              SyntaxRestFailure{Error::kParameters, *error, {}, {}}};
        }
      }
      syntax.parameters[*rest_argument].rest = true;
    }
    // Scope literals name proven storage, never infer storage from spelling.
    // Every callable shares this adapter; record-only naming loses captures in
    // methods/children. Binding scopes and collisions remain tree obligations.
    auto named = ResolveCellNames(file, header, index, method.offset, graph,
        syntax.names, syntax.locals);
    if (const auto* error = std::get_if<abc::MetadataError>(&named)) {
      return SyntaxResolutionFailure{*error};
    }
    if (const auto* error = std::get_if<TreeConstantError>(&named)) return SyntaxResolutionFailure{*error};
    if (cells) {
      const auto preferred = NameCellParameters(graph, *cells, syntax);
      if (const auto* error = std::get_if<ParameterCellNameError>(&preferred)) switch (*error) {
        case ParameterCellNameError::kInput: throw Error::kParameters;
        case ParameterCellNameError::kResourceLimit: throw Error::kResourceLimit;
        case ParameterCellNameError::kWorkLimit: throw Error::kWorkLimit;
      }
    }
    if (file.CheckReadConsistency()) return SyntaxResolutionFailure{abc::MetadataError::kFileChanged};
    return result;
  } catch (Error error) { return SyntaxResolutionFailure{error};
  } catch (const std::bad_alloc&) { return SyntaxResolutionFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return SyntaxResolutionFailure{Error::kResourceLimit}; }
}
}  // namespace abcd::source

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/value_operation.h"
#include "../analysis/value_use_topology.h"
#include "function_values.h"
#include "function_captures.h"
#include "array_allocation_motion.h"
#include "method_performance.h"

#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"

namespace abcd::source {
std::variant<FunctionValues, FunctionValueFailure> BuildFunctionValues(
    const FunctionInput& owner, const abc::MethodBody& body,
    const abc::FrameLayout& frame) {
  const MethodPerformanceScope performance(MethodPhase::kPrepare);
  const auto& input = owner.Input();
  const auto& proof = owner.Proof();
  auto stage = SourceStage::kInputVerified;
  std::optional<std::uint64_t> revision;
  const auto fail = [&](RouteFailureClass kind, ValueRouteError reason,
                        std::optional<abc::CodeOffset> pc = {}) {
    return FunctionValueFailure{stage, {kind, reason, pc}, revision};
  };
  // Same failure with its typed leaf cause (S2).
  const auto fail_with = [&]<class E>(RouteFailureClass kind, ValueRouteError reason,
                                      E cause, std::optional<abc::CodeOffset> pc = {}) {
    auto failure = fail(kind, reason, pc);
    AppendFailureCause(failure.cause.causes, cause);
    return failure;
  };
  auto imported = analysis::ImportNormalValues(body, input, proof, frame);
  auto* graph = std::get_if<analysis::ValueProgram>(&imported);
  if (!graph) {
    const auto& error = std::get<analysis::ValueImportFailure>(imported);
    auto kind = RouteFailureClass::kInvariantViolation;
    switch (error.kind) {
      case analysis::ValueImportError::kUnsupportedOperation:
      case analysis::ValueImportError::kExceptionFlow:
      case analysis::ValueImportError::kUnreachableFlow:
      case analysis::ValueImportError::kResumeFlow: kind = RouteFailureClass::kUnsupported; break;
      case analysis::ValueImportError::kWorkLimit: kind = RouteFailureClass::kWorkLimit; break;
      case analysis::ValueImportError::kResourceLimit: kind = RouteFailureClass::kMemoryLimit; break;
      case analysis::ValueImportError::kInputMismatch:
      case analysis::ValueImportError::kOperandMismatch:
      case analysis::ValueImportError::kInvalidPhi:
      case analysis::ValueImportError::kInvalidGraph: break;
    }
    return fail_with(kind, ValueRouteError::kImportStage, error.kind, error.pc);
  }
  // Import admitted normal block-map storage and the use/view scratch. The
  // independent consumer needs original block cardinality after compaction.
  // Import correspondence and simplification inspect the same frozen graph.
  // The candidate has a distinct owner until publication advances the revision.
  std::optional<analysis::ScopedValueUseTopology> imported_uses(std::in_place, *graph);
  const auto verified = analysis::VerifyImportedValues(*graph, input, proof, frame);
  if (verified)
    return fail_with(verified->kind == analysis::ValueImportError::kWorkLimit
                         ? RouteFailureClass::kWorkLimit :
                     verified->kind == analysis::ValueImportError::kResourceLimit
                         ? RouteFailureClass::kMemoryLimit : RouteFailureClass::kInvariantViolation,
                     ValueRouteError::kImportStage, verified->kind, verified->pc);
  stage = SourceStage::kValuesImported;
  revision = graph->revision.value;
  const auto simplified = analysis::SimplifyValues(*graph, graph->revision);
  imported_uses.reset();
  if (const auto* error = std::get_if<analysis::ValueSimplifyError>(&simplified)) {
    auto kind = RouteFailureClass::kInvariantViolation;
    switch (*error) {
      case analysis::ValueSimplifyError::kWorkLimit: kind = RouteFailureClass::kWorkLimit; break;
      case analysis::ValueSimplifyError::kResourceLimit: kind = RouteFailureClass::kMemoryLimit; break;
      case analysis::ValueSimplifyError::kUnsupportedFlow: kind = RouteFailureClass::kUnsupported; break;
      case analysis::ValueSimplifyError::kStaleRevision:
      case analysis::ValueSimplifyError::kRevisionLimit:
      case analysis::ValueSimplifyError::kInvalidGraph:
      case analysis::ValueSimplifyError::kCopyCycle: break;
    }
    return fail_with(kind, ValueRouteError::kTransformStage, *error);
  }
  revision = graph->revision.value;
  bool needs_environments = false;
  for (const auto& op : graph->ops) {
    if (op.life != analysis::ValueLife::kLive) continue;
    needs_environments |= analysis::IsValueOperation<analysis::ValueLexicalLoad>(op.operation) ||
        analysis::IsValueOperation<analysis::ValueLexicalStore>(op.operation) ||
        analysis::IsValueOperation<analysis::ValueEnvironmentPush>(op.operation) ||
        analysis::IsValueOperation<analysis::ValueEnvironmentPop>(op.operation) ||
        analysis::IsValueOperation<analysis::ValueCurrentEnvironment>(op.operation) ||
        analysis::IsValueOperation<analysis::ValueFunctionCreation>(op.operation) ||
        analysis::IsValueOperation<analysis::ValueClassCreation>(op.operation);
    // A literal buffer may create methods capturing this environment.
    if (const auto* object = std::get_if<analysis::ValueObjectAllocation>(&op.operation))
      needs_environments |= object->literal.has_value();
    if (needs_environments) break;
  }
  std::optional<analysis::ValueEnvironments> environments;
  std::optional<CellPlan> cells;
  auto motion = SinkArrayAllocations(*graph, owner.Identity().contract);
  if (const auto* error = std::get_if<ArrayMotionError>(&motion))
    return fail(*error == ArrayMotionError::kWorkLimit ? RouteFailureClass::kWorkLimit :
        *error == ArrayMotionError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
        RouteFailureClass::kInvariantViolation, ValueRouteError::kTransformStage);
  revision = graph->revision.value;
  auto guarded = BuildModuleGuards(owner, *graph);
  if (const auto* error = std::get_if<ModuleGuardError>(&guarded)) {
    const auto kind = *error == ModuleGuardError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
        *error == ModuleGuardError::kWorkLimit ? RouteFailureClass::kWorkLimit :
        *error == ModuleGuardError::kUnsupportedProof ? RouteFailureClass::kUnsupported : RouteFailureClass::kInvariantViolation;
    return fail_with(kind, ValueRouteError::kTransformStage, *error);
  }
  auto modules = std::get<ModuleGuards>(std::move(guarded));
  auto heritage = analysis::AnalyzeValueHeritage(*graph);
  if (const auto* error = std::get_if<analysis::ValueHeritageError>(&heritage)) {
    const auto kind = *error == analysis::ValueHeritageError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
        *error == analysis::ValueHeritageError::kWorkLimit ? RouteFailureClass::kWorkLimit :
        *error == analysis::ValueHeritageError::kDomain ? RouteFailureClass::kUnsupported : RouteFailureClass::kInvariantViolation;
    return fail_with(kind, ValueRouteError::kTransformStage, *error);
  }
  auto classes = std::get<analysis::ValueHeritages>(std::move(heritage));
  auto initializer_calls = FindClassInitializerCalls(*graph);
  if (const auto* error = std::get_if<ClassInitializerError>(&initializer_calls)) {
    const auto kind = *error == ClassInitializerError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
        *error == ClassInitializerError::kWorkLimit ? RouteFailureClass::kWorkLimit : RouteFailureClass::kInvariantViolation;
    return fail_with(kind, ValueRouteError::kTransformStage, *error);
  }
  auto initializers = std::get<ClassInitializerCalls>(std::move(initializer_calls));
  auto member_sites = FindClassDefinitions(*graph, &initializers);
  if (const auto* error = std::get_if<ClassDefinitionError>(&member_sites)) {
    const auto kind = *error == ClassDefinitionError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
        *error == ClassDefinitionError::kWorkLimit ? RouteFailureClass::kWorkLimit : RouteFailureClass::kInvariantViolation;
    return fail_with(kind, ValueRouteError::kTransformStage, *error);
  }
  auto definitions = std::get<ClassDefinitionSites>(std::move(member_sites));
  if (needs_environments) {
    auto built = BuildFunctionEnvironments(owner, *graph);
    if (const auto* error = std::get_if<analysis::ValueEnvironmentError>(&built)) {
      const auto kind = *error == analysis::ValueEnvironmentError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
          *error == analysis::ValueEnvironmentError::kWorkLimit ? RouteFailureClass::kWorkLimit : RouteFailureClass::kUnproved;
      return fail_with(kind, ValueRouteError::kTransformStage, *error);
    }
    if (const auto* error = std::get_if<FunctionCaptureError>(&built)) {
      auto kind = RouteFailureClass::kInvariantViolation;
      switch (*error) {
        case FunctionCaptureError::kResourceLimit: kind = RouteFailureClass::kMemoryLimit; break;
        case FunctionCaptureError::kWorkLimit: kind = RouteFailureClass::kWorkLimit; break;
        case FunctionCaptureError::kEnvironment:
        case FunctionCaptureError::kOrigin:
        case FunctionCaptureError::kCoverage:
        case FunctionCaptureError::kBinding: break;
      }
      return fail_with(kind, ValueRouteError::kTransformStage, *error);
    }
    environments = std::get<analysis::ValueEnvironments>(std::move(built));
    if (owner.Mode() == InputCaptureMode::kConditional) {
      auto planned = BuildCellPlan(*graph, *environments);
      if (const auto* error = std::get_if<CellError>(&planned)) {
        const auto kind = *error == CellError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
            *error == CellError::kWorkLimit ? RouteFailureClass::kWorkLimit : RouteFailureClass::kInvariantViolation;
        return fail_with(kind, ValueRouteError::kTransformStage, *error);
      }
      cells = std::get<CellPlan>(std::move(planned));
    }
  } else if (!owner.Captures().empty()) {
    return fail(RouteFailureClass::kInvariantViolation, ValueRouteError::kTransformStage);
  }
  return FunctionValues{std::move(*graph), std::move(environments), owner.Mode(),
      owner.Identity(), owner.Method(), owner.Record(), std::move(cells), std::move(modules), std::move(classes), std::move(initializers), std::move(definitions)};
}
}  // namespace abcd::source

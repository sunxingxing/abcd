// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "projection_analyses.h"
#include "../phase_arena.h"

namespace abcd::source {
namespace detail {
namespace {
template<class T>
T Unwrap(std::variant<T, TreeStructureError> result) {
  if (const auto* error = std::get_if<TreeStructureError>(&result)) throw *error;
  return std::get<T>(std::move(result));
}

FlowValueEquations Equations(const ProjectionInputs& in, const Request<BindingEquations>& bindings) {
  const auto& plan = in.plan;
  return {in.equations, plan.replacements, bindings.Get(), in.Projection().initialized_reads,
          plan.read_literals, {}, plan.transports, plan.read_sources};
}
}  // namespace

bool PrivateReads::Build(const ProjectionInputs& in) {
  const auto& flow = in.Projection().flow;
  for (const auto& reference : flow.references) {
    if (reference.kind == FlowReferenceKind::kRead &&
        flow.bindings[reference.binding.value].exposure == FlowBindingExposure::kPrivate) return true;
  }
  return false;
}

FlowCycles StatementCycles::Build(const ProjectionInputs& in) {
  return Unwrap(AnalyzeFlowCycles(in.Projection().flow));
}

FlowStatements StatementFacts::Build(const ProjectionInputs& in,
    const Request<StatementCycles>& cycles, const Request<ObservableDemand>& demand) {
  const auto& flow = in.Projection().flow;
  const FlowCycles absent;
  const FlowCycles* repeats = &absent;
  for (const auto& statement : flow.statement_semantics) {
    if (statement && statement->repeat_point) {
      repeats = &cycles.Get();
      break;
    }
  }
  const auto* retained = flow.discarded.empty() ? nullptr : &demand.Get();
  return Unwrap(AnalyzeFlowStatements(flow, *repeats, retained));
}

BindingEquations::Result BindingEquations::Build(const ProjectionInputs& in) {
  Result bindings(in.tree.symbols.size());
  for (std::uint32_t i = 0; i < bindings.size(); ++i) {
    if (const auto literal = in.plan.literals[i]) bindings[i] = FlowPrimitiveReference{*literal};
    else bindings[i] = FlowBindingValue{in.plan.ReadBinding(SymbolId{i})};
  }
  return bindings;
}

LiveBindingBoundaries ReadBoundaries::Build(const ProjectionInputs& in, const Request<AllReads>& live) {
  return CollectLiveBindingBoundaries(in.Projection().flow, live.Get());
}

FlowReadCoverage ReadCoverage::Build(const ProjectionInputs&, const Request<ReadBoundaries>& boundaries) {
  return Unwrap(AnalyzeFlowReadCoverage(boundaries.Get()));
}

FlowConstants ConstantFacts::Build(const ProjectionInputs& in,
    const Request<BindingEquations>& bindings, const Request<ReadBoundaries>& boundaries) {
  const auto& flow = in.Projection().flow;
  const auto expressions = Equations(in, bindings);
  PhaseArena scratch;
  std::pmr::vector<FlowDefinitionValue> values(flow.definitions.size(), &scratch);
  for (std::size_t i = 0; i < values.size(); ++i) {
    const auto& definition = flow.definitions[i];
    switch (definition.kind) {
      case FlowDefinitionKind::kUndefined: case FlowDefinitionKind::kUndefinedStore:
        values[i] = FlowPrimitiveValue{in.plan.primitives[in.undefined.value], in.undefined};
        break;
      case FlowDefinitionKind::kAssignment: case FlowDefinitionKind::kInitializer:
        if (definition.value) values[i] = FlowExpressionValue{*definition.value};
        break;
      case FlowDefinitionKind::kIterationCopy:
        if (definition.input) values[i] = *definition.input;
        break;
      // Updates compute a new number. Entry and external values remain unknown.
      case FlowDefinitionKind::kUpdate: case FlowDefinitionKind::kRestParameter:
      case FlowDefinitionKind::kParameter: case FlowDefinitionKind::kCatch:
      case FlowDefinitionKind::kClassInner: case FlowDefinitionKind::kFunctionSelf:
        break;
    }
  }
  return Unwrap(AnalyzeFlowConstants(boundaries.Get(), values, expressions,
                                    in.plan.primitives, in.tree.texts));
}

FlowCopies CopyFacts::Build(const ProjectionInputs& in,
    const Request<BindingEquations>& bindings, const Request<AllReads>& live) {
  const auto expressions = Equations(in, bindings);
  return Unwrap(AnalyzeFlowCopies(in.Projection().flow, live.Get(), expressions));
}
}  // namespace detail

void ProjectionAnalyses::Retain(RecoveryFactSet keep) & {
  using namespace detail;
  // Final products own their data. Eviction does not change the input revision.
  if (!keep.Contains(RecoveryFact::kCopies)) Release<CopyFacts>();
  if (!keep.Contains(RecoveryFact::kConstants)) Release<ConstantFacts>();
  if (!keep.Contains(RecoveryFact::kCopies) && !keep.Contains(RecoveryFact::kConstants))
    Release<BindingEquations>();
  if (!keep.Contains(RecoveryFact::kStatements)) Release<StatementFacts>();
  if (!keep.Contains(RecoveryFact::kCycles)) Release<StatementCycles>();
  if (!keep.Contains(RecoveryFact::kDemand)) Release<ObservableDemand>();
  if (!keep.Contains(RecoveryFact::kLiveness)) {
    Release<ReadCoverage>();
    Release<ReadBoundaries>();  // Borrows the published AllReads slot.
    Release<AllReads>();
  }
  if (!keep.Contains(RecoveryFact::kLiveness) && !keep.Contains(RecoveryFact::kDemand))
    Release<FullBindingPaths>();
}
}  // namespace abcd::source

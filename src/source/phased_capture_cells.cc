// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_capture_cells.h"

#include "capture_cell_targets.h"

namespace abcd::source {
namespace {
CaptureCellFailure InputError(const CaptureFailure& error) {
  if (error == CaptureError::kResourceLimit) return CaptureCellError::kResourceLimit;
  if (error == CaptureError::kWorkLimit) return CaptureCellError::kWorkLimit;
  return {CaptureCellError::kInput, error};
}
CaptureParent Parent(const PhasedBody& parent, const abc::MethodBody& body,
    const analysis::ExceptionLocals& locals, const PhasedCreationSite& creation, const CellPlan* cells) {
  const auto input = parent.TreeInput(body).input;
  const auto& graph = parent.Graph();
  const auto before = graph.phases[graph.ops[creation.operation.value].block.value].input;
  const auto& facts = parent.Classes().initializers;
  const auto instances = facts && facts->Matches(graph)
      ? std::span<const ClassInstanceInitializer>{facts->instances}
      : std::span<const ClassInstanceInitializer>{};
  return {parent.Identity(), parent.Target(), graph, parent.CellEnvironments(), cells ? cells : parent.Cells(),
      input.flow.instructions, locals.plan.allocations,
      ScopeFacts(ExceptionScopeFacts{input.flow, input.environments, locals, before,
          true}).ForCreation(graph, creation.instruction), instances};
}
}  // namespace
std::variant<CaptureCells, CaptureCellFailure> BindPhasedCaptureCells(
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const PhasedBody& parent, const abc::MethodBody& body,
    const analysis::ExceptionLocals& locals, const PhasedCreationSite& creation,
    CaptureChild child, const FunctionContext& owner, const CellPlan* parent_cells) {
  auto bound = BindPhasedFunctionInputs(index, lookup, parent, body, locals, creation, child.Input(), owner);
  if (const auto* error = std::get_if<CaptureFailure>(&bound)) return InputError(*error);
  if (std::holds_alternative<InputBindingError>(bound)) return CaptureCellError::kOwner;
  auto input = std::get<CapturePlan>(std::move(bound));
  auto built = BindCaptureTargets(Parent(parent, body, locals, creation, parent_cells), child,
      creation.instruction, creation.binding, std::move(input));
  if (const auto* error = std::get_if<CaptureCellFailure>(&built)) return *error;
  auto result = std::get<CaptureCells>(std::move(built));
  return result;
}
std::variant<std::uint64_t, CaptureCellFailure> VerifyPhasedCaptureCells(
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const PhasedBody& parent, const abc::MethodBody& body,
    const analysis::ExceptionLocals& locals, const PhasedCreationSite& creation,
    CaptureChild child, const FunctionContext& owner, const CaptureCells& plan, const CellPlan* parent_cells) {
  const auto checked = VerifyPhasedFunctionInputs(index, lookup, parent, body, locals, creation,
      child.Input(), owner, plan.input);
  if (const auto* error = std::get_if<CaptureFailure>(&checked)) return InputError(*error);
  if (std::holds_alternative<InputBindingError>(checked)) return CaptureCellError::kOwner;
  const auto verified = VerifyCaptureTargets(Parent(parent, body, locals, creation, parent_cells), child,
      creation.instruction, creation.binding, plan);
  if (const auto* error = std::get_if<CaptureCellFailure>(&verified)) return *error;
  return std::uint64_t{};
}
}  // namespace abcd::source

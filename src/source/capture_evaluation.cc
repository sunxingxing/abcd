// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "capture_evaluation.h"
#include "phased_capture_evaluation.h"

#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
std::variant<CapturedFunctionBinding, CaptureEvaluationFailure> BindVerifiedCaptures(
    const CaptureCells& cells,
    FunctionOwnerId child_owner, std::uint64_t verification_work, analysis::SemanticBudget budget) {
  using Error = CaptureEvaluationError;
  const auto fail = [](Error error) { return CaptureEvaluationFailure{error}; };
  try {
    if (verification_work > budget.work) return fail(Error::kWorkLimit);
    budget.work -= verification_work;
    // VerifyCaptureCells has already matched the real creation occurrence,
    // including method/home metadata. This table maps lexical cells only;
    // expression admission and home-object projection belong to evaluation and
    // source verification, not to this capture correspondence step.
    if (cells.targets.size() > budget.work) return fail(Error::kWorkLimit);
    if (cells.targets.size() > budget.bytes / sizeof(CellId)) return fail(Error::kResourceLimit);
    CapturedFunctionBinding result{{cells.creation, child_owner}};
    result.binding.captures.reserve(cells.targets.size());
    if (result.binding.captures.capacity() > budget.bytes / sizeof(CellId))
      return fail(Error::kResourceLimit);
    for (const auto& target : cells.targets) {
      const auto* cell = std::get_if<ParentCell>(&target.target);
      if (!cell) return fail(Error::kOuterCapture);
      result.binding.captures.push_back(cell->cell);
    }
    result.allocated_bytes = result.binding.captures.capacity() * sizeof(CellId);
    result.work = verification_work + cells.targets.size();
    return result;
  } catch (const std::bad_alloc&) { return fail(Error::kResourceLimit);
  } catch (const std::length_error&) { return fail(Error::kResourceLimit); }
}
}  // namespace
std::variant<CapturedFunctionBinding, CaptureEvaluationFailure> BindCaptureEvaluation(
    const abc::MetadataIndex& index, CaptureFunction parent, CaptureChild child,
    analysis::InstructionId site, const analysis::CreationBinding& creation,
    const CaptureCells& cells, FunctionOwnerId parent_owner,
    FunctionOwnerId child_owner, analysis::SemanticBudget budget) {
  if (parent_owner == child_owner) return CaptureEvaluationFailure{CaptureEvaluationError::kOwner};
  const auto checked = VerifyCaptureCells(index, parent, child, site, creation, cells, budget);
  if (const auto* error = std::get_if<CaptureCellFailure>(&checked)) return CaptureEvaluationFailure{*error};
  return BindVerifiedCaptures(cells, child_owner, std::get<std::uint64_t>(checked), budget);
}
std::variant<CapturedFunctionBinding, CaptureEvaluationFailure> BindPhasedCaptureEvaluation(
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const PhasedBody& parent, const abc::MethodBody& body,
    const analysis::ExceptionLocals& locals, const PhasedCreationSite& creation,
    CaptureChild child, const FunctionContext& owner, const CaptureCells& cells,
    FunctionOwnerId parent_owner, FunctionOwnerId child_owner, analysis::SemanticBudget budget, const CellPlan* parent_cells) {
  if (parent_owner == child_owner) return CaptureEvaluationFailure{CaptureEvaluationError::kOwner};
  const auto checked = VerifyPhasedCaptureCells(index, lookup, parent, body, locals, creation, child, owner, cells, budget, parent_cells);
  if (const auto* error = std::get_if<CaptureCellFailure>(&checked)) return CaptureEvaluationFailure{*error};
  return BindVerifiedCaptures(cells, child_owner, std::get<std::uint64_t>(checked), budget);
}
}  // namespace abcd::source

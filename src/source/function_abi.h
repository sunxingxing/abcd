// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_ABI_BUILD_H_
#define ABCD_SOURCE_FUNCTION_ABI_BUILD_H_

#include "abcd/source/function_abi.h"
#include "abcd/analysis/value_environment.h"

namespace abcd::analysis { struct GuardedReads; }
namespace abcd::source {
// Original frame input and verified environment topology for re-deriving native
// rest ownership when a private, overwritten scalar initialization remains.
struct RestAbiInput {
  const abc::MethodBody& body;
  const analysis::ValueEnvironments* environments;
  const analysis::GuardedReads* guarded_reads = nullptr;
};
struct EvaluationPlan;
struct ForOfEvaluationInput;
enum class FunctionAbiError : std::uint8_t {
  kRevision, kParameter, kEntry, kReceiver, kSyntax, kResourceLimit, kWorkLimit,
  kLength, kEvaluation
};
struct ConstructedAbi {
  FunctionAbi abi;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Requires verified value/tree correspondence and a same-input frame. Binds
// that result to wrapper-facing usage/signature facts in one O(S+U+X+P+I) scan;
// no per-parameter graph walk or source-text analysis. S is symbol count,
// U is operand-use count, X is expression count, P is formal count and I is
// operation count. Frame-receiver reads are counted separately from ABI uses.
// Literal defaults are shape-checked and determine native .length. This
// census does not prove default-prologue movement; the owner must separately
// establish body correspondence and the parameter-environment contract.
// Explicit capture symbols are free bindings, not ABI parameters. This census
// does not discharge their enclosing-owner or creation-site obligations.
// An arrow cannot observe a dynamic receiver entry. Its lexical this reads
// must correspond to the verified enclosing receiver's original checks.
// When supplied, use the same normal evaluation whose tree correspondence the
// caller just verified. Elided operations and aliases do not read the frame.
[[nodiscard]] std::variant<ConstructedAbi, FunctionAbiError> BuildFunctionAbi(
    const analysis::ValueProgram& graph, const FunctionTree& tree,
    const abc::FrameLayout& frame, std::uint32_t length,
    analysis::SemanticBudget budget = {}, const RestAbiInput* rest = nullptr,
    const EvaluationPlan* verified_normal = nullptr,
    std::span<const analysis::OpId> lexical_receiver_checks = {});
// Same census with a freshly checked phased source projection. Elisions/aliases
// suppress their own reads; retained uses count their canonical entry identity.
// Phi/catch inputs are retained, not inferred from generated names or text.
[[nodiscard]] std::variant<ConstructedAbi, FunctionAbiError> BuildPhasedFunctionAbi(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, const FunctionTree& tree,
    const abc::FrameLayout& frame, std::uint32_t length,
    analysis::SemanticBudget budget = {}, const ForOfEvaluationInput* = nullptr, const RestAbiInput* rest = nullptr,
    std::span<const analysis::OpId> lexical_receiver_checks = {});
}  // namespace abcd::source
#endif

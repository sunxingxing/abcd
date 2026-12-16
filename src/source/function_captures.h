// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_CAPTURES_H_
#define ABCD_SOURCE_FUNCTION_CAPTURES_H_

#include "abcd/analysis/value_environment.h"
#include "cell_plan.h"
#include "function_input.h"

namespace abcd::source {
class DefaultBody;
enum class FunctionCaptureError : std::uint8_t {
  kEnvironment, kOrigin, kCoverage, kBinding, kResourceLimit, kWorkLimit
};
// A signature-owned load must have its exact original source port and a
// removed occurrence in the residual. Absence means an ordinary body site.
[[nodiscard]] std::variant<std::optional<IncomingCell>, FunctionCaptureError> CheckSignatureCapture(
    const DefaultBody&, const analysis::ValueProgram&,
    std::span<const analysis::SemanticInstruction>, analysis::InstructionId);
[[nodiscard]] std::variant<analysis::ValueEnvironments, analysis::ValueEnvironmentError, FunctionCaptureError>
BuildFunctionEnvironments(const FunctionInput&, const analysis::ValueProgram&);
// Check incoming cell occurrences after work-graph rewrites against immutable
// input. IDs are connected through original instruction origins, never by
// comparing EnvironmentIds from different indexes or by matching source names.
// This is correspondence only, not parent initialization or child completion.
[[nodiscard]] std::variant<std::uint64_t, FunctionCaptureError> VerifyFunctionCaptures(
    const FunctionInput& input, const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments,
    const DefaultBody* defaults = nullptr);
}  // namespace abcd::source
#endif

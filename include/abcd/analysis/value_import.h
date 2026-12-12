// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_IMPORT_H_
#define ABCD_ANALYSIS_VALUE_IMPORT_H_

#include "abcd/analysis/semantic_validation.h"
#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
enum class ValueImportError : std::uint8_t {
  kUnsupportedOperation, kExceptionFlow, kResumeFlow, kUnreachableFlow, kInputMismatch,
  kOperandMismatch, kInvalidPhi, kInvalidGraph, kWorkLimit, kResourceLimit
};
struct ValueImportFailure {
  ValueImportError kind;
  std::optional<abc::CodeOffset> pc;
};
// Low-level import primitive, not a publishable method receipt. Caller retains an unchanged,
// same-body/profile/frame SemanticMethod and SemanticProof.  No strings/legacy AST. Input
// identity/proof envelopes are mandatory at the source-route boundary. Proven unreachable instructions
// retain their original sites as removed NOP slots with no executable effects; the immutable input
// keeps their operations.
[[nodiscard]] std::variant<ValueProgram, ValueImportFailure> ImportNormalValues(
    const abc::MethodBody& body, const SemanticMethod& method,
    const SemanticProof& proof, const abc::FrameLayout& frame);
// Independent traversal of the unedited imported graph against its immutable
// input. Does not reconstruct another graph or certify transformed revisions.
[[nodiscard]] std::optional<ValueImportFailure> VerifyImportedValues(
    const ValueProgram& graph, const SemanticMethod& method,
    const SemanticProof& proof, const abc::FrameLayout& frame);
}  // namespace abcd::analysis
#endif

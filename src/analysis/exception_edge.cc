// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/exception_edge.h"
#include "abcd/analysis/operation_effects.h"

namespace abcd::analysis {
std::optional<ExceptionEdge> ResolveExceptionEdge(
    const SemanticInstruction& instruction, const ExceptionDispatch& dispatch) {
  if (!ir::PathsFor(ProjectCompletion(instruction.effects.exceptional)).language_throw) return {};
  ExceptionValue value = PendingException{};
  if (const auto* thrown = std::get_if<ThrowOperation>(&instruction.operation);thrown&&thrown->kind==ThrowKind::kValue)
    value = ThrownValue{thrown->value};
  return ExceptionEdge{instruction.pc, dispatch.Find(instruction.pc), value,
                       instruction.effects.exceptional};
}
}  // namespace abcd::analysis

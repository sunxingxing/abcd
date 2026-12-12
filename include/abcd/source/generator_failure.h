// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_FAILURE_H_
#define ABCD_SOURCE_GENERATOR_FAILURE_H_

#include <optional>

#include "abcd/abc/method_body.h"
#include "abcd/source/function_emit_error.h"

namespace abcd::source {
enum class GeneratorCompletionCheck : std::uint8_t {
  kEnvelope, kPrelude, kResumePrefix, kResumeSlots, kResumeDispatch,
  kOriginalRegisters, kModeConstant, kStateDefinition, kErasedDefinition,
  kCompletionCatch, kYield, kReturnCleanup, kCatchInput, kProjection, kHandlerRebase,
  kAwaitLayout, kDelegateCleanup, kDelegateOwnership
};
struct GeneratorCompletionFailure {
  FunctionEmitError kind = FunctionEmitError::kKind;
  GeneratorCompletionCheck cause = GeneratorCompletionCheck::kEnvelope;
  std::optional<abc::CodeOffset> pc;
};
}  // namespace abcd::source
#endif  // ABCD_SOURCE_GENERATOR_FAILURE_H_

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_OBJECT_H_
#define ABCD_SOURCE_FUNCTION_OBJECT_H_

#include "../analysis/value_operation.h"
#include "abcd/analysis/value_ir.h"

namespace abcd::source {
enum class FunctionObjectKind : std::uint8_t { kClass, kFunction };
// OH7 RuntimeDefinefunc and class creation allocate direct JSFunction objects.
// Their identity cannot become a Proxy through property/prototype mutation.
// This says nothing about IsConstructor, the target body, or captures: normal
// native `new` and JSFunction::ConstructInternal both check constructability
// after argument evaluation; family/class publication must still prove syntax.
// Never infer this brand from parameters, names, getter results or wrappers.
[[nodiscard]] inline std::optional<FunctionObjectKind> DirectFunctionObject(
    const analysis::ValueOperation& operation) {
  if (analysis::IsValueOperation<analysis::ValueClassCreation>(operation)) return FunctionObjectKind::kClass;
  if (const auto* function = std::get_if<analysis::ValueFunctionCreation>(&operation);
      function && function->kind == analysis::CreationKind::kFunction &&
      function->home_object == analysis::HomeObjectInput::kCurrentFunction)
    return FunctionObjectKind::kFunction;
  return {};
}
// Operations whose occurrence may install the current lexical environment in a
// family child: functions, classes, private templates and literal buffers whose
// METHOD entries CloneObjectLiteral binds. Capture permission is still proved.
[[nodiscard]] inline bool CapturesEnvironment(const analysis::ValueOperation& operation) {
  if (analysis::IsValueOperation<analysis::ValueFunctionCreation>(operation) ||
      analysis::IsValueOperation<analysis::CreatePrivateNames>(operation) ||
      analysis::IsValueOperation<analysis::ValueClassCreation>(operation)) return true;
  const auto* object = std::get_if<analysis::ValueObjectAllocation>(&operation);
  return object && object->literal.has_value();
}
}  // namespace abcd::source
#endif

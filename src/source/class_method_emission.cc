// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/class_method.h"

#include <algorithm>
#include <limits>

namespace abcd::source {
namespace {
bool SameFrame(const abc::FrameLayout& left, const abc::FrameLayout& right) {
  return left.locals == right.locals && left.function == right.function &&
      left.new_target == right.new_target && left.this_value == right.this_value &&
      left.first_parameter == right.first_parameter && left.parameters == right.parameters &&
      left.registers == right.registers && left.extra_arguments == right.extra_arguments;
}
}  // namespace

FunctionEmissionResult WriteClassMethod(const ClassMethod& method,
    VerifiedFunction function, std::ostream& output, GeneratedOffset destination, const GlobalScope* scope) {
  const auto* creation = function.ClassCreation();
  if (!creation) return FunctionEmitError::kCreation;
  const auto& site = *creation;
  if (method.member.target != site.target || method.member.kind != site.kind ||
      method.placement != site.placement) return FunctionEmitError::kCreation;
  if (method.attributes.sendable) return FunctionEmitError::kSendable;
  if (method.attributes.kind != abc::FunctionKind::kNone ||
      method.effective_kind != EffectiveMethodKind::kOrdinary ||
      function.Tree().callable != CallableKind::kMethod ||
      function.Tree().strictness != Strictness::kStrict)
    return FunctionEmitError::kKind;
  if (!SameFrame(method.frame, function.Frame())) return FunctionEmitError::kFrame;
  if (method.member.length != function.Abi().length ||
      method.member.length != site.length) return FunctionEmitError::kLength;
  if (method.key != function.Name()) return FunctionEmitError::kName;
  const auto& abi = function.Abi();
  if (abi.callable != AbiObservation::kUnobserved ||
      (abi.new_target != AbiObservation::kUnobserved && !NativeNewTarget(function.Tree().identity.contract)) ||
      abi.arguments != AbiObservation::kUnobserved) return FunctionEmitError::kFrame;
  switch (abi.layout) {
    case ParameterLayout::kSimple:
    case ParameterLayout::kLiteralDefaults: break;
    default: return FunctionEmitError::kFrame;
  }

  auto emitted = FunctionEmission::Write(std::move(function), output, destination, scope);
  if (auto* result = std::get_if<FunctionEmission>(&emitted)) return std::move(*result);
  return std::get<TreePrintFailure>(emitted);
}

FunctionEmission::FunctionEmission(VerifiedFunction&& function, PrintedFunction&& positions,
                                   GeneratedRange destination)
    : function_(std::move(function)), positions_(std::move(positions)),
      destination_(destination), receipt_(function_.Receipt()) {
  receipt_.stage = SourceStage::kPrinted;
  receipt_.coverage = Coverage::kComplete;
}

std::variant<FunctionEmission, TreePrintFailure> FunctionEmission::Write(
    VerifiedFunction function, std::ostream& output, GeneratedOffset destination, const GlobalScope* scope) {
  const auto& receipt = function.Receipt();
  if (ValidateRouteReceipt(receipt) || receipt.stage != SourceStage::kTreeVerified)
    return TreePrintError::kUnsupportedContext;
  if (destination.byte == std::numeric_limits<std::size_t>::max()) return TreePrintError::kOutputLimit;
  auto printed = PrintFunctionTree(function, output, scope);
  auto* positions = std::get_if<PrintedFunction>(&printed);
  if (!positions) return std::get<TreePrintFailure>(printed);
  if (positions->bytes > std::numeric_limits<std::size_t>::max() - destination.byte)
    return TreePrintError::kOutputLimit;
  const GeneratedRange range{destination.byte, destination.byte + positions->bytes};
  return FunctionEmission{std::move(function), std::move(*positions), range};
}

std::size_t FunctionEmission::AllocatedBytes() const {
  constexpr auto limit = std::numeric_limits<std::size_t>::max();
  std::size_t owned = sizeof(*this);
  const auto function_bytes = function_.AllocatedBytes();
  if (function_bytes > limit - owned) return limit;
  owned += function_bytes;
  const auto add = [&](const auto& rows) {
    const auto width = sizeof(rows.front());
    if (rows.capacity() > (limit - owned) / width) return false;
    owned += rows.capacity() * width;
    return true;
  };
  if (!add(positions_.parameters) || !add(positions_.expressions) ||
      !add(positions_.properties) || !add(positions_.statements) ||
      !add(positions_.anchors) || !add(positions_.expression_extents) ||
      !add(positions_.property_extents) || !add(positions_.statement_extents)) return limit;
  return owned;
}
}  // namespace abcd::source

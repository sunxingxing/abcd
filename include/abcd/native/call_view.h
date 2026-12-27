// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/call_view.h"
#include "abcd/native/operation.h"

namespace abcd::native {
// The operation owns the physical target operand. Other machine inputs
// remain implicit until a calling convention supplies an argument contract.
using MachineCall = ir::CallView<Operation, NativePhase>;
inline std::optional<MachineCall> ProjectCall(const Point& point, std::size_t index) {
  if (!point.operation) return {};
  const auto& op = *point.operation;
  if (op.op != Op::kCall && op.op != Op::kTailCall) return {};
  return MachineCall{{index, point.Word(index) * 4},
                     op.register_target ? ir::TargetSource::kIndirect : ir::TargetSource::kDirect,
                     op.op == Op::kTailCall ? ir::CallTransfer::kTail : ir::CallTransfer::kOrdinary,
                     op, ProjectEffects(op)};
}
std::optional<MachineCall> ProjectCall(const Point&&, std::size_t) = delete;
}  // namespace abcd::native

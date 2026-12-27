// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/call_view.h"
#include "abcd/native/operation.h"

namespace abcd::native {
// The operation owns the physical target operand. Other machine inputs
// remain implicit until a calling convention supplies an argument contract.
using MachineCall = ir::CallView<Operation, NativePhase>;
std::optional<ir::CallBinding> ProjectBinding(const artifact::ReadingCall& call);
inline std::optional<MachineCall> ProjectCall(const Point& point, std::size_t index) {
  if (!point.operation) return {};
  const auto& op = *point.operation;
  if (op.op != Op::kCall && op.op != Op::kTailCall) return {};
  auto effects = ProjectEffects(op);
  // This projection has no target summary. Even if the instruction
  // itself can only fault (e.g. target authentication), successful
  // dispatch can still enter a callee that unwinds or never returns.
  effects.abrupt = ir::Completion::kUnknown;
  return MachineCall{{index, point.Word(index) * 4},
                     op.register_target ? ir::TargetSource::kIndirect : ir::TargetSource::kDirect,
                     op.op == Op::kTailCall ? ir::CallTransfer::kTail : ir::CallTransfer::kOrdinary,
                     op, effects};
}
std::optional<MachineCall> ProjectCall(const Point&&, std::size_t) = delete;

// Short-lived lowering of a physical call in a fixed-address image. A
// resolved indirect target still reads the register at every occurrence.
struct OpenTransfer {
  std::uint64_t pc;
  std::variant<unsigned, artifact::VirtualAddress> target;
  std::optional<std::uint64_t> resume;
};
std::optional<OpenTransfer> BindOpenTransfer(std::span<const Point> graph, std::size_t site,
                                             const artifact::ReadingCall& call,
                                             std::uint64_t base, const RegisterRoles& roles);
}  // namespace abcd::native

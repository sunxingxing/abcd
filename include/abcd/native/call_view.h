// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/call_view.h"
#include "abcd/native/operation.h"

namespace abcd::native {
// Explicit transfer operands in evaluation order. A direct displacement
// is encoded, not a read. Count never describes the callee's ABI arity.
struct TransferOperand {
  enum class Role { kTarget, kModifier };
  Role role;
  unsigned reg;
  bool stack;
};
struct TransferOperands {
  const Operation& operation;
  std::optional<unsigned> TargetRegister() const {
    if (!operation.register_target) return {};
    return operation.left;
  }
  std::uint32_t Count() const {
    if (!operation.register_target) return 0;
    return operation.AuthenticatesTarget() ? 2 : 1;
  }
  std::optional<TransferOperand> At(std::uint32_t ordinal) const {
    if (ordinal == 0) {
      if (const auto target = TargetRegister())
        return TransferOperand{TransferOperand::Role::kTarget, *target, false};
    } else if (ordinal == 1 && operation.AuthenticatesTarget()) {
      // The zero-register encoding and SP share a number, not a value.
      return TransferOperand{TransferOperand::Role::kModifier, operation.right, operation.right_stack};
    }
    return {};
  }
};
using MachineCall = ir::CallView<TransferOperands, NativePhase>;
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
                     {op}, effects};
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

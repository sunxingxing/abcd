// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <type_traits>
#include <vector>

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
  ir::TargetSource TargetKind() const {
    return operation.register_target ? ir::TargetSource::kIndirect : ir::TargetSource::kDirect;
  }
  static bool IsTarget(TransferOperand operand) { return operand.role == TransferOperand::Role::kTarget; }
  static constexpr std::uint32_t UnitStrideSuffix() { return 0; }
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
  // This projection has no target summary. Even if the instruction
  // itself can only fault (e.g. target authentication), successful
  // dispatch can still enter a callee that unwinds or never returns.
  return MachineCall{{index, point.Word(index) * 4},
                     TransferOperands{op}.TargetKind(),
                     op.op == Op::kTailCall ? ir::CallTransfer::kTail : ir::CallTransfer::kOrdinary,
                     {op}, {{op, false}, {op, true}, ir::Completion::kUnknown}};
}
std::optional<MachineCall> ProjectCall(const Point&&, std::size_t) = delete;

// One closed-over request in the immutable, resolved graph. Borrowed
// only during synchronous lowering. The same register at another site
// (or the same offset in another graph) cannot inherit these arms.
struct GuardedCall {
  const Point* owner;
  ir::CallSite site;
  unsigned reg;
  std::uint64_t link;
  ir::CallTargets<artifact::DispatchTarget> targets;
  ir::CallTransfer transfer = ir::CallTransfer::kOrdinary;

  bool Matches(const Point& point, std::size_t position) const {
    if (&point != owner || position != site.position || targets.entries.empty() ||
        targets.evidence != ir::TargetEvidence::kCandidates) return false;
    const auto view = ProjectCall(point, position);
    const bool tail = transfer == ir::CallTransfer::kTail;
    if (!view || tail != (link == 0) ||
        !view->MatchesTransfer(site.origin, ir::TargetSource::kIndirect, tail) ||
        view->inputs.TargetRegister() != reg) return false;
    const auto& op = view->inputs.operation;
    return !op.AuthenticatesTarget() && !op.symbolic_pc && !op.relocated_call && op.value == link;
  }
};

// One emission over a borrowed summary in physical order. A control layout
// may permute sites, but must never duplicate or drop a static request.
// Repeated dynamic visits (loops) still have a single physical site.
template<class Site>
class PhysicalCallCursor {
  static std::size_t Offset(const Site& site) {
    if constexpr (std::is_same_v<Site, GuardedCall>) return site.site.origin;
    else return site.offset;
  }
 public:
  explicit PhysicalCallCursor(std::span<const Site> sites) : sites_(sites) {}

  const Site* Consume(std::size_t offset) {
    if (next_ == sites_.size() || offset < Offset(sites_[next_])) return nullptr;
    auto index = next_;
    if (offset != Offset(sites_[next_])) {
      if (seen_.empty()) {
        // The prefix is retired. Validate the remaining search domain
        // only when layout order first diverges from physical order.
        const auto rest = sites_.subspan(next_);
        for (std::size_t i = 1; i < rest.size(); ++i)
          if (Offset(rest[i - 1]) >= Offset(rest[i])) return nullptr;
        seen_.resize(sites_.size());
      }
      const auto suffix = sites_.subspan(next_ + 1);
      const auto found = std::ranges::lower_bound(suffix, offset, {}, Offset);
      if (found == suffix.end() || Offset(*found) != offset) return nullptr;
      index = next_ + 1 + static_cast<std::size_t>(found - suffix.begin());
      if (seen_[index]) return nullptr;
      seen_[index] = true;
    } else {
      if (index + 1 < sites_.size() && Offset(sites_[index + 1]) <= offset) return nullptr;
      ++next_;
      if (!seen_.empty())
        while (next_ < sites_.size() && seen_[next_]) ++next_;
    }
    return &sites_[index];
  }
  bool Complete() const { return next_ == sites_.size(); }
  std::size_t PendingOffset() const { return Offset(sites_[next_]); }

 private:
  std::span<const Site> sites_;
  std::size_t next_ = 0;
  std::vector<bool> seen_;
};

using CallSiteCursor = PhysicalCallCursor<artifact::ReadingCall>;
using DispatchCursor = PhysicalCallCursor<GuardedCall>;

// Short-lived lowering in linked coordinates. A
// resolved indirect target still reads the register at every occurrence.
struct OpenTransfer {
  std::uint64_t pc;
  std::variant<unsigned, artifact::VirtualAddress> target;
  std::optional<std::uint64_t> resume;
};
std::optional<OpenTransfer> BindOpenTransfer(std::span<const Point> graph, std::size_t site,
                                             const artifact::ReadingCall& call,
                                             std::uint64_t base, const RegisterRoles& roles,
                                             bool image_relative = false);
}  // namespace abcd::native

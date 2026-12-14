// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_value_rules.h"
#include "abcd/analysis/environment_frames.h"

#include "abcd/analysis/environment_renewal.h"

namespace abcd::analysis::detail {
FlowEdgeKind PhaseEdgeKind(ExceptionArcKind kind) {
  switch (kind) {
    case ExceptionArcKind::kNormal: case ExceptionArcKind::kFallthrough:
      return FlowEdgeKind::kFallthrough;
    case ExceptionArcKind::kTaken: return FlowEdgeKind::kTaken;
    case ExceptionArcKind::kException: return FlowEdgeKind::kException;
  }
  throw ValueImportFailure{PhaseError::kInputMismatch, {}};
}
const EnvironmentRenewal* ResetProjection(const PhasedValueInput& input) {
  if (!input.environments.renewal) return nullptr;
  const auto& proof = input.environments.renewal->proof;
  if (proof.reset_values.empty()) return nullptr;
  RequirePhase(proof.reset_values.size() == input.ssa.Values().size(), PhaseError::kInputMismatch);
  // Renewal proves the reset values are used only by the closed transport.
  // Treat each certified family uniformly, including its joined SSA values.
  return &proof;
}
OperandView PhaseOperands(const SemanticInstruction& instruction) {
  auto built = OperandView::Build(instruction);
  if (auto* view = std::get_if<OperandView>(&built)) {
    return std::move(*view);
  }
  auto error = PhaseError::kOperandMismatch;
  switch (std::get<OperandViewError>(built)) {
    case OperandViewError::kUnsupported: error = PhaseError::kUnsupportedOperation; break;
    case OperandViewError::kMismatch: break;
    case OperandViewError::kResourceLimit: error = PhaseError::kResourceLimit; break;
    case OperandViewError::kWorkLimit: error = PhaseError::kWorkLimit; break;
  }
  throw ValueImportFailure{error, instruction.pc};
}
std::vector<PhaseReachability> CheckPhaseInput(const PhaseImportInput& input) {
  const auto& frame = input.frame;
  RequirePhase(frame.locals <= frame.registers, PhaseError::kInputMismatch);
  const auto built = abc::BuildFrameLayout(frame.locals, frame.registers - frame.locals,
      {frame.this_value.has_value(), frame.new_target.has_value(), frame.extra_arguments,
       frame.function.has_value()});
  const auto* layout = std::get_if<abc::FrameLayout>(&built);
  RequirePhase(layout && *layout == frame && (!input.flow.frame || *input.flow.frame == frame),
      PhaseError::kInputMismatch);
  if (input.FrameLocals() == FrameLocalInitialization::kUndefined)
    RequirePhase(input.flow.frame == frame, PhaseError::kInputMismatch);
  RequirePhase(input.values.Facts().size() == input.ssa.Values().size(), PhaseError::kInputMismatch);
  if (const auto* bound = input.bound) {
    RequirePhase(!bound->proof.guarded || (bound->proof.guarded->flow.get()==&input.flow &&
        bound->proof.guarded->ssa.get()==&input.ssa), PhaseError::kInputMismatch);
    const auto checked = VerifyExceptionInputs(input.flow, input.ssa, bound->environments,
        input.values,
        bound->proof.arguments ? &*bound->proof.arguments : nullptr,
        ExceptionInputDomain::kHoleTransport, bound->proof.initialized_modules);
    if (const auto* failure = std::get_if<ExceptionInputFailure>(&checked)) {
      // A fresh guarded-payload verifier can exhaust its own arena. Preserve
      // that typed limit through import; it is not a mismatched certificate.
      if(failure->throw_domain==ExceptionThrowDomainError::kResourceLimit)
        throw ValueImportFailure{PhaseError::kResourceLimit,failure->pc};
      if(failure->throw_domain==ExceptionThrowDomainError::kWorkLimit)
        throw ValueImportFailure{PhaseError::kWorkLimit,failure->pc};
      throw ValueImportFailure{failure->kind == ExceptionInputError::kResourceLimit
          ? PhaseError::kWorkLimit : PhaseError::kInputMismatch, failure->pc};
    }
    const auto& proof = std::get<ExceptionInputProof>(checked);
    RequirePhase(proof.guarded == bound->proof.guarded && proof.arguments == bound->proof.arguments && proof.reads == bound->proof.reads, PhaseError::kInputMismatch);
    if (bound->environments.renewal) {
      const auto& owner = *bound->environments.renewal;
      RequirePhase(
          owner.flow.get() == &input.flow && owner.ssa.get() == &input.ssa,
          PhaseError::kInputMismatch);
      const auto checked = VerifyRenewedEnvironmentFlow(owner, bound->environments);
      RequirePhase(std::holds_alternative<std::uint64_t>(checked),
                   PhaseError::kInputMismatch);
    }
    RequirePhase(bound->environments.before.size() == input.flow.nodes.size(), PhaseError::kInputMismatch);
  } else RequirePhase(input.frames != nullptr, PhaseError::kInputMismatch);
  const auto& nodes = input.flow.nodes;
  RequirePhase(!nodes.empty(), PhaseError::kInputMismatch);
  std::vector<PhaseReachability> reachable;
  std::vector<ExceptionNodeId> queue;
  ReservePhaseEntries(reachable, nodes.size()); ReservePhaseEntries(queue, nodes.size());
  reachable.resize(nodes.size(), PhaseReachability::kUnreachable);
  reachable[0] = PhaseReachability::kReachable; queue.push_back({0});
  for (std::size_t cursor = 0; cursor < queue.size(); ++cursor) {
    const auto& node = nodes[queue[cursor].value];
    RequirePhase(node.successor_count <= node.successors.size(), PhaseError::kInvalidGraph);
    for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
      RequirePhase(edge.target.value < nodes.size(), PhaseError::kInvalidGraph);
      if (reachable[edge.target.value] == PhaseReachability::kReachable) continue;
      reachable[edge.target.value] = PhaseReachability::kReachable; queue.push_back(edge.target);
    }
  }
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const auto& node = nodes[i];
    RequirePhase(node.instruction.value < input.flow.instructions.size() &&
        node.successor_count <= node.successors.size(), PhaseError::kInputMismatch);
    const auto& instruction = input.flow.instructions[node.instruction.value];
    const bool environment = input.bound ? input.bound->environments.Reachable(i) :
        input.frames->Before({static_cast<std::uint32_t>(i)}).has_value();
    RequirePhase(environment ==
        (reachable[i] == PhaseReachability::kReachable), PhaseError::kInputMismatch, instruction.pc);
  }
  return reachable;
}
ValueOperand PhaseLiteral(const ScalarValue& value) {
  return std::visit([](const auto& literal) -> ValueOperand {
    using T = std::decay_t<decltype(literal)>;
    if constexpr (std::is_same_v<T, SpecialValue> || std::is_same_v<T, IntegerLiteral> ||
                  std::is_same_v<T, Float64Bits>) return literal;
    else throw ValueImportFailure{PhaseError::kOperandMismatch, {}};
  }, value);
}
}  // namespace abcd::analysis::detail

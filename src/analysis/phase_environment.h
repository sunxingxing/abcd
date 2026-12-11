// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHASE_ENVIRONMENT_H_
#define ABCD_ANALYSIS_PHASE_ENVIRONMENT_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis::detail {
enum class FrameTransition { kRetain, kPush, kPop };
enum class EnvironmentPopCheck : std::uint8_t { kRequireFrame, kIgnoreUnobservedFrame };

// Lexical data flow uses original successor ordinals. A representative
// exception binding view can mask an arrival without copying or renumbering
// the phased graph. The normal-block route borrows its existing layout.
class EnvironmentGraph {
 public:
  explicit EnvironmentGraph(const NormalFlow& flow) : normal_(&flow) {}
  explicit EnvironmentGraph(const ExceptionFlow& flow, std::span<const std::uint8_t> masked)
      : phased_(&flow), masked_(masked) {}

  std::size_t Size() const { return normal_ ? normal_->blocks.size() : phased_->nodes.size(); }
  abc::CodeOffset Begin(std::size_t id) const {
    if (normal_) return normal_->blocks[id].begin;
    const auto instruction = phased_->nodes[id].instruction.value;
    return instruction < phased_->instructions.size() ? phased_->instructions[instruction].pc :
        abc::CodeOffset{};
  }
  std::size_t First(std::size_t id) const { return normal_ ? normal_->blocks[id].first_instruction : id; }
  std::size_t InstructionCount(std::size_t id) const {
    return normal_ ? normal_->blocks[id].instruction_count : 1;
  }
  std::size_t EdgeCount(std::size_t id) const {
    return normal_ ? normal_->blocks[id].successor_count : phased_->nodes[id].successor_count;
  }
  bool ValidBlock(std::size_t id) const {
    return normal_ ? EdgeCount(id) <= normal_->blocks[id].successors.size() :
        phased_->nodes[id].instruction.value < phased_->instructions.size() &&
        EdgeCount(id) <= phased_->nodes[id].successors.size();
  }
  std::optional<FlowEdge> Edge(std::size_t id, std::size_t edge) const {
    if (normal_) return normal_->blocks[id].successors[edge];
    if (!masked_.empty() && (masked_[id] & (std::uint8_t{1} << edge))) return {};
    const auto& arc = phased_->nodes[id].successors[edge];
    return FlowEdge{BlockId{arc.target.value}, arc.kind == ExceptionArcKind::kFallthrough ?
        FlowEdgeKind::kFallthrough : FlowEdgeKind::kTaken};
  }
 private:
  const NormalFlow* normal_ = nullptr;
  const ExceptionFlow* phased_ = nullptr;
  std::span<const std::uint8_t> masked_;
};

inline bool ObservesEnvironment(const SemanticInstruction& instruction) {
  const auto& operation = instruction.operation;
  if (std::holds_alternative<PopEnvironment>(operation)) return false;
  const auto effects = instruction.effects.normal | instruction.effects.before_throw;
  return ObservesCurrentEnvironment(effects) ||
         std::holds_alternative<BufferedObjectCreation>(operation) ||
         std::holds_alternative<BufferedArrayCreation>(operation);
}

[[nodiscard]] std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeEnvironmentGraph(std::span<const EnvironmentSite>, EnvironmentGraph,
                        EnvironmentBudget, const EnvironmentDemand*, EnvironmentPopCheck);

// The pinned interpreter installs an allocation only on success. Handler
// dispatch and owner-normalized await/yield retain the frame at their port.
inline std::optional<FrameTransition> EnvironmentTransition(
    const SemanticInstruction& instruction, ExceptionPhase phase) {
  const auto& effects = instruction.effects;
  const auto has = [](LanguageEffect effects, LanguageEffect flag) {
    return (static_cast<std::uint16_t>(effects) & static_cast<std::uint16_t>(flag)) != 0;
  };
  const auto& operation = instruction.operation;
  const bool push = std::holds_alternative<PushEnvironment>(operation);
  const bool pop = std::holds_alternative<PopEnvironment>(operation);
  const bool suspension = std::holds_alternative<AwaitValue>(operation) ||
      std::holds_alternative<YieldValue>(operation);
  if (has(effects.before_throw, LanguageEffect::kEnvironmentWrite) ||
      has(effects.normal, LanguageEffect::kEnvironmentWrite) != (push || pop) ||
      (!suspension && has(effects.normal | effects.before_throw, LanguageEffect::kSuspension)))
    return {};
  switch (phase) {
    case ExceptionPhase::kBefore:
    case ExceptionPhase::kCatch:
      return FrameTransition::kRetain;
    case ExceptionPhase::kCommit:
      if (push) return FrameTransition::kPush;
      if (pop) return FrameTransition::kPop;
      return FrameTransition::kRetain;
  }
  return {};
}
}  // namespace abcd::analysis::detail
#endif

#ifndef ABCD_ANALYSIS_PHASE_ENVIRONMENT_H_
#define ABCD_ANALYSIS_PHASE_ENVIRONMENT_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis::detail {
enum class FrameTransition { kRetain, kPush, kPop };
enum class EnvironmentPopCheck : std::uint8_t { kRequireFrame, kIgnoreUnobservedFrame };

inline bool ObservesEnvironment(const SemanticInstruction& instruction) {
  const auto& operation = instruction.operation;
  if (std::holds_alternative<PopEnvironment>(operation)) return false;
  const auto effects = instruction.effects.normal | instruction.effects.before_throw;
  return ObservesCurrentEnvironment(effects) ||
         std::holds_alternative<BufferedObjectCreation>(operation) ||
         std::holds_alternative<BufferedArrayCreation>(operation);
}

// Capture summaries may forget an unobserved current pointer across a pop.
// Source-binding callers use AnalyzeEnvironmentSites and require its frame.
[[nodiscard]] std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeCaptureEnvironmentSites(std::span<const EnvironmentSite>, const NormalFlow&,
                               EnvironmentBudget, const EnvironmentDemand&);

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

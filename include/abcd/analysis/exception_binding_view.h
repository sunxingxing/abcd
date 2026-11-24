#ifndef ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_
#define ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_

#include "abcd/analysis/environment_layout_projection.h"

namespace abcd::source { class PhasedBody; }

namespace abcd::analysis {
struct EnvironmentCaptureRoutes {
  EnvironmentCaptureAncestry ancestry;
  std::uint64_t work;
};
// Check direct lexical declarations against all physical phase arrivals,
// including those omitted by a provisional binding view. Preserve creator
// ancestry when a use can no longer be proved to stay local or to select its
// fixed entry-relative depth. The result covers neither slot values nor
// transitive demands from further creations.
[[nodiscard]] std::variant<EnvironmentCaptureRoutes, EnvironmentFrameError>
AnalyzeEnvironmentCaptureRoutes(const ExceptionFlow&, std::span<const BoundLexicalSite>,
    SemanticBudget = {});

// Source binding candidates use representative arrivals to identify lexical
// declarations. The physical graph still governs all effects and slot values.
// Keep this view separate from EnvironmentFlow until native scope lowering
// has been checked against the physical frame selectors on every arrival.
class ExceptionBindingView {
 public:
  // Arrivals are exact exceptional arcs, sorted by source and ordinal. The
  // caller derives them from completion evidence on the same frozen flow.
  // All physically reachable phases must still have a binding state.
  [[nodiscard]] static std::variant<ExceptionBindingView, EnvironmentFlowFailure>
  Build(const ExceptionFlow&, const EnvironmentFrames&,
        std::span<const EnvironmentFrameEdge> alternative_arrivals, EnvironmentBudget = {});

  [[nodiscard]] const EnvironmentIndex& Environments() const { return bindings_.environments; }
  [[nodiscard]] std::span<const std::optional<EnvironmentRef>> Before() const { return bindings_.before; }
  [[nodiscard]] std::span<const BoundLexicalSite> Bindings() const { return bindings_.bindings; }
  [[nodiscard]] std::span<const EnvironmentAllocation> Allocations() const { return bindings_.allocations; }
  [[nodiscard]] EnvironmentCaptureAncestry CaptureAncestry() const { return ancestry_; }
  [[nodiscard]] std::size_t AllocatedBytes() const { return bindings_.allocated_bytes; }
  [[nodiscard]] std::uint64_t Work() const { return bindings_.instruction_visits; }

 private:
  friend class abcd::source::PhasedBody;
  ExceptionBindingView(EnvironmentFlow bindings, EnvironmentCaptureAncestry ancestry)
      : bindings_(std::move(bindings)), ancestry_(ancestry) {}
  EnvironmentFlow bindings_;
  EnvironmentCaptureAncestry ancestry_;
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_

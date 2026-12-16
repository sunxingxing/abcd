// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PROJECTION_ANALYSES_H_
#define ABCD_SOURCE_PROJECTION_ANALYSES_H_

#include "analysis_manager.h"
#include "binding_paths.h"
#include "recovery_projection.h"

namespace abcd::source {
namespace detail {
// Value-state paths depend on a reachability mask and pre-refinement effects.
// They deliberately have no slot in this post-refinement family.
struct FullBindingPaths {
  using Requires = Analyses<>;
  using Result = BindingPaths;
  static Result Build(const RecoveryProjection&);
};
struct AllReads {
  using Requires = Analyses<FullBindingPaths>;
  using Result = FlowLiveness;
  static Result Build(const RecoveryProjection&, const Request<FullBindingPaths>&);
};
struct ObservableDemand {
  using Requires = Analyses<FullBindingPaths>;
  using Result = FlowDemand;
  static Result Build(const RecoveryProjection&, const Request<FullBindingPaths>&);
};
}  // namespace detail

// Bound to the final projection in its stable storage. The caller ends all
// borrows before retiring this scope or changing any of its inputs.
class ProjectionAnalyses final : private detail::AnalysisManager<RecoveryProjection,
    detail::FullBindingPaths, detail::AllReads, detail::ObservableDemand> {
 public:
  explicit ProjectionAnalyses(const RecoveryProjection& p) : AnalysisManager(p) {}
  ProjectionAnalyses(RecoveryProjection&&) = delete;
  ProjectionAnalyses(const RecoveryProjection&&) = delete;

  const FlowLiveness& Liveness() & {
    const auto& result = Get<detail::AllReads>();
    if (Ready<detail::ObservableDemand>()) Release<detail::FullBindingPaths>();
    return result;
  }
  const FlowDemand& Demand() & {
    const auto& result = Get<detail::ObservableDemand>();
    if (Ready<detail::AllReads>()) Release<detail::FullBindingPaths>();
    return result;
  }
  bool HasLiveness() const { return Ready<detail::AllReads>(); }
  bool HasPaths() const { return Ready<detail::FullBindingPaths>(); }
};
}  // namespace abcd::source
#endif

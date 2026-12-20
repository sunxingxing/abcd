// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PROJECTION_ANALYSES_H_
#define ABCD_SOURCE_PROJECTION_ANALYSES_H_

#include <functional>
#include <memory_resource>
#include <type_traits>
#include <utility>
#include "analysis_manager.h"
#include "binding_paths.h"
#include "flow_copies.h"
#include "live_binding_boundaries.h"
#include "flow_statements.h"
#include "recovery_projection.h"
#include "recovery_schedule.h"

namespace abcd::source {
struct FlowKindStorage;
namespace detail {
// All views expire before any semantic edit. No builder receives the planner.
struct ProjectionInputs {
  // Accept only lvalue owners. The descriptor itself can be copied safely.
  template<class Rows>
    requires (std::is_same_v<std::remove_const_t<Rows>, std::vector<FlowValueEquation>> ||
              std::is_same_v<std::remove_const_t<Rows>, std::pmr::vector<FlowValueEquation>>)
  ProjectionInputs(RecoveryProjection& projected,
                   std::reference_wrapper<const BindingInitializers> bindings,
                   std::reference_wrapper<const FunctionTree> function,
                   Rows& base,
                   PrimitiveId undefined_id, RecoveryCost& counters,
                   FlowReadLayout reads = FlowReadLayout::kPhysical, BindingPathIndex* spare = nullptr,
                   FlowKindStorage* buffers = nullptr)
      : plan(bindings.get()), tree(function.get()),
        equations(base), undefined(undefined_id), cost(counters), read_layout(reads),
        path_spare(spare), storage(buffers), owner_(projected) {}

  const RecoveryProjection& Projection() const { return owner_; }
  const BindingInitializers& plan;
  const FunctionTree& tree;
  std::span<const FlowValueEquation> equations;
  PrimitiveId undefined;
  RecoveryCost& cost;
  const FlowReadLayout read_layout;
  // Owned by the enclosing method scratch, which outlives every slot.
  BindingPathIndex* const path_spare;
  FlowKindStorage* const storage;
  std::optional<BindingPaths> TakeLivenessPaths() const { return owner_.TakeLivenessPaths(); }
  std::vector<std::uint8_t> TakeReachability() const { return owner_.TakeReachability(); }

 private:
  RecoveryProjection& owner_;
};

struct FullBindingPaths {
  using Requires = Analyses<>;
  // Both demand and liveness publish owning results. Return empty capacity
  // when the last consumer releases the slot, including on early exit.
  struct Result {
    Result(BindingPaths&& index, BindingPathIndex* buffer)
        : paths(std::move(index)), spare(buffer) {}
    Result(Result&& other) noexcept
        : paths(std::move(other.paths)), spare(std::exchange(other.spare, nullptr)) {}
    ~Result() {
      if (spare) std::move(paths).ReleaseReachable().Retire(*spare);
    }
    BindingPaths paths;
   private:
    BindingPathIndex* spare;
  };
  static Result Build(const ProjectionInputs&);
};
// Only the slot can return its buffers. Public views expose the ordinary
// fact type, so a caller copying a result never copies the return address.
template<class Facts>
struct LiveResult final : Facts {
  LiveResult(Facts&& facts, FlowKindStorage* storage)
      : Facts(std::move(facts)), spare(storage) {}
  LiveResult(LiveResult&& other) noexcept
      : Facts(std::move(other)), spare(std::exchange(other.spare, nullptr)) {}
  ~LiveResult();
 private:
  FlowKindStorage* spare;
};

template<> LiveResult<FlowLiveness>::~LiveResult();
template<> LiveResult<FlowDemand>::~LiveResult();

struct AllReads {
  using Requires = Analyses<FullBindingPaths>;
  using Result = LiveResult<FlowLiveness>;
  static Result Build(const ProjectionInputs&, const Request<FullBindingPaths>&);
};
struct ObservableDemand {
  using Requires = Analyses<FullBindingPaths>;
  using Result = LiveResult<FlowDemand>;
  static Result Build(const ProjectionInputs&, const Request<FullBindingPaths>&);
};
struct PrivateReads {
  using Requires = Analyses<>;
  using Result = bool;
  static Result Build(const ProjectionInputs&);
};
struct StatementCycles {
  using Requires = Analyses<>;
  using Result = FlowCycles;
  static Result Build(const ProjectionInputs&);
};
struct StatementFacts {
  using Requires = Analyses<StatementCycles, ObservableDemand>;
  using Result = FlowStatements;
  static Result Build(const ProjectionInputs&, const Request<StatementCycles>&, const Request<ObservableDemand>&);
};
struct BindingEquations {
  using Requires = Analyses<>;
  using Result = std::vector<FlowValueEquation>;
  static Result Build(const ProjectionInputs&);
};
struct ReadBoundaries {
  using Requires = Analyses<AllReads>;
  using Result = LiveBindingBoundaries;
  static Result Build(const ProjectionInputs&, const Request<AllReads>&);
};
struct ReadCoverage {
  using Requires = Analyses<ReadBoundaries>;
  using Result = FlowReadCoverage;
  static Result Build(const ProjectionInputs&, const Request<ReadBoundaries>&);
};
struct ConstantFacts {
  using Requires = Analyses<BindingEquations, ReadBoundaries>;
  using Result = FlowConstants;
  static Result Build(const ProjectionInputs&, const Request<BindingEquations>&, const Request<ReadBoundaries>&);
};
struct CopyFacts {
  using Requires = Analyses<BindingEquations, AllReads>;
  using Result = FlowCopies;
  static Result Build(const ProjectionInputs&, const Request<BindingEquations>&, const Request<AllReads>&);
};

using ProjectionSlots = AnalysisManager<ProjectionInputs, FullBindingPaths,
    AllReads, ObservableDemand, PrivateReads, StatementCycles, StatementFacts,
    BindingEquations, ReadBoundaries, ReadCoverage, ConstantFacts, CopyFacts>;
}  // namespace detail

// The descriptor is constructed before the slots and outlives them. The
// projection itself stays in the revision owner, even when trials drop facts.
class ProjectionAnalyses final : private detail::ProjectionInputs, private detail::ProjectionSlots {
 public:
  explicit ProjectionAnalyses(const detail::ProjectionInputs& inputs)
      : ProjectionInputs(inputs), detail::ProjectionSlots(static_cast<const ProjectionInputs&>(*this)) {}
  const FlowLiveness& Liveness() & { return Query<detail::AllReads>(); }
  const FlowDemand& Demand() & { return Query<detail::ObservableDemand>(); }
  const FlowStatements& Statements() & { return Query<detail::StatementFacts>(); }
  const FlowReadCoverage& Coverage() & { return Query<detail::ReadCoverage>(); }
  const FlowConstants& Constants() & { return Query<detail::ConstantFacts>(); }
  const FlowCopies& Copies() & { return Query<detail::CopyFacts>(); }
  bool HasPrivateReads() & { return Query<detail::PrivateReads>(); }
  bool HasLiveness() const { return Ready<detail::AllReads>(); }
  bool HasPaths() const { return Ready<detail::FullBindingPaths>(); }
  void Retain(RecoveryFactSet keep) &;

 private:
  template<class T>
  const typename T::Result& Query() {
    const auto& result = Get<T>();
    // Dependencies may have been built indirectly by a statement or value query.
    if (HasPaths() && HasLiveness() && Ready<detail::ObservableDemand>())
      Release<detail::FullBindingPaths>();
    return result;
  }
};
}  // namespace abcd::source
#endif

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_BOUNDARY_H_
#define ABCD_SOURCE_CLOSE_BOUNDARY_H_
#include "close_completion.h"
#include "abcd/analysis/dominators.h"
#include "abcd/analysis/raw_event_graph.h"
namespace abcd::source {
struct CloseBodyIndex;
// Independently lifted dispatch and phase correspondence for one original
// method and replay mode. Close-specific entry and private-slot proofs use
// separate scratch and cannot change these shared facts.
class CloseBoundaryGraph {
 public:
  CloseBoundaryGraph(const abc::MethodBody&, abc::ProfileId, const analysis::ExceptionFlow&,
      std::uint64_t frame, analysis::CompletionReplay, const DerivedClose&, analysis::SemanticBudget);
  bool Matches(const abc::MethodBody&, abc::ProfileId, const analysis::ExceptionFlow&,
      std::uint64_t frame, analysis::CompletionReplay) const;
  std::span<const analysis::RawEventNode> Nodes() const { return raw_.Nodes(); }
  std::span<const std::uint32_t> FlowToRaw() const { return flow_raw_; }
  std::span<const std::optional<analysis::ExceptionNodeId>> RawToFlow() const { return raw_flow_; }
  const std::pmr::vector<bool>& Reachable() const { return reachable_; }
  std::size_t Bytes() const { return admitted_bytes_ - arena_.Available(); }
  std::size_t Peak() const { return arena_.Peak(); }
  std::uint64_t Work() const { return arena_.Work(); }

 private:
  const abc::MethodBody& body_;
  abc::ProfileId profile_;
  const analysis::ExceptionFlow& flow_;
  std::uint64_t frame_;
  analysis::CompletionReplay replay_;
  std::size_t admitted_bytes_;
  analysis::RawEventArena arena_;
  analysis::RawEventGraph raw_;
  std::pmr::vector<std::uint32_t> flow_raw_;
  std::pmr::vector<std::optional<analysis::ExceptionNodeId>> raw_flow_;
  std::pmr::vector<bool> reachable_;
};
// Standalone only. Boundary evidence does not certify the loop/body projection,
// progress, or nested completion transfer, and grants no topology ownership.
[[nodiscard]] std::variant<CloseBoundaryProof, CloseCompletionFailure> ProveCloseBoundary(
    const abc::MethodBody&, abc::ProfileId, const analysis::ExceptionFlow&, std::uint64_t frame,
    const ExceptionPlan&, const IteratorProtocolScan&, const DerivedClose&,
    const CloseCompletionRegion&, analysis::SemanticBudget, bool reverse,
    const CloseBodyIndex* index = nullptr, const CloseBoundaryGraph* = nullptr);
}
#endif

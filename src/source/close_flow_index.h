// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_FLOW_INDEX_H_
#define ABCD_SOURCE_CLOSE_FLOW_INDEX_H_

#include "close_entries.h"
#include "../analysis/value_phi.h"
#include "abcd/analysis/dominators.h"
#include <memory_resource>

namespace abcd::source {
// Canonical SSA identities alone do not establish that two copies came
// from the same dynamic evaluation. Cache cycle membership per proof.
class CloseReturnRoots {
 public:
  explicit CloseReturnRoots(const analysis::ExceptionFlow& flow) : flow_(flow) {}
  [[nodiscard]] bool Stable(const analysis::RegisterValue& root);

 private:
  const analysis::ExceptionFlow& flow_;
  std::optional<std::vector<std::uint8_t>> cyclic_;
};

// A single synchronous handoff from entry discovery to completion. Each
// direction builds its own index. Never retain it in a published summary.
struct CloseFlowIndex {
  analysis::ValueIdentities identities;
  analysis::DominatorTree dominance;
  std::pmr::vector<std::optional<analysis::ExceptionNodeId>> before, commit;
  std::pmr::vector<std::uint32_t> offsets;
  std::pmr::vector<analysis::CompletionEdge> incoming;
};

[[nodiscard]] std::variant<CloseEntries, CloseEntryFailure> DiscoverNativeCloseEntries(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, const CloseEntries* forward, std::optional<CloseFlowIndex>&);
}  // namespace abcd::source
#endif

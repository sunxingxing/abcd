// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ENVIRONMENT_FLOW_H_
#define ABCD_ANALYSIS_ENVIRONMENT_FLOW_H_

#include "abcd/analysis/environment_index.h"
#include "abcd/analysis/normal_flow.h"

namespace abcd::analysis {
struct EnvironmentRenewalEvidence;
using EnvironmentOperation = std::variant<std::monostate, PushEnvironment,
                                          PopEnvironment, LexicalLoad, LexicalStore>;
struct EnvironmentSite {
  abc::CodeOffset pc;
  EnvironmentOperation operation;
  // Implicit environment users, including creation and suspension.
  bool observes_environment = false;
};
enum class EntryFrameCoverage : std::uint8_t { kKnownPrefix, kModuleChain };
// The creator proves the ordinary lexical prefix at invocation entry.
// kModuleChain identifies the complete prefix above the module loader's
// non-lexical environment, and gives no premise about any slot value.
struct EntryFrameCount {
  std::uint32_t value = 0;
  EntryFrameCoverage coverage = EntryFrameCoverage::kKnownPrefix;
  [[nodiscard]] std::uint64_t Available(CaptureChain chain) const {
    const auto remaining = value > chain.outer.value ? value - chain.outer.value : 0;
    return std::uint64_t{chain.locals} + remaining;
  }
};
// A finite entry bounds remaining pops along continuations that cannot observe
// the frame. Each arrival must supply that many local or proved entry frames.
struct EnvironmentDemand {
  std::vector<std::optional<std::uint32_t>> local_pops;
  // Draft declaration inference uses a representative catch arrival. A bit
  // identifies the original successor ordinal, never a removed runtime edge.
  std::vector<std::uint8_t> alternative_arrivals;
  EntryFrameCount entry_frames;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return sizeof(EnvironmentDemand) + local_pops.capacity() * sizeof(local_pops[0]) +
        alternative_arrivals.capacity();
  }
};
struct BoundLexicalSite {
  std::uint32_t instruction = 0;
  LexicalBinding binding;
};
struct EnvironmentAllocation {
  std::uint32_t instruction = 0;
  EnvironmentId environment;
};
struct EnvironmentFlow {
  EnvironmentIndex environments;
  // Indexed by site. Reachable sites with unobserved environment identity are
  // recorded separately, so none of the scalar/exception CFG is discarded.
  std::vector<std::optional<EnvironmentRef>> before;
  std::vector<BoundLexicalSite> bindings;
  // Discovery order: parents precede children, not necessarily bytecode order.
  std::vector<EnvironmentAllocation> allocations;
  std::size_t allocated_bytes = 0;
  std::uint64_t instruction_visits = 0;
  // A certified source-binding view only: physical definitions remain distinct
  // in environments, while renewal->proof.current retains dynamic selection.
  // Consumers must VerifyRenewedEnvironmentFlow before using this projection.
  std::shared_ptr<const EnvironmentRenewalEvidence> renewal;
  // Demand uses original phase coordinates even in a working operation view.
  // Only unobserved uses the same coordinates as before.
  std::shared_ptr<const EnvironmentDemand> demand;
  std::vector<std::uint8_t> unobserved;
  [[nodiscard]] bool Reachable(std::size_t site) const {
    return before[site].has_value() ||
           (site < unobserved.size() && unobserved[site]);
  }
};
enum class EnvironmentFlowError {
  kExceptionRegions,
  kInvalidGraph,
  kResumeEdge,
  kMalformedLexical,
  kAmbiguousJoin,
  kBinding,
  kResourceLimit,
  kUnsupportedEffect
};
struct EnvironmentFlowFailure {
  EnvironmentFlowError kind;
  abc::CodeOffset offset;
  std::optional<LexicalError> lexical_error = {};
  std::optional<EnvironmentError> environment_error = {};
};

// Validated body and its unchanged BuildNormalFlow graph, under pinned ordinary
// lexical-frame semantics. Computes environment topology only: other operations
// are NOT certified for source emission. Does not read/write acc or slot
// values, prove initialization, validate capture bounds, or resolve target
// function attributes. before[creation] is the current environment, not proof
// that a sendable/class/deprecated creation captures it. Stable-environment
// loops are supported; each allocation site still denotes fresh dynamic
// instances. Resumes/handlers and unequal incoming environment sites require
// later analyses and are explicit errors. O(I+B+E+(P+L)log D) time, bounded
// result plus scratch; graph/body are caller storage. At most four instruction
// visits per input instruction. IDs and capture depths are relative to this
// result's context; no cross-method mixing.
[[nodiscard]] std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeEnvironments(const abc::MethodBody& body, const NormalFlow& graph,
                    std::uint64_t frame_size, EnvironmentBudget budget = {});

// Same agreement lattice and ancestry index, over owner-proven effect sites.
// Graph instruction ranges index sites; edges describe topology only. The
// owner must preserve exceptional effect timing and reject unsupported frame
// changes. With a demand proof, one phase site occupies each block and every
// omitted identity must satisfy the pop bound on the unchanged site/edge path.
// No synthetic bytecode is required. Results are indexed by sites.
[[nodiscard]] std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeEnvironmentSites(std::span<const EnvironmentSite> sites,
                        const NormalFlow& graph, EnvironmentBudget budget = {},
                        const EnvironmentDemand* demand = nullptr);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_ENVIRONMENT_FLOW_H_

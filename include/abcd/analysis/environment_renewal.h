// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ENVIRONMENT_RENEWAL_H_
#define ABCD_ANALYSIS_ENVIRONMENT_RENEWAL_H_

#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/exception_ssa.h"

namespace abcd::source { class PhasedBody; }

namespace abcd::analysis {
class EnvironmentFrames;
enum class EnvironmentRenewalError : std::uint8_t {
  kInput,
  kTopology,
  kParent,
  kSlotMap,
  kCopyValue,
  kInterference,
  kActivation,
  kInitialization,
  kCapture,
  kException,
  kCoverage,
  kSourceScope,
  kResourceLimit,
  kWorkLimit
};
struct EnvironmentFrameJoin {
  ExceptionNodeId phase;
  std::shared_ptr<const EnvironmentFrames> frames;
  std::size_t allocated_bytes;
  std::uint64_t work;
};
struct EnvironmentRenewalFailure {
  EnvironmentRenewalError kind;
  abc::CodeOffset pc{};
  // Unequal-depth inputs still have an exact phased frame graph. This owns
  // symbolic frame state only and supplies no source binding projection.
  std::optional<EnvironmentFrameJoin> frame_join = {};
};
// The source owner supplies its existing resource-completion premise. Raw
// callers default to observable; no ordinary exceptional edge is excluded.
enum class EnvironmentRenewalResources : std::uint8_t {
  kObservable,
  kExcluded
};
struct EnvironmentTokenId {
  std::uint32_t value;
  auto operator<=>(const EnvironmentTokenId&) const = default;
};
enum class EnvironmentTokenKind : std::uint8_t { kEntry, kAllocation, kPhi };
struct EnvironmentToken {
  EnvironmentTokenKind kind;
  std::uint32_t site;
  std::uint32_t depth;
  std::optional<EnvironmentTokenId> parent;
  auto operator<=>(const EnvironmentToken&) const = default;
};
struct EnvironmentTokenInput {
  EnvironmentTokenId phi, value;
  SsaEdge edge;
};
struct EnvironmentTransfer {
  std::uint32_t event;
  std::uint16_t old_slot, new_slot;
  ExceptionNodeId read, store;
  SsaValueId saved;
  EnvironmentTokenId old_token, new_token;
};
struct EnvironmentRenewalEvent {
  ExceptionNodeId pop, allocation;
  EnvironmentTokenId old_token, new_token;
  EnvironmentId old_environment, new_environment;
};
// Original exit from the post-allocation copy corridor, including exception
// dispatch and the edge into a first observation. Terminal phases and
// exceptions propagating to the caller have no successor ordinal.
// restored_slots counts distinct slots restored on every path to
// this edge since this event's allocation Commit. The full count is the new
// physical allocation's slot count.
struct EnvironmentRestoreFrontier {
  std::uint32_t event;
  ExceptionNodeId source;
  std::optional<std::uint8_t> successor;
  std::uint16_t restored_slots;
  auto operator<=>(const EnvironmentRestoreFrontier&) const = default;
};
struct EnvironmentReset {
  EnvironmentId family;
  std::uint16_t slot;
  ExceptionNodeId initializer;
};
// The verified transfers still carry this slot. Erasing them in favor of a
// fresh body declaration changes an original access or declaration activation.
// The original phase witness is diagnostic and never authorizes source syntax.
struct EnvironmentCarry {
  EnvironmentId family;
  std::uint16_t slot;
  ExceptionNodeId reset_witness;
  auto operator<=>(const EnvironmentCarry&) const = default;
};
struct EnvironmentExcludedResource {
  ExceptionNodeId source, target;
  auto operator<=>(const EnvironmentExcludedResource&) const = default;
};
enum class EnvironmentRenewalRole : std::uint8_t {
  kOrdinary,
  kAllocation,
  kDeparture,
  kTransferRead,
  kTransferStore,
  // A transport into a reset slot preserves the old raw payload, but does
  // not initialize a source binding. Its payload may still be Hole.
  kResetSnapshot,
  kResetRestore,
  kResetCopy
};
struct EnvironmentRenewal {
  std::vector<EnvironmentToken> tokens;
  // Original phi operands reachable backwards from current tokens. A retired
  // token read only by the replacement probe cannot join binding families.
  std::vector<EnvironmentTokenInput> inputs;
  std::vector<std::optional<EnvironmentTokenId>> current;
  // Physical definitions remain distinct, including replacement allocations.
  std::vector<EnvironmentDefinition> definitions;
  std::vector<EnvironmentAllocation> allocations;
  std::vector<EnvironmentId> families;
  std::vector<EnvironmentRenewalEvent> events;
  std::vector<EnvironmentTransfer> transfers;
  std::vector<EnvironmentRestoreFrontier> restore_frontiers;
  // Disjoint slot projections. All replacements retain the original transfer
  // witnesses above; a reset proves those copies are unobservable in source.
  std::vector<EnvironmentReset> resets;
  std::vector<EnvironmentCarry> carries;
  std::vector<std::optional<std::uint32_t>> initializers;
  std::vector<EnvironmentExcludedResource> excluded;
  // These original exception arcs are absent only in the declaration view.
  // Source publication still has to prove their lexical observations.
  std::vector<EnvironmentFrameEdge> alternative_arrivals;
  std::vector<EnvironmentRenewalRole> coverage;  // instruction-indexed
  // Scalar SSA definitions whose uses close over the certified reset stores.
  std::vector<std::uint8_t> reset_values;
  // The scalar phases still execute. No continuation can observe their
  // current frame, and every arrival can supply the remaining local pops.
  std::vector<std::uint8_t> unobserved;
  std::shared_ptr<const EnvironmentDemand> pop_demand;
  bool ResetTransport(InstructionId site) const {
    if (site.value >= coverage.size()) return false;
    const auto role = coverage[site.value];
    return role == EnvironmentRenewalRole::kResetSnapshot ||
        role == EnvironmentRenewalRole::kResetRestore || role == EnvironmentRenewalRole::kResetCopy;
  }
  EnvironmentRenewalResources resources;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Carry topology can prepare an exception-aware working graph. Source
// placement, guard fidelity, and native generation lifetime remain separate.
enum class EnvironmentCarryMode : std::uint8_t { kReject, kTopologyOnly };
// Borrowed facts from an immutable owner. This view cannot be supplied as an
// EnvironmentFlow to users of ordinary binding/initialization evidence.
struct EnvironmentTopologyView {
  explicit EnvironmentTopologyView(const EnvironmentFlow& flow)
      : environments(&flow.environments), before(flow.before),
        bindings(flow.bindings), allocations(flow.allocations), unobserved(flow.unobserved),
        allocated_bytes(flow.allocated_bytes), work(flow.instruction_visits) {}
  const EnvironmentIndex* environments;
  std::span<const std::optional<EnvironmentRef>> before;
  std::span<const BoundLexicalSite> bindings;
  std::span<const EnvironmentAllocation> allocations;
  std::span<const std::uint8_t> unobserved;
  std::size_t allocated_bytes;
  std::uint64_t work;
};
struct EnvironmentRenewalEvidence {
  EnvironmentRenewalEvidence() = default;
  EnvironmentRenewalEvidence(std::shared_ptr<const ExceptionFlow> source_flow,
                             std::shared_ptr<const ExceptionSsa> source_ssa,
                             EnvironmentRenewal source_proof)
      : flow(std::move(source_flow)), ssa(std::move(source_ssa)),
        proof(std::move(source_proof)) {}

  std::shared_ptr<const ExceptionFlow> flow;
  std::shared_ptr<const ExceptionSsa> ssa;
  EnvironmentRenewal proof;
  std::optional<EnvironmentTopologyView> CarriedTopology() const {
    return proof.carries.empty() ? std::nullopt : VerifiedTopology();
  }
  std::optional<EnvironmentTopologyView> VerifiedTopology() const {
    if (!topology_) return {};
    return EnvironmentTopologyView(*topology_);
  }

 private:
  // Only the phased owner may seal freshly frozen raw flow/SSA alongside the
  // exact replayed projection. Ordinary externally assembled evidence replays.
  friend class abcd::source::PhasedBody;
  static std::variant<EnvironmentRenewalEvidence, EnvironmentRenewalFailure>
  PrepareCarry(std::shared_ptr<const ExceptionFlow>, std::shared_ptr<const ExceptionSsa>,
               EnvironmentRenewal, SemanticBudget);
  static std::variant<EnvironmentRenewalEvidence, EnvironmentRenewalFailure>
  PrepareConditional(std::shared_ptr<const ExceptionFlow>, std::shared_ptr<const ExceptionSsa>,
                     EnvironmentRenewal, SemanticBudget);
  std::variant<EnvironmentFlow, EnvironmentRenewalFailure> CopyTopology(SemanticBudget) const;

  std::optional<EnvironmentFlow> topology_;
};
std::variant<std::uint64_t, EnvironmentRenewalFailure>
VerifyRenewedEnvironmentFlow(const EnvironmentRenewalEvidence&,
                             const EnvironmentFlow&, SemanticBudget = {});
// Replays evidence attached to a projected source graph. Carry-only bytecode
// evidence does not prove a source graph's binding activation.
std::variant<std::uint64_t, EnvironmentRenewalFailure>
VerifyEnvironmentRenewalEvidence(const EnvironmentRenewalEvidence&,
                                 SemanticBudget = {});
// Separate, legacy-refusal-only analysis. Environment SSA is built using the
// common sparse IDF/rename owner; phi inputs retain their actual phase edges.
// Classify each transferred slot after activation/closed-use proof. Verified
// carry evidence describes bytecode, with no implied native loop placement.
// O((N+E+U+K) log(N+K+1)), K = actual transfer/phi/capture incidences.
std::variant<EnvironmentRenewal, EnvironmentRenewalFailure>
ProveEnvironmentRenewal(
    const ExceptionFlow&, const ExceptionSsa&,
    EnvironmentRenewalResources = EnvironmentRenewalResources::kObservable,
    SemanticBudget = {}, std::shared_ptr<const EnvironmentDemand> pop_demand = {},
    std::span<const EnvironmentFrameEdge> alternative_arrivals = {});
std::variant<std::uint64_t, EnvironmentRenewalFailure> VerifyEnvironmentRenewal(
    const ExceptionFlow&, const ExceptionSsa&, const EnvironmentRenewal&,
    SemanticBudget = {});
// Environment-family correspondence. Individual physical generations remain
// in the token proof. The default source-facing admission accepts resets.
std::variant<EnvironmentFlow, EnvironmentRenewalFailure>
ProjectRenewedEnvironments(const ExceptionFlow&, const ExceptionSsa&,
                           const EnvironmentRenewal&, SemanticBudget = {});
}  // namespace abcd::analysis
#endif

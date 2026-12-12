// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_CONTROL_H_
#define ABCD_SOURCE_EXCEPTION_CONTROL_H_

#include "control_plan.h"
#include "exception_plan.h"
#include "protocol_region_ownership.h"

namespace abcd::source {
struct PhaseControlUnit {
  analysis::WorkBlockId block;
  bool operator==(const PhaseControlUnit&) const = default;
};
struct TryControlUnit {
  analysis::TryId region;
  bool operator==(const TryControlUnit&) const = default;
};
using TryExitSource = std::variant<analysis::EdgeId, analysis::TryId>;
struct TryExitUnit {
  analysis::TryId region;
  analysis::CatchPart part;
  TryExitSource source;
  analysis::WorkBlockId target;
  bool operator==(const TryExitUnit&) const = default;
};
// A close unit is entry-qualified. Its outcome ports keep the original edge,
// exception identity and correlated completion, not fabricated source values.
enum class CloseContinuationPlacement : std::uint8_t {
  kOrdinary, kRequiresFinalizer
};
struct ProtocolCloseSuccessor {
  ControlArcId arc;
  ControlId target;
  bool operator==(const ProtocolCloseSuccessor&) const = default;
};
struct ProtocolCloseUnit {
  IteratorProtocolId protocol;
  analysis::CompletionEdge entry;
  analysis::PendingCompletion pending;
  std::uint32_t first_port = 0, port_count = 0;
  // A source-plan obligation. Physical close outcomes still use pending.
  CloseContinuationPlacement continuation = CloseContinuationPlacement::kOrdinary;
  // Projected source continuation. The pending completion and its original
  // outcome edges still own the runtime destination and its copies.
  std::optional<ProtocolCloseSuccessor> successor;
  bool operator==(const ProtocolCloseUnit&) const = default;
};
using ExceptionControlUnit = std::variant<PhaseControlUnit, TryControlUnit, TryExitUnit, ProtocolCloseUnit>;
struct ControlArc {
  // Absence means a wrapper continuation, not an original operation/PC.
  std::optional<analysis::EdgeId> edge;
  bool operator==(const ControlArc&) const = default;
};
struct TryControlRegion {
  ControlId wrapper;
  ControlId body;
  ControlId handler;
  // Control layout may wrap the protected arm in a label or loop. Its
  // incoming completion edges still name this original retained phase.
  analysis::WorkBlockId entry_phase;
  std::optional<analysis::WorkBlockId> exit;  // Unique implicit continuation, if any.
  bool operator==(const TryControlRegion&) const = default;
};
struct IteratorContinuationProof;
struct SinglePassScopes;
struct SinglePassControl {
  IteratorProtocolId protocol;
  ControlId wrapper, body, continuation;
  bool operator==(const SinglePassControl&) const = default;
};
struct ExceptionControl {
  std::shared_ptr<const IteratorContinuationProof> continuations;
  std::shared_ptr<const SinglePassScopes> single_pass;
  std::vector<SinglePassControl> iterator_scopes;
  // The skeleton's original-node prefix addresses units, not ValueProgram
  // blocks; loop wrappers/transfers follow that prefix. Its original arcs map
  // through arcs. No ValueProgram is fabricated: phases/dispatch stay intact.
  ControlPlan skeleton;
  std::vector<ExceptionControlUnit> units;
  std::vector<ControlArc> arcs;
  // Original TryId indexed. Absence is checked against the inactive-region proof.
  std::vector<std::optional<TryControlRegion>> regions;
  // Disconnected phases certified unreachable by original ExceptionFlow.
  // Removed Before operations retain sites but no effects/reads/definitions.
  std::vector<analysis::WorkBlockId> inactive_phases;
  // Verified controls with no independent source statement. These include
  // forward scaffolding and transfers owned by a native iterator close.
  std::vector<ControlId> inactive_controls;
  std::vector<ExceptionRegionRole> region_roles;
  // Lexical enclosure after removing only proven transparent rethrows.
  // A native protocol owner keeps its scope and separate completion proof.
  std::vector<std::optional<analysis::CatchScope>> forwarded_enclosures;
  [[nodiscard]] std::optional<analysis::CatchScope> ForwardedScope(std::optional<analysis::CatchScope> scope) const {
    if (scope && !forwarded_enclosures.empty() && region_roles[scope->region.value] == ExceptionRegionRole::kForwardedTry)
      return forwarded_enclosures[scope->region.value];
    return scope;
  }
  std::vector<analysis::CloseOutcomeLeaving> protocol_ports;
  std::optional<ControlLoopScopeDemand> loop_scope;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
enum class ExceptionControlError : std::uint8_t {
  kInput, kRevision, kRegion, kCrossEntry, kMultipleExits, kCycle, kStructure,
  kWorkLimit, kResourceLimit
};
// The native iterator proof still requests the original single-continuation
// obstruction. Ordinary control may use enclosing labels for multiple exits.
enum class TryExitMode : std::uint8_t { kLexical, kSingleContinuation };
// Reuse a successful lexical control check inside one synchronous tree pass.
// The enclosing pass keeps the supplied graph, body, input and plan immutable.
// Each caller still checks its own bindings, syntax and edge ownership.
class ScopedExceptionControlCheck {
 public:
  ScopedExceptionControlCheck(const abc::MethodBody&, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&, const ExceptionControl&,
      const VerifiedProtocolRegionOwnership*);
  ~ScopedExceptionControlCheck();
  ScopedExceptionControlCheck(const ScopedExceptionControlCheck&) = delete;
  ScopedExceptionControlCheck& operator=(const ScopedExceptionControlCheck&) = delete;

 private:
  friend std::variant<std::uint64_t, ExceptionControlError> VerifyExceptionControl(
      const abc::MethodBody&, const analysis::ValueProgram&, const analysis::PhasedValueInput&,
      const ExceptionPlan&, const ExceptionControl&, analysis::SemanticBudget,
      const VerifiedProtocolRegionOwnership*, TryExitMode);
  bool Matches(const abc::MethodBody&, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&, const ExceptionControl&,
      const VerifiedProtocolRegionOwnership*) const;
  inline static thread_local ScopedExceptionControlCheck* active_ = nullptr;
  ScopedExceptionControlCheck* previous_;
  VerifiedProtocolRegionOwnership::ControlInput input_;
  const VerifiedProtocolRegionOwnership* protocols_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  bool checked_ = false;
};
struct ExceptionControlFailure {
  ExceptionControlError kind;
  ControlFailure cause;
};
struct ExceptionControlRegionFailure {
  ExceptionControlError kind;
  analysis::TryId region;
  std::array<ExceptionExitEvidence,2> exits;
  std::optional<ExceptionRegionEvidence> exception_region;
};
[[nodiscard]] std::variant<ExceptionControl, ExceptionControlError, ExceptionControlFailure, ExceptionControlRegionFailure> BuildExceptionControl(
    const abc::MethodBody& body, const analysis::ValueProgram& graph,
    const analysis::PhasedValueInput& input, const ExceptionPlan& regions,
    analysis::SemanticBudget budget = {},
    const VerifiedProtocolRegionOwnership* protocols = nullptr,
    std::shared_ptr<const IteratorContinuationProof> continuations = {},
    std::shared_ptr<const SinglePassScopes> single_pass = {},
    TryExitMode exit_mode = TryExitMode::kLexical,
    std::optional<LexicalScopeDemand> scope = {});
[[nodiscard]] std::variant<std::uint64_t, ExceptionControlError> VerifyExceptionControl(
    const abc::MethodBody& body, const analysis::ValueProgram& graph,
    const analysis::PhasedValueInput& input, const ExceptionPlan& regions,
    const ExceptionControl& control, analysis::SemanticBudget budget = {},
    const VerifiedProtocolRegionOwnership* protocols = nullptr,
    TryExitMode exit_mode = TryExitMode::kLexical);
}  // namespace abcd::source
#endif

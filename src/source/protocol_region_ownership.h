// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PROTOCOL_REGION_OWNERSHIP_H_
#define ABCD_SOURCE_PROTOCOL_REGION_OWNERSHIP_H_
#include <memory>
#include <optional>

#include "close_completion.h"
#include "exception_forwarding.h"
namespace abcd::source {
class PhasedBody;
struct ExceptionControl;
struct ForOfEvaluationPlan;
// A summary is diagnostic data. Only independent original-flow verification
// can mint ownership; one missing close prevents projection of the whole method.
class VerifiedProtocolRegionOwnership {
 public:
  VerifiedProtocolRegionOwnership(VerifiedProtocolRegionOwnership&&) noexcept = default;
  VerifiedProtocolRegionOwnership& operator=(VerifiedProtocolRegionOwnership&&) noexcept = default;
  const CloseCompletionSummary& Summary() const { return summary_; }
  const ProtocolForwarding& Forwarding() const { return forwarding_; }
  const IteratorKeys& Keys() const { return keys_; }
  const IteratorProtocolScan& Scan() const { return scan_; }
  abc::ProfileId Profile() const { return profile_; }
  SourceContract Contract() const { return contract_; }
  std::uint64_t VerificationWork() const { return verification_work_; }
  const std::shared_ptr<const ForOfEvaluationPlan>& CheckedEvaluation() const { return checked_evaluation_; }
  // Only PhasedBody publishes the independently verified result against its
  // unchanged, owner-held input. Standalone callers still replay verification.
  bool MatchesPrepared(const abc::MethodBody&, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&) const;
  bool MatchesCheckedControl(const abc::MethodBody&, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&, const ExceptionControl&) const;
 private:
  friend class PhasedBody;
  friend class VerifiedCompletionPorts;
  friend class ScopedExceptionControlCheck;
  struct BodyIdentity {
    const abc::BodyInstruction* instructions;
    const abc::TryRegion* tries;
    const abc::CatchHandler* handlers;
    std::size_t instruction_count, try_count, handler_count;
    explicit BodyIdentity(const abc::MethodBody&);
    bool operator==(const BodyIdentity&) const = default;
  };
  struct InputIdentity {
    analysis::IrRevision revision;
    analysis::CfgRevision cfg;
    const analysis::ValueOp* operations;
    const analysis::WorkEdge* edges;
    const analysis::ValueDefinition* values;
    const analysis::ExceptionFlow* flow;
    const analysis::ExceptionSsa* ssa;
    const analysis::ValueKinds* facts;
    const analysis::GuardedCatchEvidence* guarded;
    const ExceptionRegion* regions;
    const ExceptionTransfer* transfers;
    abc::FrameLayout frame;
    InputIdentity(const analysis::ValueProgram&, const analysis::PhasedValueInput&, const ExceptionPlan&);
    bool operator==(const InputIdentity&) const = default;
  };
  struct ControlInput {
    const abc::MethodBody* body;
    const analysis::ValueProgram* graph;
    const ExceptionPlan* regions;
    const ExceptionControl* control;
    const analysis::ExceptionFlow* flow;
    const analysis::ExceptionSsa* ssa;
    const analysis::EnvironmentFlow* environments;
    const analysis::ExceptionValueFlow* values;
    const analysis::ExceptionInputProof* proof;
    const abc::FrameLayout* frame;
    ControlInput(const abc::MethodBody&, const analysis::ValueProgram&,
        const analysis::PhasedValueInput&, const ExceptionPlan&, const ExceptionControl&);
    bool operator==(const ControlInput&) const = default;
  };
  VerifiedProtocolRegionOwnership(CloseCompletionSummary summary, IteratorKeys keys,
      IteratorProtocolScan scan, ProtocolForwarding forwarding, abc::ProfileId profile, SourceContract contract,
      std::uint64_t work, BodyIdentity body, InputIdentity input)
      : summary_(std::move(summary)), keys_(std::move(keys)), scan_(std::move(scan)),
        forwarding_(std::move(forwarding)), profile_(profile), contract_(contract), verification_work_(work),
        body_(body), input_(input) {}
  CloseCompletionSummary summary_;
  IteratorKeys keys_;
  IteratorProtocolScan scan_;
  ProtocolForwarding forwarding_;
  abc::ProfileId profile_;
  SourceContract contract_;
  std::uint64_t verification_work_;
  BodyIdentity body_;
  InputIdentity input_;
  std::optional<ControlInput> checked_control_;
  // Placement proof owned with the unchanged prepared control.
  std::shared_ptr<const ForOfEvaluationPlan> checked_evaluation_;
  bool prepared_ = false;
  friend std::variant<VerifiedProtocolRegionOwnership, CloseCompletionFailure> VerifyProtocolRegionOwnership(
      const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&, IteratorKeys,
      IteratorProtocolScan, CloseCompletionSummary, analysis::SemanticBudget, SourceContract, const VerifiedCompletionPorts*);
};
[[nodiscard]] std::variant<VerifiedProtocolRegionOwnership, CloseCompletionFailure> VerifyProtocolRegionOwnership(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedValueInput&, const ExceptionPlan&, IteratorKeys,
    IteratorProtocolScan, CloseCompletionSummary, analysis::SemanticBudget = {}, SourceContract = kSourceContract, const VerifiedCompletionPorts* = nullptr);
}
#endif

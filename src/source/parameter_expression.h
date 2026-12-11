// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PARAMETER_EXPRESSION_H_
#define ABCD_SOURCE_PARAMETER_EXPRESSION_H_
#include <algorithm>
#include <memory>

#include "default_value_proof.h"
namespace abcd::source {
enum class ParameterExpressionError : std::uint8_t {
  kRevision,
  kParameter,
  kControl,
  kExpression,
  kOrder,
  kEscape,
  kScope,
  kCatchState,
  kCorrespondence,
  kResourceLimit,
  kWorkLimit
};
struct ParameterExpressionFailure {
  ParameterExpressionError kind;
  std::optional<std::uint32_t> parameter;
  std::optional<analysis::OpId> operation;
};
enum class ParameterObjectPlacement : std::uint8_t { kSignature, kKeepInBody };
struct ParameterLiteralDefinition {
  analysis::OpId allocation;
  analysis::OpId definition;
  bool operator==(const ParameterLiteralDefinition&) const = default;
};
struct ParameterExpressionCertificate {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::uint32_t formals = 0, length = 0;
  std::vector<DefaultCandidate> defaults;
  std::vector<DefaultOpPlacement> events;
  std::vector<analysis::ValueExceptionalExit> exceptions;
  // Grouped by allocation and ordered by the original commit within each group.
  std::vector<ParameterLiteralDefinition> literal_definitions;
  auto LiteralDefinitions(analysis::OpId allocation) const {
    return std::ranges::equal_range(literal_definitions, allocation, {}, &ParameterLiteralDefinition::allocation);
  }
  // Original lexical read -> private entry binding, indexed by operation
  // when a default uses the allocated-cell protocol. Incoming cells keep
  // their ordinary capture binding and have no entry here.
  std::vector<std::optional<analysis::ValueId>> cell_reads;
  std::optional<analysis::ValueId> callable_entry;
};
struct ParameterExpressionInput {
  std::shared_ptr<const analysis::ValueProgram> graph;
  ParameterExpressionCertificate certificate;
};
enum class ParameterRegionRole : std::uint8_t { kTest, kInitializer };
struct ParameterRegionBlock {
  analysis::WorkBlockId block;
  std::uint32_t parameter;
  ParameterRegionRole role;
};
struct ParameterRegions {
  std::vector<ParameterRegionBlock> blocks;
  std::size_t allocated_bytes;
  std::uint64_t work;
};
// The raw ABI receiver is available as an initializer operand only when
// its entry value is already a language value. Syntax checks the callable.
inline bool ParameterReceiverInput(const analysis::ValueDefinition& value) {
  const auto* entry = std::get_if<analysis::EntryDefinition>(&value.origin);
  return entry && std::holds_alternative<analysis::ReceiverEntry>(*entry) &&
      value.life == analysis::ValueLife::kLive && value.domain.IsLanguage();
}
inline bool ParameterCallableInput(const analysis::ValueDefinition& value) {
  const auto* entry = std::get_if<analysis::EntryDefinition>(&value.origin);
  return entry && std::holds_alternative<analysis::CallableEntry>(*entry) &&
      value.life == analysis::ValueLife::kLive && value.domain.IsLanguage();
}
// The method's own environment prologue at the start of block 0: pushes and
// lexical stores of entry values other than a defaulted formal (receiver,
// new.target, callee or a non-default parameter). It runs no user code, reads
// no defaulted formal, and stays in the residual body; it is never an event.
// Returns the first operation index after that prefix (block 0's first op if
// there is none).
std::uint32_t ParameterEnvironmentPrefixEnd(const analysis::ValueProgram&,
                                            std::uint32_t length);
// Candidate entry action. For captured formals the verifier separately ties
// every retained store to the exact allocated cell and initialization proof.
bool ParameterEnvironmentOperation(const analysis::ValueProgram&, analysis::OpId,
                                   std::uint32_t formals);
std::variant<ParameterRegions, ParameterExpressionFailure>
DeriveParameterRegions(const analysis::ValueProgram&,
                       std::span<const DefaultCandidate>,
                       analysis::SemanticBudget = {});
struct ParameterExpressionCost {
  std::size_t allocated_bytes;
  std::uint64_t work;
};
// Straight-line missing arms are expression evaluations, not arbitrary effect
// regions. The verifier owns conditionality, use closure, parameter scope and
// exact caller exits; discovery never grants permission to migrate an event.
class ParameterExpressionProof {
 public:
  static std::variant<ParameterExpressionProof, ParameterExpressionFailure>
  Build(const analysis::ValueProgram&, const ParameterPlan&,
        const DefaultCandidates&, std::uint32_t length,
        analysis::SemanticBudget = {},
        ParameterObjectPlacement = ParameterObjectPlacement::kSignature);
  ParameterExpressionProof(ParameterExpressionProof&&) noexcept = default;
  ParameterExpressionProof& operator=(ParameterExpressionProof&&) noexcept =
      default;
  const ParameterExpressionCertificate& Evidence() const { return evidence_; }
  auto Defaults() const { return std::span(evidence_.defaults); }
  auto Operations() const { return std::span(evidence_.events); }
  auto BodyEntry() const { return evidence_.defaults.back().join; }
  auto Revision() const { return evidence_.revision; }
  auto ControlRevision() const { return evidence_.cfg_revision; }
  auto AllocatedBytes() const { return cost_.allocated_bytes; }
  auto Work() const { return cost_.work; }

 private:
  ParameterExpressionProof() = default;
  ParameterExpressionCertificate evidence_;
  ParameterExpressionCost cost_{};
};
std::variant<ParameterExpressionCost, ParameterExpressionFailure>
VerifyParameterExpressions(const analysis::ValueProgram&, const ParameterPlan&,
                           const ParameterExpressionCertificate&,
                           analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif

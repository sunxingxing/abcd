// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DEFAULT_BODY_H_
#define ABCD_SOURCE_DEFAULT_BODY_H_

#include <memory>

#include "cell_default_proof.h"
#include "cell_parameter_default.h"
#include "default_value_proof.h"
#include "expression_constants.h"
#include "parameter_expression.h"

namespace abcd::source {
struct FunctionBinding;
struct DefaultCaptureBindings {
  const CellPlan& cells;
  std::span<const FunctionBinding> functions;
};
enum class DefaultBodyError : std::uint8_t {
  kRevision, kShape, kProof, kFlow, kOrigin, kResourceLimit, kWorkLimit
};
struct InitializedParameterCommit {
  std::uint32_t parameter;
  analysis::ValueId initialized_entry;
  analysis::OpId store;
  ParameterCellIdentity destination;
};
struct SignatureCapture {
  std::uint32_t parameter;
  analysis::OpId read;
  std::optional<analysis::OpId> guard;
  analysis::InstructionId site;
  analysis::LexicalAddress address;
  IncomingCell storage;
};
// A real creation transferred out of the residual body. The immutable original
// owns its effects, environment and method identity; this is not a child binding.
struct SignatureCreation {
  std::uint32_t parameter;
  analysis::OpId creation;
  analysis::InstructionId site;
};
struct DefaultInitializer {
  std::uint32_t parameter;
  analysis::ValueOperand fallback;
  analysis::OpId initializer;
  std::optional<abc::PoolIndex> text;
  std::optional<AggregateKind> empty_aggregate;
};
constexpr std::optional<AggregateKind> EmptyAggregateKind(const TreeExpression& expression) {
  if (std::holds_alternative<EmptyObjectExpr>(expression)) return AggregateKind::kObject;
  if (std::holds_alternative<EmptyArrayExpr>(expression)) return AggregateKind::kArray;
  return {};
}
enum class DefaultStorage : std::uint8_t { kValue, kCell };
struct DefaultSignatureView {
  std::span<const DefaultInitializer> defaults;
  std::span<const DefaultOpPlacement> operations;
  auto Defaults() const { return defaults; }
  auto Operations() const { return operations; }
};
// `x = undefined`: es2abc keeps only the dead `undefined === x` comparison
// (no branch). Its removed operation is the signature's whole evidence: the
// residual body is otherwise unchanged and the default literal is undefined.
struct DeadDefaultProof {
  std::vector<DefaultOpPlacement> operations;
  [[nodiscard]] std::span<const DefaultOpPlacement> Operations() const { return operations; }
};
// Residual body under INITIALIZED source-formal inputs, not an equivalent
// standalone ABC method. Its private owner pairs the graph with the prologue
// proof. The source factory must add/prove the native signature before any
// publication; no input-correspondence certificate is copied into this graph.
class DefaultBody {
 public:
  DefaultBody(DefaultBody&&) noexcept = default;
  DefaultBody& operator=(DefaultBody&&) noexcept = default;
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError> Build(
      const analysis::ValueProgram& original, const ParameterPlan& parameters,
      const DefaultCandidates& candidates, std::uint32_t length,
      analysis::SemanticBudget budget = {});
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError> BuildCaptured(
      const analysis::ValueProgram&, const analysis::ValueEnvironments&,
      const CellPlan&, const ParameterPlan&, const DefaultCandidates&,
      std::uint32_t length, analysis::SemanticBudget budget = {});
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError>
  BuildExpressions(const analysis::ValueProgram&, const ParameterPlan&,
                   const DefaultCandidates&, std::uint32_t length,
                   analysis::SemanticBudget budget = {},
                   ParameterObjectPlacement = ParameterObjectPlacement::kSignature);
  std::shared_ptr<const ParameterExpressionInput> ExpressionInput() const {
    return expression_input_;
  }
  const ParameterExpressionProof* Expressions() const {
    return std::get_if<ParameterExpressionProof>(&proof_);
  }
  [[nodiscard]] const CapturedDefaultBinding* Capture() const {
    const auto* proof = std::get_if<DefaultValueProof>(&proof_);
    return proof && proof->Capture() ? &*proof->Capture() : nullptr;
  }
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError> BuildCell(
      const analysis::ValueProgram& original, const analysis::ValueEnvironments& environments,
      const CellPlan& cells, const ParameterPlan& parameters, const CellDefaults& candidates,
      std::uint32_t length, analysis::SemanticBudget budget = {});
  // Keep a live undefined test in the body and retain its signature length.
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError> BuildLengthMarker(
      const analysis::ValueProgram& original, const ParameterPlan& parameters, std::uint32_t length,
      analysis::SemanticBudget budget = {}, const RetainedCellParameterDefault* retained = nullptr);
  // Bind a removed entry comparison to the inert signature default. The
  // optional original cell plan certifies retained argument-snapshot stores.
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError> BuildDeadUndefined(
      const analysis::ValueProgram&, const ParameterPlan&, std::uint32_t length,
      analysis::SemanticBudget budget = {}, const CellPlan* cells = nullptr);
  // The family may supply original creation bindings where body evaluation
  // still runs at invocation. A default closure must keep its actual cells.
  [[nodiscard]] static std::variant<DefaultBody, DefaultBodyError> BuildCellParameter(
      const analysis::ValueProgram&, const analysis::ValueEnvironments&, const CellPlan&,
      const ParameterPlan&, std::uint32_t length, analysis::SemanticBudget budget = {},
      const DefaultCaptureBindings* body_bindings = nullptr,
      std::optional<RetainedCellParameterDefault>* retained = nullptr);
  std::shared_ptr<const analysis::ValueProgram> CellParameterOriginal() const { return original_; }
  std::uint32_t FormalCount() const { return formal_count_; }
  std::uint32_t Length() const { return length_; }
  const CellParameterDefaultProof* CellParameters() const { return std::get_if<CellParameterDefaultProof>(&proof_); }
  std::span<const InitializedParameterCommit> ParameterCommits() const { return commits_; }
  std::span<const SignatureCapture> SignatureCaptures() const { return captures_; }
  std::span<const analysis::ValueExceptionalExit> SignatureExceptions() const { return exceptions_; }
  std::span<const SignatureCreation> SignatureCreations() const { return creations_; }
  // Original environment IDs belong only to this retained creation view.
  // Resolve them through its allocation OpIds before looking up residual cells.
  const analysis::ValueEnvironments* CreationEnvironments() const { return creation_environments_ ? &*creation_environments_ : nullptr; }
  std::span<const analysis::OpId> CreationAllocations() const { return creation_allocations_; }
  const SignatureCreation* CreationAt(analysis::InstructionId) const;
  const SignatureCapture* CaptureAt(analysis::InstructionId) const;
  const SignatureCapture* CaptureParameter(std::uint32_t) const;
  std::variant<CellParameterDefaultCost, CellParameterDefaultFailure> VerifyCellParameterSource(analysis::SemanticBudget) const;
  [[nodiscard]] const analysis::ValueProgram& Graph() const { return graph_; }
  // The caller supplies the same original graph used to build this owner.
  // Keep the already admitted input map only for consumers of retained values.
  void InstallWorkingGraph(analysis::ValueProgram&, bool retain_input_values);
  [[nodiscard]] bool MatchesRetainedValue(const analysis::ValueProgram&, analysis::UseId,
                                          analysis::SsaValueId) const;
  [[nodiscard]] DefaultSignatureView Signature() const {
    if (CellParameters()) return {initializers_, joint_operations_};
    return {initializers_, std::visit([](const auto& proof) -> std::span<const DefaultOpPlacement> {
      if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, CellParameterDefaultProof>) return {};
      else return proof.Operations();
    }, proof_)};
  }
  [[nodiscard]] std::span<const SignatureConstant> SignatureConstants() const { return constant_uses_; }
  [[nodiscard]] DefaultStorage Storage() const {
    return (std::holds_alternative<CellDefaultProof>(proof_) || CellParameters()) ? DefaultStorage::kCell : DefaultStorage::kValue;
  }
  [[nodiscard]] std::size_t AllocatedBytes() const { return allocated_bytes_; }
  [[nodiscard]] std::uint64_t Work() const { return work_; }
 private:
  static DefaultBody MakeLengthMarker(const analysis::ValueProgram&, std::uint32_t formal_count,
      std::uint32_t length, analysis::SemanticBudget);
  DefaultBody(analysis::ValueProgram graph,
              std::variant<DefaultValueProof, CellDefaultProof,
                           CellParameterDefaultProof, ParameterExpressionProof, DeadDefaultProof>
                  proof,
              std::vector<DefaultInitializer> initializers,
              std::vector<SignatureConstant> constant_uses, std::size_t bytes,
              std::uint64_t work)
      : graph_(std::move(graph)),
        proof_(std::move(proof)),
        initializers_(std::move(initializers)),
        constant_uses_(std::move(constant_uses)),
        allocated_bytes_(bytes),
        work_(work) {}
  analysis::ValueProgram graph_;
  std::variant<DefaultValueProof, CellDefaultProof, CellParameterDefaultProof,
               ParameterExpressionProof, DeadDefaultProof>
      proof_;
  std::vector<DefaultInitializer> initializers_;
  std::vector<SignatureConstant> constant_uses_;
  // Original input remains immutable for independent signature verification.
  std::shared_ptr<const analysis::ValueProgram> original_;
  std::vector<analysis::ValueId> retained_input_values_;
  std::shared_ptr<const ParameterExpressionInput> expression_input_;
  std::vector<DefaultOpPlacement> joint_operations_;
  std::vector<SignatureCapture> captures_;
  std::vector<SignatureCreation> creations_;
  std::vector<std::uint32_t> creation_sites_;
  std::optional<analysis::ValueEnvironments> creation_environments_;
  std::vector<analysis::OpId> creation_allocations_;
  std::vector<InitializedParameterCommit> commits_;
  std::vector<std::uint32_t> capture_sites_;
  std::vector<analysis::ValueExceptionalExit> exceptions_;
  std::uint32_t formal_count_ = 0, length_ = 0;
  std::size_t allocated_bytes_;
  std::uint64_t work_;
};
}  // namespace abcd::source
#endif

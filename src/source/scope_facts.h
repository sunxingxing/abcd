// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SCOPE_FACTS_H_
#define ABCD_SOURCE_SCOPE_FACTS_H_

#include "abcd/analysis/semantic_validation.h"
#include "abcd/analysis/exception_locals.h"

namespace abcd::analysis { struct ValueProgram; struct ValueId; }
namespace abcd::source {
struct MemberDefinitionSite;
class ClosurePublication {
 public:
  [[nodiscard]] static std::optional<analysis::InstructionId> UniqueStore(
      const analysis::ValueProgram&, analysis::ValueId);
  [[nodiscard]] bool Initializes(const analysis::LocalAccessPlan&, analysis::InstructionId,
                                 analysis::LocalCellId) const;
 private:
  friend class ScopeFacts;
  const analysis::ValueProgram* graph_ = nullptr;
  std::span<const MemberDefinitionSite> definitions_;
  analysis::InstructionId creation_{};
  std::optional<analysis::InstructionId> store_;
};
class FunctionContext;
// Borrowed genuine constructor/buffer-member context at DEFINECLASSWITHBUFFER.
// Defined members retain their real FunctionCreation binding instead. This is
// an original capture point, never a fabricated DEFINEFUNC for a class body.
struct ClassCaptureSite {
  const FunctionContext& owner;
  analysis::EnvironmentRef environment;
  std::optional<abc::CodeOffset> working_pc;
};
using CaptureSite = std::variant<analysis::CreationBinding, ClassCaptureSite>;
[[nodiscard]] std::optional<abc::CodeOffset> CapturePc(const CaptureSite& site);
[[nodiscard]] abc::MethodPosition CapturePosition(const CaptureSite& site);
[[nodiscard]] const analysis::ClassCreation* CaptureClassCreation(const ClassCaptureSite& site);
// The semantic instruction is this binding's creation: the exact DEFINEFUNC/
// DEFINEMETHOD, or the CREATEOBJECTWITHBUFFER of an object-literal method.
[[nodiscard]] inline bool CreatesBinding(const analysis::SemanticOperation& instruction,
                                         const analysis::CreationBinding& creation) {
  const bool sendable = std::holds_alternative<analysis::SendableCapture>(creation.capture);
  if (sendable != creation.target.attributes.sendable ||
      (sendable && (creation.creation.kind != analysis::CreationKind::kFunction ||
                    creation.property != analysis::kNoLiteralProperty))) return false;
  if (creation.property != analysis::kNoLiteralProperty)
    return creation.creation.home_object == analysis::HomeObjectInput::kLiteralObject &&
        std::holds_alternative<analysis::BufferedObjectCreation>(instruction);
  const auto* operation = std::get_if<analysis::FunctionCreation>(&instruction);
  return operation && operation->kind == creation.creation.kind &&
      operation->method == creation.creation.method &&
      operation->length.value == creation.creation.length.value &&
      operation->home_object == creation.creation.home_object &&
      operation->cache_slot == creation.creation.cache_slot;
}
using CaptureCell = std::variant<analysis::LocalCell, analysis::CapturedSlot>;
enum class CaptureStorageForm : std::uint8_t { kNative, kGuardedSlot };
enum class ScopeError : std::uint8_t {
  kSite, kEnvironment, kCell, kInitialization, kWrites, kDomain, kSlotRange
};
// Borrowed view of ONE freshly verified, unchanged semantic owner. The verifier
// owns sorted cell/store/barrier/guard indexes; no names or source text certify
// these facts. Keep all inputs alive and unchanged. Allocation IDs identify
// sites, not dynamic cell instances, especially on loop re-entry.
class NormalScopeFacts {
 public:
  NormalScopeFacts(const analysis::SemanticMethod& method, const analysis::SemanticProof& proof,
      std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> module_prefix = {},
      bool source_tdz = false)
      : NormalScopeFacts(method, proof.environments, proof.locals, proof.defined_captures,
                   proof.closure_writes) { module_prefix_ = module_prefix; source_tdz_ = source_tdz; }
  NormalScopeFacts(const analysis::SemanticMethod& method,
      const analysis::EnvironmentFlow& environments, const analysis::LocalAccessPlan& locals,
      const analysis::DefinedCaptures& defined, analysis::ClosureWrites writes)
      : method_(method), environments_(environments), locals_(locals), defined_(defined), writes_(writes) {}
  // A Guarded use of a local cell that is not yet initialized at creation is
  // admitted only as a deferred TDZ initialization. Besides the original
  // ordered local case, an initializing store that dominates all later
  // stores can use original allocation dominance over creation and store.
  // The tree must retain the allocation's activation
  // and scope and declare exactly at the store; dominance alone cannot do so.
  // Under the TDZ premise in language-source.md, a kSourceAccess use shares
  // the same activation proof.
  [[nodiscard]] std::variant<CaptureCell, ScopeError> Rebase(
      analysis::InstructionId creation, analysis::CapturedSlot capture,
      analysis::CaptureDomain requirement,
      std::optional<analysis::InstructionId>* deferred = nullptr,
      const ClosurePublication* publication = nullptr) const;
  [[nodiscard]] bool Matches(analysis::InstructionId site,
      const analysis::CreationBinding& creation) const;
  [[nodiscard]] bool Matches(analysis::InstructionId site, const ClassCaptureSite& creation) const;
  // Conservative logarithmic comparison/query bound; batch users debit this
  // before each query. Environment ancestry has a fixed uint32 depth domain.
  analysis::ClosureWrites Writes() const { return writes_; }

 private:
  std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> module_prefix_;
  const analysis::SemanticMethod& method_;
  const analysis::EnvironmentFlow& environments_;
  const analysis::LocalAccessPlan& locals_;
  const analysis::DefinedCaptures& defined_;
  analysis::ClosureWrites writes_;
  bool source_tdz_ = false;
};
// Same verified, unchanged exception owner. Before identifies ONE creation;
// original node IDs are never normal instruction indexes. All stores must pass
// VerifyExceptionInputs after applying locals.loads. Neither this borrowed view
// nor a successful CapturePlan closes locals.writes or child/source obligations.
// An indexed unique store may defer a Guarded/approved SourceTdz requirement,
// but native scope, activation and exception Commit need independent checks.
struct ExceptionScopeFacts {
  const analysis::ExceptionFlow& flow;
  const analysis::EnvironmentFlow& environments;
  const analysis::ExceptionLocals& locals;
  analysis::ExceptionNodeId before;
  bool source_tdz = false;
  [[nodiscard]] std::variant<CaptureCell, ScopeError> Rebase(
      analysis::InstructionId site, analysis::CapturedSlot capture, analysis::CaptureDomain domain,
      std::optional<analysis::InstructionId>* deferred = nullptr,
      CaptureStorageForm* storage = nullptr, const ClosurePublication* publication = nullptr) const;
  [[nodiscard]] bool Matches(analysis::InstructionId site, const analysis::CreationBinding& creation) const;
  [[nodiscard]] bool Matches(analysis::InstructionId site, const ClassCaptureSite& creation) const;
  analysis::ClosureWrites Writes() const { return locals.writes; }
};
class ScopeFacts {
 public:
  ScopeFacts(const analysis::SemanticMethod& method, const analysis::SemanticProof& proof,
      std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> module_prefix = {},
      bool source_tdz = false)
      : input_(NormalScopeFacts(method, proof, module_prefix, source_tdz)) {}
  ScopeFacts(const analysis::SemanticMethod& method, const analysis::EnvironmentFlow& environments,
      const analysis::LocalAccessPlan& locals, const analysis::DefinedCaptures& defined,
      analysis::ClosureWrites writes) : input_(NormalScopeFacts(method, environments, locals, defined, writes)) {}
  [[nodiscard]] ScopeFacts ForCreation(const analysis::ValueProgram&, analysis::InstructionId,
      std::span<const MemberDefinitionSite> definitions = {}) const;
  explicit ScopeFacts(ExceptionScopeFacts input) : input_(input) {}
  [[nodiscard]] std::variant<CaptureCell, ScopeError> Rebase(
      analysis::InstructionId site, analysis::CapturedSlot capture, analysis::CaptureDomain domain,
      std::optional<analysis::InstructionId>* deferred = nullptr,
      CaptureStorageForm* storage = nullptr) const;
  [[nodiscard]] bool Matches(analysis::InstructionId site, const CaptureSite& creation) const;
  [[nodiscard]] analysis::ClosureWrites Writes() const;
 private:
  std::variant<NormalScopeFacts, ExceptionScopeFacts> input_;
  ClosurePublication publication_;
};
}  // namespace abcd::source
#endif

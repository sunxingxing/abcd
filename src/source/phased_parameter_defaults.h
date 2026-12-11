// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_PARAMETER_DEFAULTS_H_
#define ABCD_SOURCE_PHASED_PARAMETER_DEFAULTS_H_

#include <optional>

#include "phased_body.h"
#include "tree_checks.h"

namespace abcd::source {
enum class PhasedParameterError : std::uint8_t {
  kInput,
  kOrdinal,
  kDecision,
  kInitializer,
  kOrder,
  kEscape,
  kCapture,
  kCorrespondence,
  kResourceLimit,
  kWorkLimit
};
// A fresh empty object/array per evaluation (`o = {}`, `xs = []`): an
// allocation, not a shared constant. Each one is a distinct atom.
struct PhasedEmptyObject { bool operator==(const PhasedEmptyObject&) const = default; };
struct PhasedEmptyArray { bool operator==(const PhasedEmptyArray&) const = default; };
using PhasedDefaultLiteral =
    std::variant<analysis::SpecialValue, analysis::IntegerLiteral,
                 analysis::Float64Bits, abc::PoolIndex, PhasedEmptyObject,
                 PhasedEmptyArray>;
struct PhasedParameterCommit {
  analysis::OpId store;
  analysis::OpId initial_store;
  CellId cell;
  analysis::WorkBlockId before, commit;
};
struct PhasedParameterDefault {
  std::uint32_t ordinal;
  analysis::ValueId entry;
  analysis::OpId comparison, decision, initializer;
  analysis::EdgeId provided, missing;
  analysis::WorkBlockId join;
  std::vector<analysis::ValueId> initialized;
  std::vector<analysis::OpId> initializer_ops;
  std::vector<PhasedParameterCommit> captures;
  PhasedDefaultLiteral literal;
};
struct PhasedParameterCertificate {
  std::uint32_t formals = 0, length = 0;
  std::vector<PhasedParameterDefault> defaults;
  std::vector<analysis::OpId> prefix;
  // No default moved: the body keeps its own `x === undefined` tests. This
  // formal is written `= undefined` only so the function's `length` is kept.
  std::optional<std::uint32_t> length_marker;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// The prefix needs the original imported values, cell identities and
// protection layout. Executable control is available to legacy callers only.
struct PhasedParameterSource {
  const RouteInputIdentity& Identity() const { return identity; }
  abc::EntityOffset Target() const { return method; }
  const analysis::ValueProgram& Graph() const { return graph; }
  const CellPlan* Cells() const { return cells; }

  const RouteInputIdentity& identity;
  abc::EntityOffset method;
  CallableKind callable;
  const analysis::ValueProgram& graph;
  analysis::PhasedValueInput input;
  const ExceptionPlan& regions;
  const CellPlan* cells;
  const ExceptionControl* control = nullptr;
  const VerifiedProtocolRegionOwnership* protocols = nullptr;
};

class PhasedParameterPrelude {
 public:
  ~PhasedParameterPrelude();
  PhasedParameterSource Source() const;
  std::size_t AllocatedBytes() const;
  std::uint64_t Work() const;

 private:
  friend class PhasedBody;
  friend class PhasedParameterDefaults;
  PhasedParameterPrelude(std::unique_ptr<const PhasedBody::Storage>,
                         const abc::MethodBody&, PhasedParameterCertificate);
  bool Matches(const abc::MethodBody&, const abc::FrameLayout&) const;

  std::unique_ptr<const PhasedBody::Storage> storage_;
  std::span<const abc::BodyInstruction> instructions_;
  std::span<const abc::TryRegion> tries_;
  std::span<const abc::CatchHandler> handlers_;
  PhasedParameterCertificate certificate_;
};

std::variant<PhasedParameterCertificate, PhasedParameterError>
ProvePhasedParameterDefaults(const PhasedParameterSource&, const abc::MethodBody&,
                             const abc::FrameLayout&, std::uint32_t length,
                             analysis::SemanticBudget = {});
std::variant<std::uint64_t, PhasedParameterError> VerifyPhasedParameterDefaults(
    const PhasedParameterSource&, const abc::MethodBody&, const abc::FrameLayout&,
    const PhasedParameterCertificate&, analysis::SemanticBudget = {});
// Native initialized formals are the residual's entry contract. The original
// phase input remains owned by the verified, immutable signature certificate.
// Only decisions change; instruction IDs, byte offsets and catch ports do not.
struct PhasedParameterResidual {
  abc::MethodBody body;
  std::size_t allocated_bytes;
  std::uint64_t work;
};
class PhasedParameterDefaults {
 public:
  const PhasedParameterCertificate& Evidence() const { return evidence_; }
  PhasedParameterSource Original() const;
  const abc::MethodBody& Body() const;
  const abc::FrameLayout& Frame() const { return frame_; }
  std::span<const SignatureConstant> SignatureConstants() const { return strings_; }
  std::variant<PhasedParameterResidual, PhasedParameterError> Residual(
      analysis::SemanticBudget = {}) const;
  std::size_t AllocatedBytes() const { return evidence_.allocated_bytes; }
  std::uint64_t Work() const { return evidence_.work; }

 private:
  // The file reader passes the same decoded input used to build the phases.
  // Only this handoff may select the protocol's owned copy by construction.
  friend class FilePhasedFunction;
  static std::variant<std::shared_ptr<const PhasedParameterDefaults>,
                      PhasedParameterError>
  Build(PhasedBody, abc::MethodBody, const abc::FrameLayout&, std::uint32_t,
        analysis::SemanticBudget = {});
  static std::variant<std::shared_ptr<const PhasedParameterDefaults>,
                      PhasedParameterError>
  Build(std::shared_ptr<PhasedParameterPrelude>, abc::MethodBody,
        const abc::FrameLayout&, analysis::SemanticBudget);
  using OriginalInput = std::variant<PhasedBody, std::shared_ptr<const PhasedParameterPrelude>>;
  static std::variant<std::shared_ptr<const PhasedParameterDefaults>,
                      PhasedParameterError>
  Seal(OriginalInput, std::optional<abc::MethodBody>, const abc::FrameLayout&,
       PhasedParameterCertificate, analysis::SemanticBudget);

  PhasedParameterDefaults(OriginalInput p, std::optional<abc::MethodBody> b,
                          abc::FrameLayout f,
                          PhasedParameterCertificate c)
      : original_(std::move(p)),
        body_(std::move(b)),
        frame_(f),
        evidence_(std::move(c)) {}
  OriginalInput original_;
  std::optional<abc::MethodBody> body_;
  abc::FrameLayout frame_;
  PhasedParameterCertificate evidence_;
  std::vector<SignatureConstant> strings_;
};
void BuildPhasedDefaultSignature(std::shared_ptr<const PhasedParameterDefaults>,
                                 const analysis::ValueProgram&, FunctionTree&,
                                 const ExpressionConstants&, TreeCheckBudget&);
void VerifyPhasedDefaultSignature(const FunctionTree&, TreeCheckBudget&);
void VerifyPhasedDefaultInput(const analysis::ValueProgram&,
                              const FunctionTree&, TreeCheckBudget&);
struct RecoveryFlow;
void VerifyPhasedDefaultRecovery(const FunctionTree&, const RecoveryFlow&,
                                 TreeCheckBudget&);
}  // namespace abcd::source
#endif

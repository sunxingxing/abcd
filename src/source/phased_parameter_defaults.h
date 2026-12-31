// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_PARAMETER_DEFAULTS_H_
#define ABCD_SOURCE_PHASED_PARAMETER_DEFAULTS_H_

#include <optional>

#include "default_body.h"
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
// An invocation-time read, including its observable getter and exception.
// An absent parameter denotes the generator's own receiver.
struct PhasedMemberRead {
  analysis::OpId read;
  abc::PoolIndex name;
  std::optional<std::uint32_t> parameter;
  bool operator==(const PhasedMemberRead&) const = default;
};
struct PhasedModuleRead {
  analysis::OpId read;
  std::optional<analysis::OpId> guard;
  ModuleSymbol target;
  bool operator==(const PhasedModuleRead&) const = default;
};
using PhasedDefaultValue =
    std::variant<analysis::SpecialValue, analysis::IntegerLiteral,
                 analysis::Float64Bits, abc::PoolIndex, PhasedEmptyObject,
                 PhasedEmptyArray, SignatureCapture, PhasedMemberRead, PhasedModuleRead>;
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
  PhasedDefaultValue fallback;
};
struct PhasedParameterCertificate {
  std::uint32_t formals = 0, length = 0;
  std::vector<PhasedParameterDefault> defaults;
  std::vector<analysis::OpId> prefix;
  // No default moved: the body keeps its own `x === undefined` tests. This
  // formal is written `= undefined` only so the function's `length` is kept.
  std::optional<std::uint32_t> length_marker;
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
  std::optional<abc::CodeOffset> invocation_end;
  const ModuleAliases* modules = nullptr;
};

class PhasedParameterPrelude {
 public:
  ~PhasedParameterPrelude();
  PhasedParameterSource Source() const;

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
                             const abc::FrameLayout&, std::uint32_t length);
std::variant<std::uint64_t, PhasedParameterError> VerifyPhasedParameterDefaults(
    const PhasedParameterSource&, const abc::MethodBody&, const abc::FrameLayout&,
    const PhasedParameterCertificate&);
// Native initialized formals are the residual's entry contract. The original
// phase input remains owned by the verified, immutable signature certificate.
// Only decisions change; instruction IDs, byte offsets and catch ports do not.
struct PhasedParameterResidual {
  abc::MethodBody body;
};
class PhasedParameterDefaults {
 public:
  const PhasedParameterCertificate& Evidence() const { return evidence_; }
  PhasedParameterSource Original() const;
  const abc::MethodBody& Body() const;
  const abc::FrameLayout& Frame() const { return frame_; }
  std::span<const SignatureConstant> SignatureConstants() const { return strings_; }
  std::variant<PhasedParameterResidual, PhasedParameterError> Residual(
      ) const;

 private:
  // The file reader passes the same decoded input used to build the phases.
  // Only this handoff may select the protocol's owned copy by construction.
  friend class FilePhasedFunction;
  static std::variant<std::shared_ptr<const PhasedParameterDefaults>,
                      PhasedParameterError>
  Build(PhasedBody, abc::MethodBody, const abc::FrameLayout&, std::uint32_t);
  static std::variant<std::shared_ptr<const PhasedParameterDefaults>,
                      PhasedParameterError>
  Build(std::shared_ptr<PhasedParameterPrelude>, abc::MethodBody,
        const abc::FrameLayout&);
  using OriginalInput = std::variant<PhasedBody, std::shared_ptr<const PhasedParameterPrelude>>;
  static std::variant<std::shared_ptr<const PhasedParameterDefaults>,
                      PhasedParameterError>
  Seal(OriginalInput, std::optional<abc::MethodBody>, const abc::FrameLayout&,
       PhasedParameterCertificate);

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
                                 const ExpressionConstants&, const CellPlan*,
                                 std::span<const std::optional<SymbolId>>);
void VerifyPhasedDefaultSignature(const FunctionTree&);
void VerifyPhasedDefaultBindings(const FunctionTree&, const CellPlan*,
                                 std::span<const std::optional<SymbolId>>);
void VerifyPhasedDefaultInput(const analysis::ValueProgram&,
                              const FunctionTree&);
struct RecoveryFlow;
void VerifyPhasedDefaultRecovery(const FunctionTree&, const RecoveryFlow&);
}  // namespace abcd::source
#endif

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CELL_PARAMETER_DEFAULT_H_
#define ABCD_SOURCE_CELL_PARAMETER_DEFAULT_H_
#include "cell_plan.h"
#include "parameter_plan.h"
#include "abcd/source/cell_parameter_default_failure.h"
namespace abcd::source {
enum class AggregateKind : std::uint8_t;
// Evidence specific to a guarded read of an incoming cell. Keep this separate
// from the parameter's private initialization relation: a function-creation
// initializer cannot supply a fictitious incoming cell or TDZ guard.
struct CellParameterCapture {
  CellId cell;
  DefaultCaptureIdentity identity;
  analysis::OpId read, guard;
  bool operator==(const CellParameterCapture&) const = default;
};
struct CellParameterFunction {
  analysis::OpId creation;
  bool operator==(const CellParameterFunction&) const = default;
};
struct CellParameterAllocation {
  analysis::OpId creation;
  AggregateKind kind;
  bool operator==(const CellParameterAllocation&) const = default;
};
struct CellParameterLiteral {
  // An immediate identifies its actual input use. Equal constants from other
  // operations are not aliases of this materialization.
  std::optional<analysis::OpId> materialization;
  // A closed, effect-free default may also prove its immediate on the
  // original control path, with the fallback store as its source anchor.
  std::variant<analysis::UseId, abc::PoolIndex, analysis::ValueOperand> value;
  bool operator==(const CellParameterLiteral&) const = default;
};
using CellParameterSource = std::variant<CellParameterCapture, CellParameterFunction,
    CellParameterAllocation, CellParameterLiteral>;
// Four identities: raw entry, initialized source formal (parameter ordinal),
// allocated body cell, and initializer occurrence. No source symbol is allocated.
struct CellParameterDefault {
  std::uint32_t parameter = 0;
  analysis::ValueId entry;
  CellId local;
  ParameterCellIdentity destination;
  CellParameterSource source;
  analysis::OpId Initializer() const {
    return std::visit([this](const auto& value) {
      using T = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<T, CellParameterCapture>) return value.read;
      else if constexpr (std::is_same_v<T, CellParameterLiteral>) return value.materialization.value_or(fallback_store);
      else { static_assert(std::is_same_v<T, CellParameterFunction> || std::is_same_v<T, CellParameterAllocation>); return value.creation; }
    }, source);
  }
  analysis::OpId initial_store, test, comparison, branch, fallback_store;
  analysis::EdgeId missing, provided;
  analysis::WorkBlockId join;
  bool operator==(const CellParameterDefault&) const = default;
};
struct CellParameterDefaultCost { std::size_t allocated_bytes = 0; std::uint64_t work = 0; };
// Evidence for retaining the entire initializer in the body. It certifies
// the first captured formal's undefined test and conditional store only.
class RetainedCellParameterDefault {
 public:
  bool Matches(const analysis::ValueProgram& graph, std::uint32_t length) const {
    return owner_ == &graph && revision_ == graph.revision && cfg_revision_ == graph.cfg_revision && length_ == length;
  }
  CellParameterDefaultCost Cost() const { return cost_; }

 private:
  friend class CellParameterDefaultProof;
  RetainedCellParameterDefault(const analysis::ValueProgram& graph, std::uint32_t length,
      CellParameterDefaultCost cost)
      : owner_(&graph), revision_(graph.revision), cfg_revision_(graph.cfg_revision), length_(length), cost_(cost) {}
  const analysis::ValueProgram* owner_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  std::uint32_t length_;
  CellParameterDefaultCost cost_;
};
// Pure original-IR analysis. A certificate proves only the private initialization
// relation; signature scope, family binding and publication remain gated.
class CellParameterDefaultProof {
 public:
  CellParameterDefaultProof(CellParameterDefaultProof&&) noexcept = default;
  CellParameterDefaultProof& operator=(CellParameterDefaultProof&&) noexcept = default;
  static std::variant<CellParameterDefaultProof, CellParameterDefaultFailure> Build(
      const analysis::ValueProgram&, const analysis::ValueEnvironments&, const CellPlan&,
      const ParameterPlan&, std::uint32_t length, analysis::SemanticBudget = {},
      std::optional<RetainedCellParameterDefault>* retained = nullptr);
  std::span<const CellParameterDefault> Defaults() const { return defaults_; }
  const CellParameterDefaultCost& Cost() const { return cost_; }
  analysis::IrRevision Revision() const { return revision_; }
  analysis::CfgRevision ControlRevision() const { return cfg_revision_; }
 private:
  CellParameterDefaultProof() = default;
  std::vector<CellParameterDefault> defaults_;
  CellParameterDefaultCost cost_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
};
// Rebuilds all indexes from immutable input, checks proposed records rather than
// trusting discovery flags. O((V+E+U) log(V+E+U)); charged scratch before allocation.
std::variant<CellParameterDefaultCost, CellParameterDefaultFailure> VerifyCellParameterDefaults(
    const analysis::ValueProgram&, const analysis::ValueEnvironments&, const CellPlan&,
    const ParameterPlan&, std::uint32_t length, std::span<const CellParameterDefault>,
    analysis::SemanticBudget = {});
CellParameterDefaultDiagnostic DiagnoseCellParameterDefaults(
    const analysis::ValueProgram&, const analysis::ValueEnvironments&, const CellPlan&,
    const ParameterPlan&, std::uint32_t length, abc::EntityOffset, analysis::SemanticBudget);
}
#endif

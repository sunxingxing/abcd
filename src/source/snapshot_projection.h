// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SNAPSHOT_PROJECTION_H_
#define ABCD_SOURCE_SNAPSHOT_PROJECTION_H_
#include "binding_plan_view.h"
#include "source_name_retirement.h"
#include "recovery_changes.h"
namespace abcd::source {
enum class SnapshotSelection : std::uint8_t {kRetain,kForward};
struct SnapshotMove {
  SymbolId binding;
  StmtId declaration;
  ExprId read,value;
  std::optional<ExprId> expression;
  StmtId statement;
  std::optional<StmtId> initialization;
};
// Own every changed semantic facet for one immutable transaction. Borrowed
// unchanged facets remain in the parent; neither trial nor commit may invent
// another retirement policy. Motion/name/unit proofs belong to the caller.
struct SnapshotProjection {
  std::vector<std::optional<BindingInitializer>> statements;
  std::vector<std::uint8_t> omitted;
  std::vector<std::optional<DeclarationValue>> values;
  std::vector<std::optional<DeclarationCompletion>> completions;
  std::vector<std::optional<ExprId>> replacements,forwarded_values;
  std::vector<std::optional<ExpressionTransport>> transports;
  std::vector<std::optional<SymbolId>> transported_reads;
  [[nodiscard]] BindingPlanView View(BindingPlanView parent) const;
  template<class Commit>
  void Publish(BindingInitializers& plan, RecoveryChanges& changes, Commit&& commit) const {
    // Only detached columns are populated. Journal writes update the parent
    // in place without replacing its storage or invalidating borrowed spans.
    changes.WriteTable<RecoveryField::kDeclarations>(plan, statements, commit);
    changes.WriteTable<RecoveryField::kOmissions>(plan, omitted, commit);
    changes.WriteTable<RecoveryField::kDeclarationValues>(plan, values, commit);
    changes.WriteTable<RecoveryField::kDeclarationCompletions>(plan, completions, commit);
    changes.WriteTable<RecoveryField::kReplacements>(plan, replacements, commit);
    changes.WriteTable<RecoveryField::kForwardedValues>(plan, forwarded_values, commit);
    changes.WriteTable<RecoveryField::kTransports>(plan, transports, commit);
  }
};
[[nodiscard]] std::variant<SnapshotProjection,TreeStructureError> PlanSnapshotProjection(
    BindingPlanView,std::span<const SnapshotMove>,std::span<const SnapshotSelection>,
    PrimitiveId undefined);
struct SnapshotRetention {
  std::vector<SnapshotSelection> selections;
  std::size_t allocated_bytes=0;
  std::uint64_t work=0;
};
// Current scopes describe restored bindings. Draft owners describe moved reads.
// Indexed name retirement closes restoration dependencies and nested transport
// components; it does not infer value availability, motion or cell identity.
[[nodiscard]] std::variant<SnapshotRetention,TreeStructureError> PlanSnapshotRetention(
    const RecoveryFlow& current,const RecoveryFlow& draft,std::span<const SnapshotMove>,
    std::span<const SourceRetentionDemand>);

}
#endif

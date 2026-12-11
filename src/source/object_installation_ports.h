// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_INSTALLATION_PORTS_H_
#define ABCD_SOURCE_OBJECT_INSTALLATION_PORTS_H_
#include "tree_checks.h"
#include "abcd/analysis/value_ir.h"
#include "abcd/source/source_tree.h"
namespace abcd::source {
struct EvaluationPlan;
struct TreeFlow;
struct ObjectInstallationPort {
  analysis::OpId definition, allocation;
  std::uint32_t first, count;
};
struct ObjectInstallationPorts {
  std::vector<ObjectInstallationPort> installations;
  std::vector<PropertyId> properties;
};
// Retains ALL source definition actions for each original installation, in
// source order. No representative-property shortcut or adjacency premise.
// This is operand provenance, not proof of effect/exception relocation.
[[nodiscard]] ObjectInstallationPorts IndexObjectInstallationPorts(
    const analysis::ValueProgram&, const EvaluationPlan&, const FunctionTree&,
    const TreeFlow&, TreeCheckBudget&);
}  // namespace abcd::source
#endif

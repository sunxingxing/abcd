// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cyclic_local_initialization.h"
#include "semantic_locals.h"
#include <algorithm>
#include <bit>
namespace abcd::analysis {
std::variant<std::uint64_t, SemanticProofFailure> ProveCyclicLocalInitialization(
    SemanticMethodAnalysis& analysis, LocalAccessPlan& plan,
    std::span<const std::optional<InstructionId>> allocations,
    ClosureWrites writes) {
  const auto resource = [] { return SemanticProofFailure{SemanticProofError::kResourceLimit, {}}; };
  const auto& method = analysis.method;
  const auto* dominance = std::get_if<DominatorTree>(&analysis.Dominators());
  if (!dominance) return resource();
  plan.block_entries.reserve(method.flow.blocks.size());
  plan.block_exits.reserve(method.flow.blocks.size());
  for (const auto& node : dominance->nodes) {
    plan.block_entries.push_back(node.begin); plan.block_exits.push_back(node.end);
  }
  plan.initializations.reserve(plan.stores.size());
  const auto block = [&](InstructionId site) {
    const auto after = std::upper_bound(method.flow.blocks.begin(), method.flow.blocks.end(), site.value,
        [](auto i, const auto& b) { return i < b.first_instruction; });
    if (after == method.flow.blocks.begin()) throw resource();
    return BlockId{static_cast<std::uint32_t>(after - method.flow.blocks.begin() - 1)};
  };
  for (const auto& store : plan.stores) {
    const auto allocation = allocations[plan.cells[store.cell.value].environment.value];
    if (!allocation) continue;
    const auto a = block(*allocation), s = block(store.instruction);
    const auto& scope = dominance->nodes[s.value];
    if (scope.begin && dominance->Dominates(a, s) && (a != s || *allocation < store.instruction))
      plan.initializations.push_back({store.cell, store.instruction, s, scope.begin, scope.end});
  }
  CompactLocalInitializations(plan.initializations);
  for (const auto& access : plan.accesses) {
    if (access.kind != LocalAccessKind::kLoad) continue;
    const auto allocation = allocations[plan.cells[access.cell.value].environment.value];
    const auto store = plan.InitializationBefore(access.cell, block(access.instruction), access.instruction);
    // This increment does not solve unknown closure writes around cycles.
    // With no unpreserved creation there is no such writer. Otherwise require
    // the existing family-wide Language premise; never infer it from a loop.
    const bool preserved = writes == ClosureWrites::kLanguage || plan.capture_barriers.empty();
    if (!allocation || !store || !preserved)
      return SemanticProofFailure{SemanticProofError::kInternalValue, method.instructions[access.instruction.value].pc,
          0, 0, InternalValueEvidence{!allocation || !store ? InternalValueReason::kCellInitialization :
              InternalValueReason::kCellPreservation, {}, access.instruction, {}, {}, {},
              plan.cells[access.cell.value], allocation, store}};
  }
  return std::uint64_t{};
}
}

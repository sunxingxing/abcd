// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_MODULES_H_
#define ABCD_ANALYSIS_EXCEPTION_MODULES_H_

#include "abcd/analysis/exception_value_flow.h"
#include "abcd/analysis/semantic_validation.h"

namespace abcd::analysis {
struct SendableSlotInputs {
  std::optional<std::uint16_t> class_slots;
  std::optional<LexicalSlot> initialized_receiver;
  std::span<const LexicalSlot> initialized_slots;  // Sorted and unique.
};
struct GuardedSendableSlot {
  InstructionId load, guard;
  std::optional<ExceptionNodeId> handler;
};
struct ExceptionModules {
  std::vector<ModuleReadFact> reads;
  std::vector<ExceptionLoadFact> loads;
  std::vector<GuardedSendableSlot> guarded_sendable_slots;
  std::vector<InstructionId> initialized_sendable_loads;
  std::uint64_t work_units = 0;
  std::size_t AllocatedBytes() const {
    return reads.capacity() * sizeof(ModuleReadFact) +
           loads.capacity() * sizeof(ExceptionLoadFact) +
           guarded_sendable_slots.capacity() * sizeof(GuardedSendableSlot) +
           initialized_sendable_loads.capacity() * sizeof(InstructionId);
  }
};
enum class ExceptionModuleError : std::uint8_t { kInvalidFlow, kResourceLimit, kInvalidPremise };
// Same immutable flow/SSA. Certifies module-load/static-name guard pairs,
// separated only by non-throwing acc->register copies, when both exceptional
// exits go to caller or the same dispatch target/Catch gateway, whose SSA
// definition overwrites accumulator. Each step from load Commit to guard is a
// single fallthrough into a single-entry node. No local catch sees removed
// Hole state: the guard Commit must dominate every observation of its copies,
// including phi inputs on their own edges. Bypasses remain unproven. Facts carry
// the guard instruction.
// Each load premise MUST have its corresponding guarded AST certificate.
// initialized_modules instead contains sorted unique original-coordinate LOCAL
// load sites whose owner proves initialization and Language-only later writes.
// These yield kInitialized source facts without moving a guard or throw edge.
// Sendable slot identities are supplied by the original module owner. A
// nonthrowing slot load shares the same copy proof. Preserve the guard's
// original exceptional destination for verification on the working graph.
// The approximate source policy models JS GetValue only at eligible unguarded
// Commit nodes. The read ledger carries the approximation to publication.
// O(I log(I+1)+N+E+V) work and O(I+N) storage for instructions, phase
// nodes, edges and SSA values. No per-load graph searches.
[[nodiscard]] std::variant<ExceptionModules, ExceptionModuleError>
ProveExceptionModules(const ExceptionFlow& flow, const ExceptionSsa& ssa,
                      SemanticBudget budget = {},
                      std::span<const LanguageLoadFact> initialized_modules = {},
                      ModuleReadPolicy module_reads = ModuleReadPolicy::kExact,
                      SendableSlotInputs sendable_slots = {});
}  // namespace abcd::analysis
#endif

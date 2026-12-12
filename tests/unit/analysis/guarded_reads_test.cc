// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "analysis/guarded_fixture.h"
#include "../../../src/analysis/guarded_reads.h"
#include "../../../src/analysis/phased_value_import.h"
#include "abcd/analysis/exception_captures.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
ValueProgram Graph(std::size_t count, bool copies = false, bool split = false, bool escape = false) {
  return test::WithGuardedGraph(count, copies, split, escape,
      [](const auto& graph, const auto&, const auto&) { return graph; });
}
std::pair<std::uint64_t, std::size_t> Run(std::size_t count, bool copies, bool split) {
  auto graph = Graph(count, copies, split);
  const auto built = ProveGuardedReads(graph);
  test::Check(std::holds_alternative<GuardedReads>(built));
  const auto& plan = std::get<GuardedReads>(built);
  test::Check(plan.reads.size() == count);
  test::Check(plan.reads.back().use == GuardedValueUse::kObserved);
  test::Check(plan.RetainedBytes() == plan.reads.capacity() * sizeof(GuardedRead));
  test::Check(plan.RetainedBytes() > 0 && plan.RetainedBytes() < plan.peak_bytes);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyGuardedReads(graph, plan)));
  auto changed = plan; changed.reads.front().guard = changed.reads.front().read;
  test::Check(std::get<GuardedReadError>(VerifyGuardedReads(graph, changed)) == GuardedReadError::kCorrespondence);
  changed = plan; changed.reads.pop_back();
  test::Check(std::get<GuardedReadError>(VerifyGuardedReads(graph, changed)) == GuardedReadError::kCorrespondence);
  changed = plan; changed.reads.back().use = GuardedValueUse::kCheckOnly;
  test::Check(std::get<GuardedReadError>(VerifyGuardedReads(graph, changed)) == GuardedReadError::kCorrespondence);
  SemanticBudget budget; budget.work = plan.work;
  test::Check(std::holds_alternative<GuardedReads>(ProveGuardedReads(graph, budget)));
  --budget.work;
  test::Check(std::get<GuardedReadError>(ProveGuardedReads(graph, budget)) == GuardedReadError::kWorkLimit);
  budget = {}; budget.bytes = 0;
  test::Check(std::get<GuardedReadError>(ProveGuardedReads(graph, budget)) == GuardedReadError::kResourceLimit);
  // Exact minimum admission, using a slow test-only search. Production does
  // not probe budgets, rebuild the graph, or walk one CFG per capture.
  std::size_t low = 0, high = plan.peak_bytes;
  while (low + 1 < high) {
    budget.bytes = low + (high - low) / 2;
    if (std::holds_alternative<GuardedReads>(ProveGuardedReads(graph, budget))) high = budget.bytes;
    else low = budget.bytes;
  }
  test::Check(plan.RetainedBytes() < high && high <= plan.peak_bytes);
  budget.bytes = high; test::Check(std::holds_alternative<GuardedReads>(ProveGuardedReads(graph, budget)));
  budget.bytes = high - 1;
  test::Check(std::get<GuardedReadError>(ProveGuardedReads(graph, budget)) == GuardedReadError::kResourceLimit);
  graph.ops[plan.reads.front().guard.value].life = ValueLife::kRemoved;
  test::Check(std::get<GuardedReadError>(VerifyGuardedReads(graph, plan)) == GuardedReadError::kCorrespondence);
  return {plan.work, plan.peak_bytes};
}
void MixedCatchInput(bool copy_before_guard, bool sendable = false, bool intervening_effect = false) {
  using abc::Opcode;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](Opcode opcode, std::initializer_list<std::uint8_t> operands = {}) {
    const auto encoded = static_cast<std::uint16_t>(opcode);
    bytes.push_back(static_cast<std::uint8_t>(encoded));
    if (encoded > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(encoded >> 8));
    bytes.insert(bytes.end(), operands);
  };
  emit(Opcode::kLDTRUE);
  emit(Opcode::kSTA_V8, {0});
  const abc::CodeOffset begin{static_cast<std::uint32_t>(bytes.size())};
  // This earlier exceptional edge always contributes the old value.
  emit(Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16, {0, 0, 0});
  std::optional<abc::CodeOffset> sendable_load;
  if (sendable) {
    sendable_load = abc::CodeOffset{static_cast<std::uint32_t>(bytes.size())};
    emit(Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM4_IMM4, {0});
  } else {
    emit(Opcode::kLDLEXVAR_IMM4_IMM4, {0});
  }
  if (intervening_effect) {
    emit(Opcode::kSTA_V8, {1});
    emit(Opcode::kJMP_IMM8, {2});
    emit(Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16, {0, 0, 0});
    emit(Opcode::kLDA_V8, {1});
  }
  if (copy_before_guard) emit(Opcode::kSTA_V8, {0});
  emit(Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
  if (!copy_before_guard) emit(Opcode::kSTA_V8, {0});
  // The later exceptional edge contributes the checked value.
  emit(Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16, {0, 0, 0});
  const auto end = static_cast<std::uint32_t>(bytes.size());
  emit(Opcode::kRETURNUNDEFINED);
  const abc::CodeOffset catch_site{static_cast<std::uint32_t>(bytes.size())};
  emit(Opcode::kLDA_V8, {0});
  emit(Opcode::kRETURN);
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.offset = begin;
  region.length = end - begin.value;
  region.handler_count = 1;
  body.tries.push_back(region);
  abc::CatchHandler handler;
  handler.offset = catch_site;
  handler.length = static_cast<std::uint32_t>(bytes.size()) - catch_site.value;
  body.handlers.push_back(handler);
  test::WithCapturedExceptionGraph(body, intervening_effect ? 2 : 1, [&](const auto& graph, const auto&, const auto&) {
    const auto proof = std::get<GuardedReads>(ProveGuardedReads(graph));
    test::Check(proof.reads.size() == (copy_before_guard || intervening_effect ? 0 : 1));
    if (!proof.reads.empty()) test::Check(proof.reads.front().use == GuardedValueUse::kObserved);
    if (sendable && !proof.reads.empty()) {
      const auto& pair = proof.reads.front();
      test::Check(std::holds_alternative<SendableLoad>(graph.ops[pair.read.value].operation));
      test::Check(pair.handler.has_value());
      test::Check(std::holds_alternative<std::uint64_t>(VerifyGuardedReads(graph, proof)));
    }
  }, sendable_load);
}
void SendableSlotGuard() {
  auto graph = Graph(1, true, true);
  const auto lexical = std::get<GuardedReads>(ProveGuardedReads(graph));
  const auto& pair = lexical.reads.front();
  graph.ops[pair.read.value].operation = SendableLoad{{{0}, {0}}};
  const auto sendable = std::get<GuardedReads>(ProveGuardedReads(graph));
  test::Check(sendable.reads == lexical.reads);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyGuardedReads(graph, sendable)));
  auto escapes = Graph(1, true, false, true);
  for (auto& op : escapes.ops)
    if (std::holds_alternative<ValueLexicalLoad>(op.operation)) op.operation = SendableLoad{{{0}, {0}}};
  test::Check(std::get<GuardedReads>(ProveGuardedReads(escapes)).reads.empty());
}
void NamedModuleGuardsWithoutBindingReads() {
  for (const auto count : {1U, 200U, 201U}) {
    auto graph = Graph(count, true, true);
    std::size_t replaced = 0;
    for (auto& op : graph.ops) {
      if (!std::holds_alternative<ValueLexicalLoad>(op.operation)) continue;
      op.operation = ValueModuleRead{ModuleSpace::kExternal, {0}};
      ++replaced;
    }
    test::Check(replaced == count);
    const SemanticBudget budget{0, graph.ops.size()};
    const auto proof = std::get<GuardedReads>(ProveGuardedReads(graph, budget));
    test::Check(proof.reads.empty() && proof.RetainedBytes() == 0 && proof.peak_bytes == 0);
    test::Check(proof.work == budget.work);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyGuardedReads(graph, proof, budget)));
    test::Check(std::get<GuardedReadError>(ProveGuardedReads(graph, {0, budget.work - 1})) ==
        GuardedReadError::kWorkLimit);
  }
}
void EmptyGuardCensus() {
  const auto body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kRETURNUNDEFINED)});
  test::WithCapturedExceptionGraph(body, 0, [](const auto& graph, const auto&, const auto&) {
    test::Check(!graph.ops.empty());
    const auto proof = std::get<GuardedReads>(ProveGuardedReads(graph, {0, graph.ops.size()}));
    test::Check(proof.reads.empty() && proof.peak_bytes == 0 && proof.RetainedBytes() == 0 &&
        proof.work == graph.ops.size());
    test::Check(std::holds_alternative<std::uint64_t>(VerifyGuardedReads(graph, proof, {0, proof.work})));
    const auto limited = ProveGuardedReads(graph, {0, proof.work - 1});
    test::Check(std::get<GuardedReadError>(limited) == GuardedReadError::kWorkLimit);
  });
}
}
int main() {
  std::pair<std::uint64_t, std::size_t> previous{};
  for (const auto n : {1U, 200U, 201U, 400U, 800U}) {
    const auto cost = Run(n, false, false);
    if (n > 200) test::Check(cost.first <= 3 * previous.first && cost.second <= 3 * previous.second);
    previous = cost;
  }
  Run(1, true, false); Run(1, true, true);
  test::WithGuardedGraph(1, false, false, false, [](const auto& graph, const auto&, const auto&) {
    const auto proof = std::get<GuardedReads>(ProveGuardedReads(graph));
    test::Check(proof.reads.size() == 1 && proof.reads.front().read > proof.reads.front().guard);
  }, true);
  const auto graph = Graph(1, true, false, true);
  test::Check(std::get<GuardedReads>(ProveGuardedReads(graph)).reads.empty());
  MixedCatchInput(false);
  MixedCatchInput(true);
  MixedCatchInput(false, true);
  MixedCatchInput(false, true, true);
  SendableSlotGuard();
  NamedModuleGuardsWithoutBindingReads();
  EmptyGuardCensus();
}

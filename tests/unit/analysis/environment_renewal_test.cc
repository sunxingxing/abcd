// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/environment_renewal.h"
#include "../../support/analysis/ssa_fixture.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <source_location>

#include "abcd/abc/call_type.h"
#include "abcd/analysis/exception_inputs.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/async_completion.h"
#include "../../../src/analysis/completion_relation_inputs.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/environment_carry_placement.h"
#include "../../../src/source/original_flow.h"
#include "abcd/source/source_tree.h"

using namespace abcd;
using namespace abcd::analysis;
namespace {
void Check(bool ok,
           std::source_location site = std::source_location::current()) {
  if (!ok) {
    std::cerr << site.file_name() << ":" << site.line()
              << " assertion failed\n";
    std::abort();
  }
}
template <class T, class... U>
T Take(std::variant<U...> v, std::source_location site = std::source_location::current()) {
  if (auto* p = std::get_if<T>(&v)) return std::move(*p);
  std::cerr << site.file_name() << ':' << site.line() << " unexpected alternative " << v.index() << '\n';
  std::abort();
}

void CheckResourceHandlerReachability(const std::shared_ptr<const ExceptionFlow>& flow,
                                      const std::shared_ptr<const ExceptionSsa>& ssa,
                                      abc::CodeOffset catch_pc, bool language_throw) {
  std::vector<EntryValueFact> entries;
  for (std::uint32_t v = 0; v < ssa->Values().size(); ++v) {
    const auto& value = ssa->Values()[v];
    if (std::holds_alternative<MethodEntry>(value.origin) &&
        std::holds_alternative<abc::RegisterId>(value.slot))
      entries.push_back({{v}, ValueKinds::Language()});
  }
  const auto reads = ssa->AllReads();
  const auto before = std::ranges::find_if(flow->nodes, [&](const auto& node) {
    return node.phase == ExceptionPhase::kBefore && flow->instructions[node.instruction.value].pc == catch_pc;
  });
  Check(before != flow->nodes.end());
  const ExceptionNodeId read_node{static_cast<std::uint32_t>(before - flow->nodes.begin())};
  const auto handler_read = std::ranges::find_if(reads, [&](const auto& read) {
    return read.instruction.value == read_node.value;
  });
  const bool normalized = flow->has_exception_refinements;
  Check((handler_read != reads.end()) == (language_throw || !normalized));

  const auto observable = Take<EnvironmentRenewalFailure>(
      ProveEnvironmentRenewal(*flow, *ssa, EnvironmentRenewalResources::kObservable));
  Check(observable.kind == EnvironmentRenewalError::kException);
  auto proof = Take<EnvironmentRenewal>(
      ProveEnvironmentRenewal(*flow, *ssa, EnvironmentRenewalResources::kExcluded));
  Check(proof.excluded.size() == (normalized ? 0U : 1U));
  auto environment = Take<EnvironmentFlow>(ProjectRenewedEnvironments(*flow, *ssa, proof));
  environment.renewal = std::make_shared<const EnvironmentRenewalEvidence>(
      flow, ssa, std::move(proof));
  Check(environment.Reachable(read_node.value) == language_throw);
  const auto locals = Take<ExceptionLocals>(ProveExceptionLocals(*flow, environment));

  const auto values = Take<ExceptionValueFlow>(ExceptionValueFlow::Build(*flow, *ssa, entries,
      PendingExceptionValues::kLanguage, locals.loads));
  const auto checked = VerifyExceptionInputs(*flow, *ssa, environment, values, nullptr, ExceptionInputDomain::kHoleTransport);
  if (language_throw || normalized) {
    Check(std::holds_alternative<ExceptionInputProof>(checked));
  } else {
    // This declaration-only projection cannot certify a scalar SSA read
    // that still belongs to the full exception graph.
    const auto* failure = std::get_if<ExceptionInputFailure>(&checked);
    Check(failure && failure->kind == ExceptionInputError::kResourceReachability &&
        failure->node == read_node && failure->pc == catch_pc);
  }
}

enum class ResetVariant {
  kAlwaysInitialize, kConditional, kObserveMixedPhi, kCarriedConditional, kCarriedObserveMixedPhi
};
enum class ExceptionalSuffix { kNone, kUnobserved, kLexicalRead, kAdditionalPop };
enum class ResourceHandler { kNone, kAllocationOnly, kAllocationOnlyCopies, kSharedWithThrow };
void CheckFreshSeedAfterOuterBackedge(ResetVariant variant = ResetVariant::kAlwaysInitialize,
                                    ExceptionalSuffix suffix = ExceptionalSuffix::kNone,
                                    unsigned suffix_nops = 0, EntryFrameCount entry_frames = {},
                                    ResourceHandler resource_handler = ResourceHandler::kNone) {
  // A returning outer iteration reaches the next inner seed with the last
  // inner generation retired. The replacement edge into the inner header
  // still carries an active environment and must keep its original input.
  using Op = abc::Opcode;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](Op opcode, std::initializer_list<std::uint8_t> operands = {}) {
    const auto start = bytes.size();
    bytes.push_back(static_cast<std::uint8_t>(opcode));
    bytes.insert(bytes.end(), operands);
    return start;
  };
  const auto link = [&](std::size_t branch, std::size_t target) {
    const auto delta = static_cast<std::ptrdiff_t>(target) - static_cast<std::ptrdiff_t>(branch);
    Check(delta >= INT8_MIN && delta <= INT8_MAX);
    bytes[branch + 1] = static_cast<std::uint8_t>(delta);
  };
  constexpr auto kOuterCondition = std::uint8_t{0};
  constexpr auto kInnerCondition = std::uint8_t{1};
  constexpr auto kSaved = std::uint8_t{2};
  constexpr auto kInitialize = std::uint8_t{3};
  constexpr auto kMixed = std::uint8_t{4};
  constexpr auto kSlot = std::uint8_t{0}; // depth 0, slot 0
  constexpr auto kFault = std::uint8_t{5};
  constexpr auto kThrowExtension = static_cast<std::uint8_t>(
      static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE) >> std::numeric_limits<std::uint8_t>::digits);
  const bool exceptional = suffix != ExceptionalSuffix::kNone;
  const bool conditional_store = variant != ResetVariant::kAlwaysInitialize;
  const bool carried = variant == ResetVariant::kCarriedConditional || variant == ResetVariant::kCarriedObserveMixedPhi;
  std::optional<std::size_t> skip_resource_throw;
  if (resource_handler != ResourceHandler::kNone) {
    Check(!exceptional);
    emit(Op::kNEWLEXENV_IMM8, {1});
    emit(Op::kPOPLEXENV);
    if (resource_handler == ResourceHandler::kSharedWithThrow) {
      emit(Op::kLDA_V8, {kOuterCondition});
      skip_resource_throw = emit(Op::kJEQZ_IMM8, {0});
      emit(Op::kLDUNDEFINED);
      emit(Op::kTHROW_PREF_NONE, {kThrowExtension});
    }
  }
  if (exceptional) emit(Op::kNEWLEXENV_IMM8, {1});
  const auto outer = emit(Op::kLDA_V8, {kOuterCondition});
  if (skip_resource_throw) link(*skip_resource_throw, outer);
  const auto done = emit(Op::kJEQZ_IMM8, {0});
  const auto seed = emit(Op::kNEWLEXENV_IMM8, {1});
  if (!conditional_store) {
    emit(Op::kLDUNDEFINED);
    emit(Op::kSTLEXVAR_IMM4_IMM4, {kSlot});
  }
  const auto inner = emit(Op::kLDA_V8, {kInnerCondition});
  const auto leave = emit(Op::kJEQZ_IMM8, {0});
  std::optional<std::size_t> active, retired;
  if (exceptional) {
    emit(Op::kLDA_V8, {kFault});
    active = emit(Op::kJEQZ_IMM8, {0});
  }
  std::optional<std::size_t> skip;
  if (conditional_store) {
    if (carried) emit(Op::kDEFINEFUNC_IMM8_ID16_IMM8, {0, 0, 0, 0});
    emit(Op::kLDA_V8, {kInitialize});
    skip = emit(Op::kJEQZ_IMM8, {0});
    emit(Op::kLDUNDEFINED);
    emit(Op::kSTLEXVAR_IMM4_IMM4, {kSlot});
  }
  const auto snapshot = emit(Op::kLDLEXVAR_IMM4_IMM4, {kSlot});
  if (skip) link(*skip, snapshot);
  emit(Op::kSTA_V8, {kSaved});
  emit(Op::kPOPLEXENV);
  const auto replacement = emit(Op::kNEWLEXENV_IMM8, {1});
  emit(Op::kLDA_V8, {kSaved});
  emit(Op::kSTLEXVAR_IMM4_IMM4, {kSlot});
  std::optional<std::size_t> observe_mixed;
  if (conditional_store) {
    // A mixed phi may carry a reset snapshot despite having no exact root.
    // Its unused scalar transport can disappear; a predicate consuming it
    // is an observable use of the original representation.
    emit(Op::kLDA_V8, {kInitialize});
    const auto literal = emit(Op::kJEQZ_IMM8, {0});
    emit(Op::kLDA_V8, {kSaved});
    const auto take_saved = emit(Op::kJMP_IMM8, {0});
    link(literal, emit(Op::kLDUNDEFINED));
    link(take_saved, emit(Op::kSTA_V8, {kMixed}));
    if (variant == ResetVariant::kObserveMixedPhi || variant == ResetVariant::kCarriedObserveMixedPhi)
      observe_mixed = emit(Op::kJEQZ_IMM8, {0});
  }
  link(emit(Op::kJMP_IMM8, {0}), inner);
  const auto departure = emit(Op::kPOPLEXENV);
  link(leave, departure);
  if (observe_mixed) link(*observe_mixed, departure);
  if (exceptional) {
    emit(Op::kLDA_V8, {kFault});
    retired = emit(Op::kJEQZ_IMM8, {0});
  }
  link(emit(Op::kJMP_IMM8, {0}), outer);
  link(done, emit(Op::kRETURNUNDEFINED));

  constexpr auto profile = abc::ProfileId::kDynamic1206;
  abc::MethodBody body;
  abc::CodeOffset catch_pc;
  if (exceptional) {
    const auto start = emit(Op::kLDUNDEFINED);
    link(*active, start);
    emit(Op::kTHROW_PREF_NONE, {kThrowExtension});
    link(*retired, emit(Op::kLDUNDEFINED));
    emit(Op::kTHROW_PREF_NONE, {kThrowExtension});
    catch_pc = {static_cast<std::uint32_t>(emit(Op::kPOPLEXENV))};
    for (unsigned i = 0; i < suffix_nops; ++i) emit(Op::kNOP);
    if (suffix == ExceptionalSuffix::kLexicalRead) emit(Op::kLDLEXVAR_IMM4_IMM4, {kSlot});
    if (suffix == ExceptionalSuffix::kAdditionalPop) emit(Op::kPOPLEXENV);
    emit(Op::kTHROW_PREF_NONE, {kThrowExtension});
    body.handlers.push_back({{}, catch_pc, static_cast<std::uint32_t>(bytes.size() - catch_pc.value)});
    body.tries.push_back({{static_cast<std::uint32_t>(start)},
                          static_cast<std::uint32_t>(catch_pc.value - start), 0, 1});
  } else if (resource_handler != ResourceHandler::kNone) {
    catch_pc = {static_cast<std::uint32_t>(bytes.size())};
    if (resource_handler == ResourceHandler::kAllocationOnlyCopies) {
      emit(Op::kSTA_V8, {kSaved});
      emit(Op::kLDA_V8, {kSaved});
    }
    emit(Op::kRETURN);
    body.handlers.push_back({{}, catch_pc, static_cast<std::uint32_t>(bytes.size() - catch_pc.value)});
    body.tries.push_back({{}, static_cast<std::uint32_t>(outer), 0, 1});
  }
  for (std::uint32_t pc = 0; pc < bytes.size();) {
    const auto decoded = Take<abc::DecodedInstruction>(
        abc::DecodeInstruction(std::span(bytes).subspan(pc), profile));
    std::optional<abc::CodeOffset> target;
    if (decoded.branch_delta)
      target = abc::CodeOffset{static_cast<std::uint32_t>(std::int64_t(pc) + *decoded.branch_delta)};
    body.instructions.push_back({{pc}, decoded, target});
    pc += decoded.size;
  }
  const auto registers = std::uint64_t{exceptional ? kFault : conditional_store ? kMixed : kSaved} + 1;
  auto flow_owner = std::make_shared<const ExceptionFlow>(
      Take<ExceptionFlow>(BuildExceptionFlow(body, profile, registers)));
  const auto& flow = *flow_owner;

  auto ssa_owner = std::make_shared<const ExceptionSsa>(
      Take<ExceptionSsa>(ExceptionSsa::Build(flow, registers)));
  const auto& ssa = *ssa_owner;
  if (resource_handler != ResourceHandler::kNone) {
    const bool language_throw = resource_handler == ResourceHandler::kSharedWithThrow;
    CheckResourceHandlerReachability(flow_owner, ssa_owner, catch_pc, language_throw);
    const auto projected = std::make_shared<const ExceptionFlow>(Take<ExceptionFlow>(
        BuildExceptionFlow(body, profile, registers, {}, nullptr, {}, {},
            PrivateNameUse::kRejectUnproved, nullptr, {}, {}, LexicalAllocationFailures::kExcluded)));
    const auto& allocation = projected->instructions.front();
    Check(std::holds_alternative<PushEnvironment>(allocation.operation) &&
        allocation.effects.normal == flow.instructions.front().effects.normal &&
        allocation.effects.exceptional == ExceptionalCompletion::kImpossible &&
        allocation.effects.exception_refinement == ExceptionRefinement::kLexicalAllocationResource);

    const auto projected_ssa = std::make_shared<const ExceptionSsa>(Take<ExceptionSsa>(
        ExceptionSsa::Build(*projected, registers)));
    const CompletionRelationInputs replay(body, profile, registers, *projected, *projected_ssa,
        CompletionReplay::kAwaits, std::nullopt);
    Check(!replay.Nodes().empty());
    CheckResourceHandlerReachability(projected, projected_ssa, catch_pc, language_throw);
    return;
  }
  if (exceptional) {
    constexpr auto resources = EnvironmentRenewalResources::kExcluded;
    const auto exact = Take<EnvironmentRenewalFailure>(ProveEnvironmentRenewal(flow, ssa, resources));
    Check(exact.kind == EnvironmentRenewalError::kException && exact.pc == catch_pc);
    std::shared_ptr<const EnvironmentDemand> demand;
    const auto legacy = Take<EnvironmentFlowFailure>(AnalyzeExceptionEnvironments(flow, entry_frames, demand));
    Check(demand && legacy.kind == EnvironmentFlowError::kAmbiguousJoin);
    auto projected = ProveEnvironmentRenewal(flow, ssa, resources, demand);
    const bool can_pop = suffix == ExceptionalSuffix::kUnobserved ||
        (suffix == ExceptionalSuffix::kAdditionalPop && entry_frames.value);
    if (!can_pop) {
      const auto rejected = Take<EnvironmentRenewalFailure>(std::move(projected));
      Check(rejected.kind == EnvironmentRenewalError::kException && rejected.pc == catch_pc);
      return;
    }
    auto proof = Take<EnvironmentRenewal>(std::move(projected));
    Check(proof.events.size() == 1 && proof.transfers.size() == 1 && proof.pop_demand == demand);
    const auto handler = std::ranges::find_if(flow.nodes, [&](const auto& node) {
      return node.phase == ExceptionPhase::kCatch && flow.instructions[node.instruction.value].pc == catch_pc;
    });
    Check(handler != flow.nodes.end());
    const auto joined = static_cast<std::size_t>(handler - flow.nodes.begin());
    auto environments = Take<EnvironmentFlow>(ProjectRenewedEnvironments(flow, ssa, proof));
    Check(environments.Reachable(joined) && !environments.before[joined] && environments.unobserved[joined]);
    Check(environments.demand == demand);
    Check(std::ranges::count(proof.unobserved, true) > suffix_nops);
    EnvironmentRenewalEvidence owner(flow_owner, ssa_owner, proof);
    Check(std::holds_alternative<std::uint64_t>(VerifyRenewedEnvironmentFlow(owner, environments)));
    environments.demand.reset();
    Check(std::holds_alternative<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(owner, environments)));
    environments.demand = demand;
    environments.unobserved[joined] = false;
    Check(std::holds_alternative<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(owner, environments)));
    auto forged = std::make_shared<EnvironmentDemand>(*demand);
    forged->local_pops[joined] = 0;
    proof.pop_demand = std::move(forged);
    Check(std::holds_alternative<EnvironmentRenewalFailure>(VerifyEnvironmentRenewal(flow, ssa, proof)));
    return;
  }
  auto renewal = ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded);
  if (const auto* failure = std::get_if<EnvironmentRenewalFailure>(&renewal); failure && !observe_mixed)
    std::cerr << "renewal at PC " << failure->pc.value << ", error " << static_cast<unsigned>(failure->kind) << '\n';
  if (observe_mixed) {
    const auto failure = Take<EnvironmentRenewalFailure>(std::move(renewal));
    Check(failure.kind == EnvironmentRenewalError::kCoverage && failure.pc.value == *observe_mixed);
    return;
  }
  const auto proof = Take<EnvironmentRenewal>(std::move(renewal));
  const auto pc = [&](std::uint32_t node) { return flow.instructions[flow.nodes[node].instruction.value].pc.value; };
  Check(proof.allocations.size() == 2 && proof.events.size() == 1 && proof.transfers.size() == 1);
  Check(pc(proof.allocations.front().instruction) == seed);
  Check(pc(proof.events.front().allocation.value) == replacement);
  Check(proof.inputs.size() == 2);
  for (const auto& input : proof.inputs) {
    Check(pc(proof.tokens[input.phi.value].site) == inner);
    Check(proof.tokens[input.value.value].kind == EnvironmentTokenKind::kAllocation);
  }
  const auto reset_projection = ProjectRenewedEnvironments(flow, ssa, proof);
  if (carried) Check(std::get<EnvironmentRenewalFailure>(reset_projection).kind == EnvironmentRenewalError::kSourceScope);
  else Check(std::holds_alternative<EnvironmentFlow>(reset_projection));
  auto wrong = proof;
  wrong.inputs.pop_back();
  Check(std::holds_alternative<EnvironmentRenewalFailure>(VerifyEnvironmentRenewal(flow, ssa, wrong)));
  if (!conditional_store) return;
  const auto& transfer = proof.transfers.front();
  const auto read_site = flow.nodes[transfer.read.value].instruction;
  const auto store_site = flow.nodes[transfer.store.value].instruction;
  if (carried) {
    Check(proof.carries.size() == 1 && proof.resets.empty());
    Check(proof.coverage[read_site.value] == EnvironmentRenewalRole::kTransferRead);
    Check(proof.coverage[store_site.value] == EnvironmentRenewalRole::kTransferStore);
    return;
  }
  Check(proof.coverage[read_site.value] == EnvironmentRenewalRole::kResetSnapshot);
  Check(proof.coverage[store_site.value] == EnvironmentRenewalRole::kResetRestore);
  wrong = proof;
  wrong.coverage[read_site.value] = EnvironmentRenewalRole::kTransferRead;
  Check(std::get<EnvironmentRenewalFailure>(VerifyEnvironmentRenewal(flow, ssa, wrong)).kind ==
        EnvironmentRenewalError::kCoverage);
  auto environments = Take<EnvironmentFlow>(ProjectRenewedEnvironments(flow, ssa, proof));
  environments.renewal = std::make_shared<const EnvironmentRenewalEvidence>(flow_owner, ssa_owner, proof);
  auto checked_locals = ProveExceptionLocals(flow, environments, {}, ClosureWrites::kLanguage);
  if (const auto* failure = std::get_if<ExceptionLocalFailure>(&checked_locals))
    std::cerr << "lexical proof " << int(failure->kind) << " at PC " << failure->pc.value << '\n';
  const auto locals = Take<ExceptionLocals>(std::move(checked_locals));
  Check(locals.loads.size() == 1 && pc(locals.loads[0].commit.value) == snapshot);
  Check(locals.loads[0].proof == ExceptionLoadProof::kLexicalResetSnapshot);
  Check(locals.deferred_initializations.size() == 1 &&
        locals.deferred_initializations[0].store == flow.nodes[proof.resets.front().initializer.value].instruction &&
        locals.deferred_initializations[0].store != store_site);
  std::vector<EntryValueFact> entries;
  for (std::uint32_t v = 0; v < ssa.Values().size(); ++v)
    if (std::holds_alternative<MethodEntry>(ssa.Values()[v].origin) &&
        std::holds_alternative<abc::RegisterId>(ssa.Values()[v].slot))
      entries.push_back({{v}, ValueKinds::Language()});

  const auto values = Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, PendingExceptionValues::kLanguage, locals.loads));
  const auto saved = ssa.Write(locals.loads[0].commit);
  Check(saved && values.Facts()[saved->value] == ValueKinds::Language().Join(ValueKinds::Hole()));
  const auto inputs = Take<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, environments,
      values, nullptr, ExceptionInputDomain::kHoleTransport));
  Check(std::get<ExceptionInputFailure>(VerifyExceptionInputs(flow, ssa, environments,
      values)).kind == ExceptionInputError::kInternalValue);
  const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(registers, 0, {}));
  const PhasedValueInput input{flow, ssa, environments, values, inputs, frame};
  auto graph = Take<ValueProgram>(ImportPhasedValues(input));
  Check(graph.values[saved->value].domain == values.Facts()[saved->value]);
  Check(graph.values[saved->value].life == ValueLife::kRemoved && !graph.values[saved->value].first_use);
  Check(graph.ops[read_site.value].life == ValueLife::kRemoved && graph.ops[store_site.value].life == ValueLife::kRemoved);
  Check(std::any_of(graph.values.begin(), graph.values.end(), [](const auto& value) {
    return value.life == ValueLife::kRemoved && std::holds_alternative<PhiDefinition>(value.origin);
  }));
  graph.origins[store_site.value].disposition = OriginDisposition::kElidedPure;
  Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(graph, input)));
}
ExceptionNodeId RestoreCommit(const ExceptionFlow& flow,
                              const EnvironmentTransfer& transfer) {
  const auto instruction = flow.nodes[transfer.store.value].instruction;
  for (std::uint32_t node = 0; node < flow.nodes.size(); ++node)
    if (flow.nodes[node].instruction == instruction &&
        flow.nodes[node].phase == ExceptionPhase::kCommit)
      return {node};
  std::abort();
}
bool ReachesWithoutRestore(const ExceptionFlow& flow,
                           const EnvironmentRenewal& proof,
                           ExceptionNodeId begin, ExceptionNodeId target,
                           ExceptionNodeId omitted) {
  // Deliberately small independent oracle: remove one successful Commit,
  // then ask whether the original exit is still reachable.
  std::vector<bool> visited(flow.nodes.size());
  std::vector<ExceptionNodeId> pending{begin};
  visited[begin.value] = true;
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto node = pending[i];
    if (node == target) return true;
    const auto& from = flow.nodes[node.value];
    for (std::uint8_t edge = 0; edge < from.successor_count; ++edge) {
      const auto destination = from.successors[edge].target;
      if (destination == omitted || visited[destination.value] ||
          std::any_of(proof.excluded.begin(), proof.excluded.end(),
                      [&](const auto& cut) {
                        return cut.source == node && cut.target == destination;
                      }))
        continue;
      visited[destination.value] = true;
      pending.push_back(destination);
    }
  }
  return false;
}
void CheckFrontierCounts(const ExceptionFlow& flow,
                         const EnvironmentRenewal& proof) {
  for (const auto& edge : proof.restore_frontiers) {
    const auto& event = proof.events[edge.event];
    unsigned guaranteed = 0;
    for (const auto& transfer : proof.transfers)
      if (transfer.event == edge.event &&
          !ReachesWithoutRestore(flow, proof, event.allocation, edge.source,
                                 RestoreCommit(flow, transfer)))
        ++guaranteed;
    Check(guaranteed == edge.restored_slots);
  }
}
void CheckRestoreBypass(const ExceptionFlow& flow, const EnvironmentRenewal& proof,
                        std::uint64_t registers) {
  Check(proof.events.size() == 1 && proof.transfers.size() == 3);
  Check(proof.restore_frontiers.size() == 1);
  const auto complete = proof.restore_frontiers.front();
  Check(complete.successor.has_value() && complete.restored_slots == 3);
  const auto orbit = flow.nodes[complete.source.value].successors[*complete.successor];
  const auto first = RestoreCommit(flow, proof.transfers[0]);
  const auto second = RestoreCommit(flow, proof.transfers[1]);
  const auto before_second = proof.transfers[1].store;
  const auto prove = [&](const ExceptionFlow& changed) {

    const auto ssa = Take<ExceptionSsa>(
        ExceptionSsa::Build(changed, registers));
    auto result = Take<EnvironmentRenewal>(ProveEnvironmentRenewal(
        changed, ssa, EnvironmentRenewalResources::kExcluded));
    CheckFrontierCounts(changed, result);
    return result;
  };
  const auto normal_bypass = [&](ExceptionArc target) {
    auto changed = flow;
    auto& split = changed.nodes[first.value];
    Check(split.successor_count == 1);
    split.successors[0].kind = ExceptionArcKind::kFallthrough;
    split.successors[1] = {target.target, ExceptionArcKind::kTaken};
    split.successor_count = 2;
    return prove(changed);
  };
  // One edge skips all stores after the first, while another completes them.
  const auto early = normal_bypass(orbit);
  const EnvironmentRestoreFrontier incomplete{0, first, 1, 1};
  Check(std::find(early.restore_frontiers.begin(), early.restore_frontiers.end(),
                  incomplete) != early.restore_frontiers.end());
  Check(std::find(early.restore_frontiers.begin(), early.restore_frontiers.end(),
                  complete) != early.restore_frontiers.end());

  // Both paths leave at the same edge. Only one restores the middle slot.
  const auto joined = normal_bypass(flow.nodes[second.value].successors[0]);
  auto joined_exit = complete;
  joined_exit.restored_slots = 2;
  Check(joined.restore_frontiers.size() == 1 &&
        joined.restore_frontiers.front() == joined_exit);

  // Model an exceptional exit before the second restore's successful Commit.
  // Use the original protected loop handler so the edge retains its depth.
  auto exceptional = flow;
  const auto protected_branch = std::find_if(
      flow.nodes.begin(), flow.nodes.end(), [](const auto& node) {
        return node.exception && node.exception->target && node.successor_count == 2;
      });
  Check(protected_branch != flow.nodes.end());
  const auto catch_arc = std::find_if(
      protected_branch->successors.begin(),
      protected_branch->successors.begin() + protected_branch->successor_count,
      [](const auto& edge) { return edge.kind == ExceptionArcKind::kException; });
  Check(catch_arc != protected_branch->successors.begin() +
                         protected_branch->successor_count);
  auto& throwing = exceptional.nodes[before_second.value];
  Check(throwing.successor_count == 1);
  throwing.successor_count = 2;
  throwing.successors[1] = *catch_arc;
  throwing.exception = protected_branch->exception;
  throwing.exception->before = flow.instructions[throwing.instruction.value].pc;
  exceptional.instructions[throwing.instruction.value].effects.exceptional =
      throwing.exception->completion;
  const auto caught = prove(exceptional);
  const EnvironmentRestoreFrontier partial_throw{0, before_second, 1, 1};
  Check(std::find(caught.restore_frontiers.begin(), caught.restore_frontiers.end(),
                  partial_throw) != caught.restore_frontiers.end());
  Check(std::find(caught.restore_frontiers.begin(), caught.restore_frontiers.end(),
                  complete) != caught.restore_frontiers.end());
  // The same before-Commit exception can propagate even when the phase graph
  // has no explicit successor for it and does have a normal successor.
  throwing.successor_count = 1;
  throwing.exception->target.reset();
  const auto escaped = prove(exceptional);
  const EnvironmentRestoreFrontier partial_escape{0, before_second, {}, 1};
  Check(std::find(escaped.restore_frontiers.begin(), escaped.restore_frontiers.end(),
                  partial_escape) != escaped.restore_frontiers.end());
  Check(std::find(escaped.restore_frontiers.begin(), escaped.restore_frontiers.end(),
                  complete) != escaped.restore_frontiers.end());
}
abcd::source::OriginalFlow TransportInput(
    std::shared_ptr<const EnvironmentRenewalEvidence> owner) {
  using namespace abcd::source;
  const auto& raw = *owner->flow;
  const auto& ssa = *owner->ssa;
  OriginalFlow source;
  source.environment_renewal = std::move(owner);
  source.operations.resize(raw.instructions.size());
  for (std::uint32_t i = 0; i < raw.instructions.size(); ++i) {
    const auto& insn = raw.instructions[i];
    const auto& effects = insn.effects;
    source.origins.push_back({{i}, insn.pc, insn.origin});
    auto& op = source.operations[i];
    op.origin = {i};
    op.normal = effects.normal;
    op.before_throw = effects.before_throw;
    op.exceptional = effects.exceptional;
    op.life = ValueLife::kLive;
  }
  // Represent the phased import boundary's stable raw value/phase IDs.
  // Production verifies the attached input against this original owner.
  for (std::uint32_t i = 0; i < raw.nodes.size(); ++i) {
    const auto& node = raw.nodes[i];
    const OpId site{node.instruction.value};
    source.phases.push_back({{i}, {site.value}, node.phase, site});
    auto& op = source.operations[site.value];
    if (node.phase != ExceptionPhase::kBefore) continue;
    op.block = {i};
    op.first_use = {static_cast<std::uint32_t>(source.uses.size())};
    for (const auto& read : ssa.Reads({i})) {
      source.uses.emplace_back(OperandUse{site, OperandRole::kStoredValue,
          ReadPurpose::kOperand, ValueId{read.value.value}, {},
          InputRead{{site.value}, read.ordinal}});
      ++op.use_count;
    }
  }
  for (const auto& value : ssa.Values()) {
    ValueDefinition definition{EntryDefinition{UnknownEntry{value.slot}},
                               ValueKinds::Language(), {}};
    if (const auto* at = std::get_if<InstructionValue>(&value.origin)) {
      const auto& phase = raw.nodes[at->instruction.value];
      if (phase.phase == ExceptionPhase::kCommit) {
        const OpId op{phase.instruction.value};
        definition.origin = OpResult{op, WorkBlockId{at->instruction.value}};
        source.operations[op.value].result =
            ValueId{static_cast<std::uint32_t>(source.values.size())};
      } else definition.origin = CatchDefinition{{at->instruction.value}};
    } else if (const auto* phi = std::get_if<PhiValue>(&value.origin)) {
      definition.origin = PhiDefinition{{phi->block.value}};
    }
    source.values.push_back(std::move(definition));
  }
  return source;
}
ValueProgram WorkingTransportInput(const abcd::source::OriginalFlow& retained) {
  ValueProgram graph;
  graph.environment_renewal = retained.environment_renewal;
  graph.values.assign(retained.values.begin(), retained.values.end());
  for (const auto& use : retained.uses) graph.uses.push_back(use.Expand());
  graph.phases.assign(retained.phases.begin(), retained.phases.end());
  graph.origins.assign(retained.origins.begin(), retained.origins.end());
  const auto& raw = *graph.environment_renewal->flow;
  for (std::uint32_t i = 0; i < retained.operations.size(); ++i) {
    const auto& original = retained.operations[i];
    const auto& raw_op = raw.instructions[i].operation;
    ValueOperation op = ValueNop{};
    if (const auto* read = std::get_if<LexicalLoad>(&raw_op))
      op = ValueLexicalLoad{read->address};
    if (const auto* write = std::get_if<LexicalStore>(&raw_op))
      op = ValueLexicalStore{write->address};
    graph.ops.push_back({op, original.block, 0, original.first_use,
        original.use_count, original.result, original.normal, original.before_throw,
        original.exceptional, original.origin, original.life});
    graph.input.sites.emplace_back(OpId{i});
  }
  for (std::uint32_t i = 0; i < graph.values.size(); ++i)
    graph.input.values.push_back({i});
  for (std::uint32_t i = 0; i < raw.nodes.size(); ++i) {
    const auto& node = raw.nodes[i];
    graph.blocks.push_back({{}, 0, {static_cast<std::uint32_t>(graph.edges.size())},
                            node.successor_count});
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      const auto& edge = node.successors[e];
      const auto kind = edge.kind == ExceptionArcKind::kException ?
          FlowEdgeKind::kException : FlowEdgeKind::kFallthrough;
      graph.edges.push_back({{i}, {edge.target.value}, kind, e});
    }
  }
  return graph;
}
void CheckCarryPlacement(const ExceptionFlow& flow,
                         const EnvironmentRenewal& proof,
                         const abc::FrameLayout& frame,
                         bool effectful_update = false) {
  using namespace abcd::source;
  const auto family = proof.carries.front().family;
  const auto evidence = [&](const ExceptionFlow& raw) {

    auto ssa = Take<ExceptionSsa>(ExceptionSsa::Build(raw, frame.registers));
    auto renewed = Take<EnvironmentRenewal>(ProveEnvironmentRenewal(
        raw, ssa, EnvironmentRenewalResources::kExcluded));
    return std::make_shared<EnvironmentRenewalEvidence>(EnvironmentRenewalEvidence{
        std::make_shared<ExceptionFlow>(raw),
        std::make_shared<ExceptionSsa>(std::move(ssa)), std::move(renewed)});
  };
  const auto original = evidence(flow);
  std::optional<CarryLoopPlacement> placement;
  for (const auto& candidate : proof.tokens) {
    if (candidate.kind != EnvironmentTokenKind::kPhi) continue;
    auto selected = ProveCarryLoopPlacement(*original, family, {candidate.site});
    if (auto* ok = std::get_if<CarryLoopPlacement>(&selected)) {
      Check(!placement || placement->header == ok->header);
      placement = std::move(*ok);
    }
  }
  Check(placement && placement->first_allocations.size() == 1 &&
        placement->restores.size() == 1 && placement->entries.size() == 2);
  const auto header = placement->header;
  Check(placement->transfers.size() == proof.carries.size());
  Check(std::count_if(placement->entries.begin(), placement->entries.end(),
        [](const auto& entry) { return entry.kind == CarryEntryKind::kInitial; }) == 1);
  Check(std::count_if(placement->entries.begin(), placement->entries.end(),
        [](const auto& entry) { return entry.kind == CarryEntryKind::kRestored; }) == 1);
  auto correspondence = TransportInput(original);
  FunctionTree tree{};
  tree.origins.emplace_back(LoopOrigin{{header.value}});
  tree.statements.push_back({LoopStmt{{1}}, {0}});
  tree.statements.push_back({BlockStmt{}, {0}});
  const auto received = Take<CarryWorkingTransport>(
      BindCarryLoopTransport(tree, correspondence, {0}, *placement));
  const auto& t = placement->transfers.front();
  const auto& working = received.transfers.front();
  const auto& raw = proof.transfers[t.raw_transfer];
  Check(t.snapshot_before == raw.read && t.restore_before == raw.store &&
        t.restore_commit == RestoreCommit(flow, raw) && t.saved == raw.saved);
  Check(working.snapshot == ValueId{t.snapshot.value} &&
        working.saved == ValueId{raw.saved.value} &&
        working.restore_commit == WorkBlockId{t.restore_commit.value});
  auto projection = WorkingTransportInput(correspondence);
  const auto scheduled = Take<CarryWorkingTransport>(
      BindCarryWorkingTransport(projection, *placement));
  Check(scheduled.transfers == received.transfers);
  auto& input_site = projection.input.sites[working.restore_op.value];
  input_site = working.snapshot_op;
  Check(std::get<CarryPlacementFailure>(
            BindCarryWorkingTransport(projection, *placement)).kind ==
        CarryPlacementError::kTransport);
  input_site = working.restore_op;
  auto& scheduled_store = projection.uses[working.restore_input.value];
  scheduled_store.operand = SpecialValue::kUndefined;
  Check(std::get<CarryPlacementFailure>(
            BindCarryWorkingTransport(projection, *placement)).kind ==
        CarryPlacementError::kTransport);
  scheduled_store.operand = working.saved;
  ++scheduled_store.input->ordinal;
  Check(std::get<CarryPlacementFailure>(
            BindCarryWorkingTransport(projection, *placement)).kind ==
        CarryPlacementError::kTransport);
  auto wrong = *placement;
  wrong.entries.front().kind = CarryEntryKind::kEither;
  Check(std::get<CarryPlacementFailure>(
            VerifyCarryLoopPlacement(tree, correspondence, {0}, wrong)).kind ==
        CarryPlacementError::kOwner);
  wrong = *placement;
  wrong.transfers.front().snapshot_commit = t.restore_commit;
  Check(std::get<CarryPlacementFailure>(
            VerifyCarryLoopPlacement(tree, correspondence, {0}, wrong)).kind ==
        CarryPlacementError::kTransport);
  wrong = *placement;
  wrong.transfers.front().saved = {static_cast<std::uint32_t>(correspondence.values.size())};
  Check(std::get<CarryPlacementFailure>(
            VerifyCarryLoopPlacement(tree, correspondence, {0}, wrong)).kind ==
        CarryPlacementError::kTransport);
  auto& store = correspondence.uses[working.restore_input.value];
  store.operand = ValueId{static_cast<std::uint32_t>(correspondence.values.size())};
  Check(std::get<CarryPlacementFailure>(
            VerifyCarryLoopPlacement(tree, correspondence, {0}, *placement)).kind ==
        CarryPlacementError::kTransport);
  if (working.snapshot != working.saved) {
    store.operand = working.snapshot;
    Check(std::get<CarryPlacementFailure>(
              VerifyCarryLoopPlacement(tree, correspondence, {0}, *placement)).kind ==
          CarryPlacementError::kTransport);
  }
  store.operand = working.saved;
  const auto saved_origin = correspondence.values[working.saved.value].origin;
  correspondence.values[working.saved.value].origin = PhiDefinition{{header.value}};
  Check(std::get<CarryPlacementFailure>(
            VerifyCarryLoopPlacement(tree, correspondence, {0}, *placement)).kind ==
        CarryPlacementError::kTransport);
  correspondence.values[working.saved.value].origin = saved_origin;
  auto& tree_origin = std::get<LoopOrigin>(tree.origins.front());
  tree_origin.header = {static_cast<std::uint32_t>(correspondence.phases.size())};
  Check(std::get<CarryPlacementFailure>(
            VerifyCarryLoopPlacement(tree, correspondence, {0}, *placement)).kind ==
        CarryPlacementError::kOwner);
  tree_origin.header = {header.value};

  // Keep the original phase IDs while renumbering the working blocks.
  const auto reindex = [&](WorkBlockId block) {
    return WorkBlockId{static_cast<std::uint32_t>(correspondence.phases.size() - 1) -
                       block.value};
  };
  tree_origin.header = reindex(tree_origin.header);
  std::reverse(correspondence.phases.begin(), correspondence.phases.end());
  for (auto& op : correspondence.operations) op.block = reindex(op.block);
  for (auto& value : correspondence.values) {
    if (auto* result = std::get_if<OpResult>(&value.origin); result && result->commit)
      result->commit = reindex(*result->commit);
    if (auto* phi = std::get_if<PhiDefinition>(&value.origin)) phi->block = reindex(phi->block);
    if (auto* caught = std::get_if<CatchDefinition>(&value.origin)) caught->block = reindex(caught->block);
  }
  const auto reordered = Take<CarryWorkingTransport>(
      BindCarryLoopTransport(tree, correspondence, {0}, *placement));
  Check(reordered.transfers.front().snapshot_commit == reindex(working.snapshot_commit) &&
        reordered.transfers.front().restore_commit == reindex(working.restore_commit) &&
        reordered.transfers.front().restore_input == working.restore_input);

  const auto restore = proof.restore_frontiers[placement->restores.front()];
  Check(restore.successor.has_value());
  const auto normal = flow.nodes[restore.source.value].successors[*restore.successor].target;
  if (effectful_update) {
    // The exact snapshot and saved write precede the user callback in the
    // update, even when that callback invokes an old writer.
    auto at = normal;
    bool called = false;
    while (at != header) {
      const auto& current = flow.nodes[at.value];
      const auto& op = flow.instructions[current.instruction.value].operation;
      called |= current.phase == ExceptionPhase::kBefore &&
                std::holds_alternative<ReceiverCall>(op);
      Check(current.successor_count && current.successors[0].kind != ExceptionArcKind::kException);
      at = current.successors[0].target;
    }
    Check(called);
    return;
  }
  const auto append = [&](ExceptionFlow& raw, ExceptionNodeId source, std::uint8_t ordinal,
                          SemanticOperation op, SemanticEffects effects) {
    auto instruction = raw.instructions.back();
    instruction.operation = std::move(op);
    instruction.effects = effects;
    ++instruction.pc.value;
    const InstructionId site{static_cast<std::uint32_t>(raw.instructions.size())};
    raw.instructions.push_back(std::move(instruction));
    const auto prior_target = raw.nodes[source.value].successors[ordinal].target;
    const ExceptionNodeId before{static_cast<std::uint32_t>(raw.nodes.size())};
    ExceptionNode read{site, ExceptionPhase::kBefore};
    read.successor_count = 1;
    read.successors[0] = {{before.value + 1}, ExceptionArcKind::kNormal};
    ExceptionNode commit{site, ExceptionPhase::kCommit};
    commit.successor_count = 1;
    commit.successors[0] = {prior_target, ExceptionArcKind::kFallthrough};
    raw.nodes[source.value].successors[ordinal].target = before;
    raw.nodes.push_back(read);
    raw.nodes.push_back(commit);
    return before;
  };
  auto merged = flow;
  const auto first_entry = placement->entries[0].edge;
  const auto restored_entry = placement->entries[1].edge;
  const auto combine = append(merged, first_entry.source, first_entry.successor, NoOperation{}, {});
  merged.nodes[restored_entry.source.value].successors[restored_entry.successor].target = combine;
  const auto merged_placement = Take<CarryLoopPlacement>(
      ProveCarryLoopPlacement(*evidence(merged), family, header));
  Check(merged_placement.entries.size() == 1 &&
        merged_placement.entries.front().kind == CarryEntryKind::kEither);

  const auto expect_observer = [&](ExceptionFlow changed, ExceptionNodeId source,
                                   std::uint8_t ordinal, SemanticOperation op,
                                   SemanticEffects effects) {
    const auto found = append(changed, source, ordinal, std::move(op), effects);
    const auto observed = ProveCarryLoopPlacement(*evidence(changed), family, header);
    const auto failure = std::get<CarryPlacementFailure>(observed);
    Check(failure.kind == CarryPlacementError::kObservation && failure.phase == found);
  };
  const auto slot = proof.carries.front().slot;
  const auto expect_pending = [&](ExceptionFlow changed, ExceptionNodeId source,
                                  std::uint8_t ordinal, SemanticOperation op,
                                  SemanticEffects effects) {
    const auto found = append(changed, source, ordinal, std::move(op), effects);
    const auto changed_evidence = evidence(changed);
    auto verified = Take<CarryLoopPlacement>(ProveCarryLoopPlacement(*changed_evidence, family, header));
    Check(std::binary_search(verified.pending_accesses.begin(), verified.pending_accesses.end(),
                            CarryPendingAccess{found, slot}));
    auto rebound = TransportInput(changed_evidence);
    tree_origin.header = {header.value};
    Take<CarryWorkingTransport>(BindCarryLoopTransport(tree, rebound, {0}, verified));
    verified.pending_accesses.erase(std::lower_bound(verified.pending_accesses.begin(),
        verified.pending_accesses.end(), CarryPendingAccess{found, slot}));
    Check(std::get<CarryPlacementFailure>(
              BindCarryLoopTransport(tree, rebound, {0}, verified)).kind == CarryPlacementError::kOwner);
  };
  SemanticEffects lex_read;
  lex_read.normal = LanguageEffect::kLexicalRead | LanguageEffect::kEnvironmentRead;
  lex_read.normal_registers.write = Accumulator{};
  expect_pending(flow, restore.source, *restore.successor,
                  LexicalLoad{{{0}, {slot}}}, lex_read);
  const auto first = placement->first_allocations.front();
  Check(flow.nodes[first.value].successor_count == 1);
  expect_pending(flow, first, 0, LexicalLoad{{{0}, {slot}}}, lex_read);
  SemanticEffects lex_write;
  lex_write.normal = LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead;
  const abc::RegisterId argument{frame.locals + 3};
  lex_write.normal_registers.reads[0] = argument;
  lex_write.normal_registers.read_count = 1;
  expect_pending(flow, restore.source, *restore.successor,
                  LexicalStore{{{0}, {slot}}, argument}, lex_write);
  const auto& witness = flow.instructions[
      flow.nodes[proof.carries.front().reset_witness.value].instruction.value];
  expect_observer(flow, restore.source, *restore.successor,
                  witness.operation, witness.effects);
  // A closure before installation may reference an outer binding, never
  // the pending slot. Test both orders of collecting its capture demands.
  {
    auto changed = flow;
    const auto at = append(changed, restore.source, *restore.successor,
                           witness.operation, witness.effects);
    const auto owner = evidence(changed);
    auto graph = WorkingTransportInput(TransportInput(owner));
    const auto site = changed.nodes[at.value].instruction.value;
    const auto& fn = std::get<FunctionCreation>(witness.operation);
    graph.ops[site].operation = ValueFunctionCreation{
        fn.kind, fn.method, fn.length.value, fn.home_object, fn.cache_slot};
    std::vector<CarryCaptureUse> uses(graph.ops.size());
    const CarryCreationInput input{graph, uses};
    const auto place = [&] { return ProveCarryLoopPlacement(*owner, family, header, &input); };
    const auto reject = [&] {
      const auto failure = std::get<CarryPlacementFailure>(place());
      Check(failure.kind == CarryPlacementError::kObservation && failure.phase == at);
    };
    reject();
    uses[site].Include(false);
    Check(std::holds_alternative<CarryLoopPlacement>(place()));
    uses[site].Include(true);
    reject();
    uses[site] = {};
    uses[site].Include(true);
    uses[site].Include(false);
    reject();
    uses[site] = {};
    uses[site].Include(false);
    graph.phases[at.value].operation.reset();
    reject();
    graph.phases[at.value].operation = OpId{site};
    ++std::get<ValueFunctionCreation>(graph.ops[site].operation).method.value;
    reject();
    Check(std::get<CarryPlacementFailure>(ProveCarryLoopPlacement(
        *original, family, header, &input)).kind == CarryPlacementError::kInput);
  }
  {
    auto changed = flow;
    const BufferedArrayCreation array{{9}, 2};
    const auto at = append(changed, first, 0, array, {});
    const auto owner = evidence(changed);
    auto graph = WorkingTransportInput(TransportInput(owner));
    const auto site = changed.nodes[at.value].instruction.value;
    graph.ops[site].operation = ValueArrayAllocation{array.literal};
    const CarryCreationInput input{graph, {}};
    Check(std::get<CarryPlacementFailure>(
        ProveCarryLoopPlacement(*owner, family, header)).kind == CarryPlacementError::kObservation);
    Check(std::holds_alternative<CarryLoopPlacement>(
        ProveCarryLoopPlacement(*owner, family, header, &input)));
    ++std::get<ValueArrayAllocation>(graph.ops[site].operation).literal->value;
    Check(std::get<CarryPlacementFailure>(
        ProveCarryLoopPlacement(*owner, family, header, &input)).kind == CarryPlacementError::kObservation);
  }

  auto split = flow;
  append(split, restore.source, *restore.successor, NoOperation{}, {});
  // The enclosing environment is a separate lexical owner.
  append(split, restore.source, *restore.successor, LexicalLoad{{{1}, {0}}}, lex_read);
  Check(std::holds_alternative<CarryLoopPlacement>(
      ProveCarryLoopPlacement(*evidence(split), family, header)));

  // The update's exceptional arm starts in the renewed generation, but
  // installed paths also reach the handler. An unobserving handler works;
  // one lexical access there cannot have a single statically chosen binding.
  auto at = normal;
  std::optional<ExceptionNodeId> handler;
  while (at != header && !handler) {
    const auto& current = flow.nodes[at.value];
    Check(current.successor_count > 0 && current.successor_count <= 2);
    for (std::uint8_t e = 0; e < current.successor_count; ++e)
      if (current.successors[e].kind == ExceptionArcKind::kException)
        handler = current.successors[e].target;
    if (!handler) at = current.successors[0].target;
  }
  Check(handler.has_value() && flow.nodes[handler->value].successor_count == 1);
  auto mixed = flow;
  append(mixed, *handler, 0, LexicalLoad{{{0}, {slot}}}, lex_read);
  const auto mixed_placement = ProveCarryLoopPlacement(*evidence(mixed), family, header);
  Check(std::get<CarryPlacementFailure>(mixed_placement).kind == CarryPlacementError::kActivation);

  // A continue can enter the same original loop with its old environment.
  // No fresh activation can be synthesized for an unqualified backedge.
  auto bypass = flow;
  const auto departed = proof.events.front().pop;
  const auto raw_pop = flow.nodes[departed.value].instruction;
  const auto before_pop = static_cast<std::uint32_t>(std::find_if(
      flow.nodes.begin(), flow.nodes.end(), [&](const auto& phase) {
        return phase.instruction == raw_pop && phase.phase == ExceptionPhase::kBefore;
      }) - flow.nodes.begin());
  Check(before_pop < bypass.nodes.size() &&
        bypass.nodes[before_pop].successor_count == 1);
  // Split before departure, before any restoration can occur on this path.
  bypass.nodes[before_pop].successors[1] = {header, ExceptionArcKind::kTaken};
  bypass.nodes[before_pop].successor_count = 2;
  const auto uncovered = ProveCarryLoopPlacement(*evidence(bypass), family, header);
  Check(std::get<CarryPlacementFailure>(uncovered).kind == CarryPlacementError::kActivation);
}
void CheckObservableCarry(const std::filesystem::path& path,
                          bool effectful_update = false) {
  auto file =
      Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = Take<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index =
      Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  unsigned matches = 0;
  for (const auto& method : index.methods) {
    if (!method.code) continue;
    const auto call = Take<abc::CallType>(
        abc::ReadCallType(*file, header, index, method.annotations));
    const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(
        method.code->registers, method.code->arguments,
        abc::DecodeCallFlags(call.value)));
    const auto body = Take<abc::MethodBody>(
        abc::DecodeMethodBody(*file, header.profile, *method.code));
    if (body.tries.empty()) continue;
    auto flow = Take<ExceptionFlow>(BuildExceptionFlow(
        body, header.profile, frame.registers, {}, &frame));
    const auto legacy = AnalyzeExceptionEnvironments(flow);
    Check(std::get<EnvironmentFlowFailure>(legacy).kind ==
          EnvironmentFlowError::kAmbiguousJoin);

    auto ssa =
        Take<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
    auto proof = Take<EnvironmentRenewal>(ProveEnvironmentRenewal(
        flow, ssa, EnvironmentRenewalResources::kExcluded));
    ++matches;
    if (effectful_update) {
      CheckCarryPlacement(flow, proof, frame, true);
      Check(std::get<EnvironmentRenewalFailure>(
                ProjectRenewedEnvironments(flow, ssa, proof)).kind ==
            EnvironmentRenewalError::kSourceScope);
      continue;
    }
    Check(proof.resets.size() == 2 && proof.carries.size() == 1);
    CheckFrontierCounts(flow, proof);
    CheckRestoreBypass(flow, proof, frame.registers);
    CheckCarryPlacement(flow, proof, frame);
    const auto carry = proof.carries.front();
    Check(carry.slot == 1);
    const auto& witness = flow.nodes[carry.reset_witness.value];
    Check(witness.phase == ExceptionPhase::kBefore);
    Check(std::holds_alternative<FunctionCreation>(
        flow.instructions[witness.instruction.value].operation));
    const auto found = std::find_if(
        proof.transfers.begin(), proof.transfers.end(),
        [&](const auto& transfer) {
          return proof.events[transfer.event].old_environment == carry.family &&
                 transfer.old_slot == carry.slot;
        });
    Check(found != proof.transfers.end() && found->new_slot == carry.slot);
    Check(std::holds_alternative<std::uint64_t>(
        VerifyEnvironmentRenewal(flow, ssa, proof)));
    auto projected = ProjectRenewedEnvironments(flow, ssa, proof);
    const auto refused = std::get<EnvironmentRenewalFailure>(projected);
    Check(refused.kind == EnvironmentRenewalError::kSourceScope);
    Check(refused.pc == flow.instructions[witness.instruction.value].pc);
    auto wrong = proof;
    --wrong.restore_frontiers.front().restored_slots;
    Check(std::get<EnvironmentRenewalFailure>(
              VerifyEnvironmentRenewal(flow, ssa, wrong)).kind ==
          EnvironmentRenewalError::kCoverage);
    wrong = proof;
    wrong.restore_frontiers.clear();
    Check(std::get<EnvironmentRenewalFailure>(
              VerifyEnvironmentRenewal(flow, ssa, wrong)).kind ==
          EnvironmentRenewalError::kCoverage);
    wrong = proof;
    wrong.carries.clear();
    Check(std::get<EnvironmentRenewalFailure>(
              ProjectRenewedEnvironments(flow, ssa, wrong)).kind ==
          EnvironmentRenewalError::kCoverage);
    wrong = proof;
    wrong.carries.front().reset_witness = found->read;
    Check(std::holds_alternative<EnvironmentRenewalFailure>(
        VerifyEnvironmentRenewal(flow, ssa, wrong)));
    const EnvironmentRenewalEvidence evidence{
        std::make_shared<ExceptionFlow>(std::move(flow)),
        std::make_shared<ExceptionSsa>(std::move(ssa)), std::move(proof)};
    Check(std::get<EnvironmentRenewalFailure>(
              VerifyEnvironmentRenewalEvidence(evidence)).kind ==
          EnvironmentRenewalError::kSourceScope);
  }
  Check(matches == 1);
}
void CheckParentReceiverEvidence() {
  using Op = abc::Opcode;
  const auto b = [](Op op) { return static_cast<std::uint8_t>(op); };
  for (const auto key : {3u, 7u}) {
    for (const auto access : {Op::kLDLEXVAR_IMM4_IMM4, Op::kSTLEXVAR_IMM4_IMM4}) {
      const auto body = test::Body({
          b(Op::kNEWLEXENV_IMM8), 2, b(Op::kLDA_V8), 1, b(Op::kSTLEXVAR_IMM4_IMM4), 0x10,
          b(Op::kNEWLEXENV_IMM8), 1, b(Op::kLDUNDEFINED), b(Op::kSTLEXVAR_IMM4_IMM4), 0,
          b(Op::kLDA_V8), 0, b(Op::kJEQZ_IMM8), 27,
          b(Op::kLDLEXVAR_IMM4_IMM4), 0x11, b(Op::kLDOBJBYNAME_IMM8_ID16), 1, 3, 0,
          b(access), 0x10, b(Op::kLDOBJBYNAME_IMM8_ID16), 2, static_cast<std::uint8_t>(key), 0,
          b(Op::kLDLEXVAR_IMM4_IMM4), 0, b(Op::kSTA_V8), 2, b(Op::kPOPLEXENV),
          b(Op::kNEWLEXENV_IMM8), 1, b(Op::kLDA_V8), 2, b(Op::kSTLEXVAR_IMM4_IMM4), 0,
          b(Op::kJMP_IMM8), 229, b(Op::kPOPLEXENV), b(Op::kPOPLEXENV), b(Op::kRETURNUNDEFINED)});
      const auto flow = Take<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1206, 3));
      const auto ssa = Take<ExceptionSsa>(ExceptionSsa::Build(flow, 3));
      const auto failure = Take<EnvironmentRenewalFailure>(
          ProveEnvironmentRenewal(flow, ssa, EnvironmentRenewalResources::kExcluded));
      Check(failure.kind == EnvironmentRenewalError::kSlotMap && failure.pc.value == 21);
      if (access == Op::kLDLEXVAR_IMM4_IMM4 && key == 3)
        Check(failure.parent_receivers == std::vector<abc::CodeOffset>{{21}});
      else Check(failure.parent_receivers.empty());
    }
  }
}
}  // namespace
int main(int argc, char** argv) {
  CheckParentReceiverEvidence();
  const auto path = argc > 1 ? argv[1] : ABCD_ENVIRONMENT_RENEWAL_FIXTURE;
  auto file =
      Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  auto header = Take<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  auto index = Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  unsigned admitted = 0, refused = 0;
  for (const auto& m : index.methods)
    if (m.code && (argc < 3 || m.offset.value == std::stoul(argv[2]))) {
      const auto call = Take<abc::CallType>(
          abc::ReadCallType(*file, header, index, m.annotations));
      auto frame = Take<abc::FrameLayout>(
          abc::BuildFrameLayout(m.code->registers, m.code->arguments,
                                abc::DecodeCallFlags(call.value)));
      auto body = Take<abc::MethodBody>(
          abc::DecodeMethodBody(*file, header.profile, *m.code));
      std::vector<abc::CodeOffset> origins;
      std::vector<AwaitSite> awaits;
      auto normalized = source::ProveAsyncCompletion(
          body, frame, &origins, &awaits, header.profile,
          source::ResourceFailureScope::kExcluded);
      if (auto* b = std::get_if<abc::MethodBody>(&normalized))
        body = std::move(*b);
      else
        continue;
      auto flow = Take<ExceptionFlow>(BuildExceptionFlow(
          body, header.profile, frame.registers, awaits, &frame));

      auto ssa =
          Take<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
      auto legacy = AnalyzeExceptionEnvironments(flow);
      if (std::holds_alternative<EnvironmentFlow>(legacy)) continue;
      Check(std::get<EnvironmentFlowFailure>(legacy).kind ==
            EnvironmentFlowError::kAmbiguousJoin);
      auto proof = ProveEnvironmentRenewal(
          flow, ssa, EnvironmentRenewalResources::kExcluded);
      if (auto* error = std::get_if<EnvironmentRenewalFailure>(&proof)) {
        std::cout << "method=" << m.offset.value
                  << " refusal=" << unsigned(error->kind)
                  << " pc=" << error->pc.value << '\n';
        ++refused;
        continue;
      }
      ++admitted;
      auto& p = std::get<EnvironmentRenewal>(proof);
      std::cout << "method=" << m.offset.value << " events=" << p.events.size()
                << " transfers=" << p.transfers.size()
                << " resets=" << p.resets.size()
                << " flow_phases=" << flow.nodes.size()
                << " frame_phases=" << p.current.size()
                << " token_inputs=" << p.inputs.size() << '\n';
      Check(std::holds_alternative<std::uint64_t>(
          VerifyEnvironmentRenewal(flow, ssa, p)));
      Check(std::holds_alternative<EnvironmentFlow>(
          ProjectRenewedEnvironments(flow, ssa, p)));
      Check(std::holds_alternative<EnvironmentRenewalFailure>(
          ProveEnvironmentRenewal(flow, ssa,
                                  EnvironmentRenewalResources::kObservable)));
      const auto rejects = [&](const EnvironmentRenewal& wrong,
                               EnvironmentRenewalError expected) {
        const auto checked = VerifyEnvironmentRenewal(flow, ssa, wrong);
        Check(std::holds_alternative<EnvironmentRenewalFailure>(checked));
        Check(std::get<EnvironmentRenewalFailure>(checked).kind == expected);
      };
      auto wrong = p;
      wrong.coverage.clear();
      rejects(wrong, EnvironmentRenewalError::kCoverage);
      wrong = p;
      ++wrong.transfers[0].new_slot;
      rejects(wrong, EnvironmentRenewalError::kSlotMap);
      wrong = p;
      ++wrong.transfers[0].saved.value;
      rejects(wrong, EnvironmentRenewalError::kCopyValue);
      wrong = p;
      ++wrong.inputs[0].edge.source.value;
      rejects(wrong, EnvironmentRenewalError::kActivation);
      wrong = p;
      wrong.definitions[0].parent = CapturedDepth{1};
      rejects(wrong, EnvironmentRenewalError::kParent);
      wrong = p;
      ++wrong.events[0].old_token.value;
      rejects(wrong, EnvironmentRenewalError::kActivation);
      wrong = p;
      ++wrong.resets[0].initializer.value;
      rejects(wrong, EnvironmentRenewalError::kInitialization);
      wrong = p;
      for (std::uint32_t n = 0; n < flow.nodes.size(); ++n)
        if (flow.nodes[n].phase == ExceptionPhase::kBefore &&
            std::holds_alternative<FunctionCreation>(
                flow.instructions[flow.nodes[n].instruction.value].operation) &&
            wrong.current[n]) {
          ++wrong.current[n]->value;
          break;
        }
      rejects(wrong, EnvironmentRenewalError::kActivation);
      wrong = p;
      ++wrong.transfers[0].store.value;
      rejects(wrong, EnvironmentRenewalError::kActivation);
      const auto prove = [&](const ExceptionFlow& changed,
                             std::uint64_t registers = 0) {

        auto other = Take<ExceptionSsa>(ExceptionSsa::Build(
            changed, registers ? registers : frame.registers));
        return ProveEnvironmentRenewal(changed, other,
                                       EnvironmentRenewalResources::kExcluded);
      };
      // Mutate owned semantic bodies; no fixture/input ABC is ever modified.
      if (p.definitions[p.events[0].new_environment.value].allocation.slots >
          1) {
        auto changed = flow;
        auto& op = std::get<LexicalStore>(
            changed
                .instructions[changed.nodes[p.transfers[0].store.value]
                                  .instruction.value]
                .operation);
        op.address.slot.value = static_cast<std::uint16_t>(
            (op.address.slot.value + 1) %
            p.definitions[p.events[0].new_environment.value].allocation.slots);
        auto broken = prove(changed);
        Check(std::holds_alternative<EnvironmentRenewalFailure>(broken));
        Check(std::get<EnvironmentRenewalFailure>(broken).kind ==
              EnvironmentRenewalError::kSlotMap);
        changed = flow;
        for (auto& instruction : changed.instructions) {
          LexicalAddress* address = nullptr;
          if (auto* load = std::get_if<LexicalLoad>(&instruction.operation))
            address = &load->address;
          if (auto* store = std::get_if<LexicalStore>(&instruction.operation))
            address = &store->address;
          if (address && address->depth.value == 0 && address->slot.value < 2)
            address->slot.value = 1 - address->slot.value;
        }
        Check(std::holds_alternative<EnvironmentRenewal>(prove(changed)));
      }
      const auto insert = [&](SemanticOperation operation,
                              SemanticEffects effects) {
        auto changed = flow;
        const auto pop = p.events[0].pop.value;
        Check(changed.nodes[pop].successor_count == 1);
        const auto target = changed.nodes[pop].successors[0].target;
        const auto instruction = InstructionId{
            static_cast<std::uint32_t>(changed.instructions.size())};
        auto item = changed.instructions.back();
        item.pc.value += 1;
        item.operation = std::move(operation);
        item.effects = effects;
        changed.instructions.push_back(std::move(item));
        const auto before =
            ExceptionNodeId{static_cast<std::uint32_t>(changed.nodes.size())};
        auto before_node = changed.nodes[pop];
        before_node.instruction = instruction;
        before_node.phase = ExceptionPhase::kBefore;
        before_node.exception.reset();
        before_node.successor_count = 1;
        before_node.successors[0] = {ExceptionNodeId{before.value + 1},
                                     ExceptionArcKind::kNormal};
        auto commit_node = before_node;
        commit_node.phase = ExceptionPhase::kCommit;
        commit_node.successors[0] = {target, ExceptionArcKind::kNormal};
        changed.nodes.push_back(before_node);
        changed.nodes.push_back(commit_node);
        changed.nodes[pop].successors[0].target = before;
        return changed;
      };
      Check(std::holds_alternative<EnvironmentRenewal>(
          prove(insert(NoOperation{}, {}))));
      auto repeated = insert(NoOperation{}, {});
      const auto branch = static_cast<std::uint32_t>(repeated.nodes.size() - 1);
      auto initializer = p.resets[0].initializer;
      const auto instruction = flow.nodes[initializer.value].instruction;
      for (std::uint32_t n = 0; n < flow.nodes.size(); ++n)
        if (flow.nodes[n].instruction == instruction &&
            flow.nodes[n].phase == ExceptionPhase::kBefore) {
          initializer = {n};
          break;
        }
      // Put the branch BEFORE departure: both successors retain the same
      // physical environment, and one revisits initialization without reset.
      const auto pop = p.events[0].pop;
      const auto pop_instruction = flow.nodes[pop.value].instruction;
      ExceptionNodeId pop_before{};
      for (std::uint32_t n = 0; n < flow.nodes.size(); ++n)
        if (flow.nodes[n].instruction == pop_instruction &&
            flow.nodes[n].phase == ExceptionPhase::kBefore) {
          pop_before = {n};
          break;
        }
      const auto appended = ExceptionNodeId{branch - 1};
      repeated.nodes[pop.value].successors[0] =
          repeated.nodes[branch].successors[0];
      repeated.nodes[pop_before.value].successors[0].target = appended;
      repeated.nodes[branch].successors[0] = {pop,
                                              ExceptionArcKind::kFallthrough};
      repeated.nodes[branch].successor_count = 2;
      repeated.nodes[branch].successors[1] = {initializer,
                                              ExceptionArcKind::kTaken};
      // Jumping directly to the old store also supplies the accumulator
      // from the frame snapshot on one path. That merged transport cannot
      // write a source binding. Re-run the store with an independent value.
      Check(std::get<EnvironmentRenewalFailure>(prove(repeated)).kind == EnvironmentRenewalError::kCoverage);
      auto fresh = repeated.instructions.back();
      ++fresh.pc.value;
      fresh.operation = ScalarAssignment{Accumulator{}, ScalarValue{IntegerLiteral{0}}};
      fresh.effects.normal_registers.write = Accumulator{};
      const InstructionId fresh_instruction{static_cast<std::uint32_t>(repeated.instructions.size())};
      repeated.instructions.push_back(fresh);
      const ExceptionNodeId fresh_before{static_cast<std::uint32_t>(repeated.nodes.size())};
      const ExceptionNodeId fresh_commit{fresh_before.value + 1};
      auto before = repeated.nodes[appended.value];
      auto commit = before;
      before.instruction = commit.instruction = fresh_instruction;
      commit.phase = ExceptionPhase::kCommit;
      before.successors[0].target = fresh_commit;
      commit.successors[0].target = initializer;
      repeated.nodes.push_back(before);
      repeated.nodes.push_back(commit);
      repeated.nodes[branch].successors[1].target = fresh_before;
      auto repetition = Take<EnvironmentRenewal>(prove(repeated));
      Check(std::any_of(repetition.carries.begin(), repetition.carries.end(),
                       [&](const auto& carry) {
        return carry.family == p.resets.front().family &&
               carry.slot == p.resets.front().slot;
      }));

      const auto transfer_store =
          flow.nodes[p.transfers[0].store.value].instruction.value;
      const auto supplied = ssa.Reads(p.transfers[0].store)[0].value;
      const auto producer =
          std::get<InstructionValue>(ssa.Values()[supplied.value].origin)
              .instruction.value;
      const auto& expression = std::get<ScalarValue>(
          std::get<ScalarAssignment>(
              flow.instructions[flow.nodes[producer].instruction.value]
                  .operation)
              .expression);
      const auto saved = std::visit(
          [](const auto& value) -> ScalarSlot {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, abc::RegisterId> ||
                          std::is_same_v<T, Accumulator>)
              return value;
            else {
              std::abort();
            }
          },
          expression);
      auto moved = insert(
          ScalarAssignment{
              abc::RegisterId{static_cast<std::uint32_t>(frame.registers)},
              std::visit([](auto slot) -> ScalarValue { return slot; }, saved)},
          {});
      auto& move = moved.instructions.back();
      move.effects.normal_registers.reads[0] = saved;
      move.effects.normal_registers.read_count = 1;
      move.effects.normal_registers.write =
          abc::RegisterId{static_cast<std::uint32_t>(frame.registers)};
      std::get<LexicalStore>(moved.instructions[transfer_store].operation)
          .value = abc::RegisterId{static_cast<std::uint32_t>(frame.registers)};
      moved.instructions[transfer_store].effects.normal_registers.reads[0] =
          abc::RegisterId{static_cast<std::uint32_t>(frame.registers)};
      Check(std::holds_alternative<EnvironmentRenewal>(
          prove(moved, frame.registers + 1)));
      auto overwritten =
          insert(ScalarAssignment{saved, ScalarValue{IntegerLiteral{123}}}, {});
      overwritten.instructions.back().effects.normal_registers.write = saved;
      auto refused_value = prove(overwritten);
      Check(std::holds_alternative<EnvironmentRenewalFailure>(refused_value));
      Check(std::get<EnvironmentRenewalFailure>(refused_value).kind ==
            EnvironmentRenewalError::kSlotMap);
      SemanticEffects interference;
      interference.normal =
          LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead;
      interference.normal_registers.reads[0] = Accumulator{};
      interference.normal_registers.read_count = 1;
      auto write =
          insert(LexicalStore{{{0}, {0}}, Accumulator{}}, interference);
      auto refused_write = prove(write);
      Check(std::holds_alternative<EnvironmentRenewalFailure>(refused_write));
      Check(std::get<EnvironmentRenewalFailure>(refused_write).kind ==
            EnvironmentRenewalError::kInterference);
    }
  if (argc == 1) {
    Check(admitted >= 1 && refused == 0);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kNone, 0, {},
                                   ResourceHandler::kAllocationOnly);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kNone, 0, {},
                                   ResourceHandler::kAllocationOnlyCopies);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kNone, 0, {},
                                   ResourceHandler::kSharedWithThrow);
    CheckFreshSeedAfterOuterBackedge();
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kConditional);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kObserveMixedPhi);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kCarriedConditional);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kCarriedObserveMixedPhi);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kAdditionalPop, 0, {1});
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kUnobserved);
    for (const auto count : {200U, 201U, 800U})
      CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kUnobserved, count);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kLexicalRead);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kAdditionalPop);
    CheckFreshSeedAfterOuterBackedge(ResetVariant::kAlwaysInitialize, ExceptionalSuffix::kLexicalRead, 0, {1});
    const auto fixtures = std::filesystem::path(path).parent_path();
    CheckObservableCarry(fixtures / "late-capture-O0.abc");
    CheckObservableCarry(fixtures / "late-capture-O2.abc");
    CheckObservableCarry(fixtures / "writable-update-O0.abc", true);
    CheckObservableCarry(fixtures / "writable-update-O2.abc", true);
  }
}

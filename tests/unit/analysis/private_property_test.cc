// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/private_property.h"
#include "abcd/analysis/environment_layout_projection.h"
#include "abcd/analysis/environment_renewal.h"
#include "abcd/analysis/environment_slot_writes.h"
#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/exception_ssa.h"
#include "abcd/analysis/exception_flow.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include "../../../src/analysis/capture_flow.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/analysis/value_edits.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace {
void Check(bool value) {
  if (!value) std::abort();
}
template <std::size_t N>
abcd::abc::DecodedInstruction Decode(const std::array<std::uint8_t, N>& bytes) {
  return std::get<abcd::abc::DecodedInstruction>(
      abcd::abc::DecodeInstruction(bytes, abcd::abc::ProfileId::kDynamic1301));
}
}  // namespace

int main() {
  using namespace abcd;
  using namespace analysis;
  const auto read = Decode(
      std::array<std::uint8_t, 6>{0xd8, 4, 0x34, 0x12, 0x78, 0x56});
  const auto loaded = std::get<PrivateLoad>(LiftPrivateProperty(read, 2));
  Check(loaded.name.inline_cache == 4 && loaded.name.level == 0x1234 &&
        loaded.name.slot == 0x5678);
  const auto store = Decode(
      std::array<std::uint8_t, 7>{0xd9, 4, 0x34, 0x12, 0x78, 0x56, 1});
  const auto stored = std::get<PrivateStore>(LiftPrivateProperty(store, 2));
  Check(stored.name.level == loaded.name.level && stored.object.value == 1);
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(store, 1)) ==
        PrivatePropertyError::kRegisterRange);
  const auto test = Decode(
      std::array<std::uint8_t, 6>{0xda, 4, 0x34, 0x12, 0x78, 0x56});
  Check(std::holds_alternative<PrivateHas>(LiftPrivateProperty(test, 2)));
  auto malformed = store;
  malformed.operands[3].kind = abc::OperandKind::kImmediate;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 2)) ==
        PrivatePropertyError::kMalformedInstruction);
  malformed = read;
  malformed.operands[1].raw_bits = 0x10000;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 2)) ==
        PrivatePropertyError::kMalformedInstruction);
  malformed = test;
  malformed.operand_count = 2;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 2)) ==
        PrivatePropertyError::kMalformedInstruction);
  const auto unrelated = Decode(std::array<std::uint8_t, 1>{0x64});
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(unrelated, 2)) ==
        PrivatePropertyError::kUnsupportedOpcode);

  const auto create = Decode(
      std::array<std::uint8_t, 6>{0xfb, 4, 3, 0, 0xcc, 0x0e});
  const auto creation = std::get<CreatePrivateNames>(LiftPrivateProperty(create, 0));
  Check(creation.fields == 3 && creation.methods.value == 3788);
  const auto effect = std::get<RegisterEffect>(LiftRegisterEffect(create, 0));
  Check(!effect.write && !effect.range && effect.read_count == 0);
  malformed = create;
  malformed.operands[1].kind = abc::OperandKind::kImmediate;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 0)) ==
        PrivatePropertyError::kMalformedInstruction);
  malformed = create;
  malformed.operands[0].raw_bits = 0x10000;
  Check(std::get<PrivatePropertyError>(LiftPrivateProperty(malformed, 0)) ==
        PrivatePropertyError::kMalformedInstruction);

  const auto define = Decode(
      std::array<std::uint8_t, 8>{0xfb, 5, 3, 0, 0, 2, 0, 1});
  for (const auto& instruction : {create, read, store, test, define}) {
    const auto result = LiftSemanticInstruction({{25}, instruction},
        abc::ProfileId::kDynamic1301, 2);
    const auto failure = std::get<SemanticFailure>(result);
    Check(failure.kind == SemanticError::kUnprovedPrivateName && failure.pc.value == 25);
    const auto observed = std::get<SemanticInstruction>(LiftSemanticInstruction(
        {{25}, instruction}, abc::ProfileId::kDynamic1301, 2, nullptr, PrivateNameUse::kObserve));
    Check(std::holds_alternative<PrivateNameOperation>(observed.operation));
    Check(ObservesCurrentEnvironment(observed.effects.normal));
    Check(observed.effects.exceptional == ExceptionalCompletion::kMayThrow);
    Check(observed.pc.value == 25);
    const auto expected = std::get<RegisterEffect>(LiftRegisterEffect(instruction, 2));
    const auto& registers = observed.effects.normal_registers;
    Check(registers.read_count == expected.read_count &&
          registers.write.has_value() == expected.write.has_value());
    if (expected.write)
      Check(std::holds_alternative<Accumulator>(*registers.write));
    for (std::size_t i = 0; i < expected.read_count; ++i) {
      const auto* expected_register = std::get_if<abc::RegisterId>(&expected.reads[i]);
      if (expected_register) Check(std::get<abc::RegisterId>(registers.reads[i]) == *expected_register);
      else Check(std::holds_alternative<Accumulator>(registers.reads[i]));
    }
  }

  const auto push = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kNEWLEXENV_IMM8), 4});
  const auto exit = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(
      abc::Opcode::kRETURNUNDEFINED)});
  const abc::CodeOffset creation_pc{push.size};
  const abc::CodeOffset exit_pc{static_cast<std::uint32_t>(creation_pc.value + create.size)};
  const abc::CodeOffset catch_pc{exit_pc.value + exit.size};
  const abc::MethodBody body{
      {{{}, push, {}}, {creation_pc, create, {}}, {exit_pc, exit, {}}, {catch_pc, exit, {}}},
      {{creation_pc, create.size, 0, 1}}, {{{}, catch_pc, exit.size}}};
  const auto generator = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kCREATEGENERATOROBJ_V8), 0});
  const auto suspend = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kSUSPENDGENERATOR_V8), 0});
  const abc::CodeOffset suspend_pc{generator.size};
  const abc::CodeOffset private_read_pc{suspend_pc.value + suspend.size};
  const abc::CodeOffset generator_exit{private_read_pc.value + read.size};
  const abc::MethodBody generator_body{
      {{{}, generator, {}}, {suspend_pc, suspend, {}}, {private_read_pc, read, {}}, {generator_exit, exit, {}}},
      {}, {}};
  const auto default_capture = BuildCaptureFlow(generator_body, abc::ProfileId::kDynamic1301, 2, {});
  Check(std::get<SemanticFailure>(default_capture).kind == SemanticError::kUnprovedPrivateName);
  const auto private_capture = BuildCaptureFlow(generator_body, abc::ProfileId::kDynamic1301, 2, {},
      nullptr, nullptr, PrivateNameUse::kObserve);
  const auto* private_flow = std::get_if<ExceptionFlow>(&private_capture);
  Check(private_flow && std::holds_alternative<PrivateNameOperation>(private_flow->instructions[2].operation));
  const auto raw_read = std::ranges::find_if(private_flow->nodes, [](const auto& node) {
    return node.instruction.value==2 && node.phase==ExceptionPhase::kBefore;
  });
  const auto& private_registers = private_flow->instructions[2].effects.normal_registers;
  Check(raw_read!=private_flow->nodes.end() && raw_read->exception.has_value() &&
        private_registers.write && std::holds_alternative<Accumulator>(*private_registers.write));
  const auto source = BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 2);
  Check(std::get<SemanticFailure>(source).kind == SemanticError::kUnprovedPrivateName);
  const auto observation = BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, 2, {}, {},
      nullptr, {}, {}, PrivateNameUse::kObserve);
  const auto& flow = std::get<ExceptionFlow>(observation);
  const auto event = std::ranges::find_if(flow.nodes, [](const auto& node) {
    return node.instruction.value == 1 && node.phase == ExceptionPhase::kBefore;
  });
  Check(event != flow.nodes.end() && event->exception && event->exception->target &&
        event->exception->target->handler_pc == catch_pc && event->successor_count == 2);
  Check(event->successors[0].kind == ExceptionArcKind::kNormal &&
        flow.nodes[event->successors[0].target.value].phase == ExceptionPhase::kCommit);
  Check(event->successors[1].kind == ExceptionArcKind::kException &&
        flow.nodes[event->successors[1].target.value].phase == ExceptionPhase::kCatch);
  const auto& instruction = flow.instructions[1];
  const auto& operation = std::get<PrivateNameOperation>(instruction.operation);
  Check(std::get<CreatePrivateNames>(operation).fields == 3);
  const auto possible_writes = static_cast<std::uint16_t>(instruction.effects.before_throw);
  Check((possible_writes & static_cast<std::uint16_t>(LanguageEffect::kLexicalWrite)) != 0);
  const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
  const ExceptionNodeId site{static_cast<std::uint32_t>(event - flow.nodes.begin())};
  Check(frames.AllocationBefore(site).has_value());
  const auto phase_at = [](const ExceptionFlow& flow, abc::CodeOffset pc) {
    const auto node = std::ranges::find_if(flow.nodes, [&](const auto& n) {
      return n.phase == ExceptionPhase::kBefore && flow.instructions[n.instruction.value].pc == pc;
    });
    Check(node != flow.nodes.end());
    return ExceptionNodeId{static_cast<std::uint32_t>(node - flow.nodes.begin())};
  };
  const EnvironmentSlotCheck demand[]{{site, {}, {0}}, {phase_at(flow, exit_pc), {}, {0}},
      {phase_at(flow, catch_pc), {}, {0}}};
  const PrivateNameInstallCheck publication[]{{site, site}, {site, phase_at(flow, exit_pc)},
      {site, phase_at(flow, catch_pc)}};
  const auto writes = AnalyzeEnvironmentSlotWrites(flow, frames, {}, {}, {}, demand, publication);
  const auto& slot_facts = std::get<EnvironmentSlotWrites>(writes);
  const auto& slot = slot_facts.uses;
  Check(slot_facts.private_installed.size() == 1 &&
        slot_facts.private_installed.front().check.observer == phase_at(flow, exit_pc));
  Check(flow.nodes[slot_facts.private_installed.front().commit.value].phase == ExceptionPhase::kCommit);
  Check(slot.size() == 3 && slot[0].writer == EnvironmentSlotWriter::kAllocation);
  Check(slot[1].writer == EnvironmentSlotWriter::kUnproved &&
        slot[2].writer == EnvironmentSlotWriter::kUnproved);
  Check(slot[0].fresh_private_state && !slot[1].fresh_private_state && !slot[2].fresh_private_state);
  {
    auto merged = body;
    merged.handlers[0].offset = exit_pc;
    const auto merged_flow = std::get<ExceptionFlow>(BuildExceptionFlow(merged, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto merged_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(merged_flow));
    const PrivateNameInstallCheck demand[]{{phase_at(merged_flow, creation_pc), phase_at(merged_flow, exit_pc)}};
    const auto checked = AnalyzeEnvironmentSlotWrites(merged_flow, merged_frames, {}, {}, {}, {}, demand);
    Check(std::get<EnvironmentSlotWrites>(checked).private_installed.empty());
  }
  const auto layout = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  IdfQuota layout_work{kDefaultSemanticWork};
  const auto registers = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, 2, layout_work));
  const EnvironmentLayoutBindings layout_bindings{layout.environments, layout.before, layout.allocations};
  Check(std::get<EnvironmentFrameError>(ProjectEnvironmentLayout(flow, frames, registers,
      layout_bindings, {}, EnvironmentRenewalResources::kExcluded)) == EnvironmentFrameError::kBinding);

  const auto pop = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(
      abc::Opcode::kPOPLEXENV)});
  const auto append = [](abc::MethodBody& body, const abc::DecodedInstruction& instruction,
                         std::optional<abc::CodeOffset> target = {}) {
    abc::CodeOffset before;
    if (!body.instructions.empty()) {
      const auto& previous = body.instructions.back();
      before.value = previous.offset.value + previous.decoded.size;
    }
    body.instructions.push_back({before, instruction, target});
    return before;
  };
  {
    constexpr auto profile = abc::ProfileId::kDynamic1301;
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 0, {}));
    const auto undefined = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED)});
    const auto returned = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    abc::MethodBody method;
    append(method, push);
    append(method, undefined);
    const auto install_pc = append(method, create);
    append(method, pop);
    append(method, returned);
    const PrivateInstallationSite installation{install_pc, creation};
    const auto normal = [&](std::span<const PrivateInstallationSite> premises) {
      return BuildSemanticMethod(method, profile, frame.registers, {}, {}, &frame, {}, premises);
    };
    const auto absent = std::get<SemanticFailure>(normal({}));
    Check(absent.kind == SemanticError::kUnprovedPrivateName && absent.pc == install_pc);
    const auto rejected = [&](std::span<const PrivateInstallationSite> premises, abc::CodeOffset pc) {
      const auto failure = std::get<SemanticFailure>(normal(premises));
      Check(failure.kind == SemanticError::kPrivateInstallationPremise && failure.pc == pc);
    };
    auto wrong = installation;
    ++wrong.operation.fields;
    rejected({&wrong, 1}, install_pc);
    wrong = installation;
    ++wrong.operation.methods.value;
    rejected({&wrong, 1}, install_pc);
    wrong = installation;
    wrong.pc = method.instructions.front().offset;
    rejected({&wrong, 1}, wrong.pc);
    rejected(std::array{installation, installation}, install_pc);
    wrong = installation;
    wrong.pc.value = method.instructions.back().offset.value + returned.size;
    rejected(std::array{installation, wrong}, wrong.pc);
    auto subsequent = method;
    subsequent.instructions.pop_back();
    append(subsequent, push);
    const auto second_pc = append(subsequent, create);
    append(subsequent, pop);
    append(subsequent, returned);
    const auto second = std::get<SemanticFailure>(BuildSemanticMethod(subsequent, profile, frame.registers,
        {}, {}, &frame, {}, {&installation, 1}));
    Check(second.kind == SemanticError::kUnprovedPrivateName && second.pc == second_pc);
    const auto input = std::get<SemanticMethod>(normal({&installation, 1}));
    const auto proof = std::get<SemanticProof>(VerifySemanticSource(method, input, frame.registers, frame.locals));
    auto graph = std::get<ValueProgram>(ImportNormalValues(method, input, proof, frame));
    Check(!VerifyImportedValues(graph, input, proof, frame));
    const auto raw = std::get<SemanticInstruction>(LiftSemanticInstruction(method.instructions[2],
        profile, frame.registers, &frame, PrivateNameUse::kObserve));
    const auto check_graph = [&](const ValueProgram& graph) {
      const auto& op = graph.ops[2];
      Check(std::get<CreatePrivateNames>(op.operation) == creation);
      Check(!op.result && !op.use_count && op.life == ValueLife::kLive);
      Check(op.normal == raw.effects.normal && op.before_throw == raw.effects.before_throw &&
            op.exceptional == raw.effects.exceptional && op.exception_cause == raw.effects.exception_cause);
      Check(graph.origins[op.origin.value].pc == install_pc && !CanErasePureOp(op));
      Check(graph.ops[1].result && graph.ops[4].use_count == 1 &&
            std::get<ValueId>(graph.uses[graph.ops[4].first_use.value].operand) == *graph.ops[1].result);
    };
    check_graph(graph);
    ++std::get<CreatePrivateNames>(graph.ops[2].operation).methods.value;
    Check(VerifyImportedValues(graph, input, proof, frame).has_value());
    std::get<CreatePrivateNames>(graph.ops[2].operation) = creation;
    Check(std::holds_alternative<ValueSimplifyStats>(SimplifyValues(graph, graph.revision)));
    Check(graph.ops[2].life == ValueLife::kLive && std::get<CreatePrivateNames>(graph.ops[2].operation) == creation);

    const auto caught = append(method, pop);
    append(method, exit);
    method.tries.push_back({install_pc, create.size, 0, 1});
    method.handlers.push_back({{}, caught, static_cast<std::uint32_t>(pop.size + exit.size)});
    const auto phases = std::get<ExceptionFlow>(BuildExceptionFlow(method, profile, frame.registers,
        {}, {}, &frame, {}, {}, PrivateNameUse::kRejectUnproved, nullptr, {}, {&installation, 1}));
    const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(phases));
    IdfQuota rename_work{kDefaultSemanticWork};
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(phases, frame.registers, rename_work));
    IdfQuota solve_work{kDefaultSemanticWork};
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(phases, ssa, {},
        solve_work, {}, PendingExceptionValues::kLanguage));
    const auto inputs = std::get<ExceptionInputProof>(VerifyExceptionInputs(phases, ssa, environments, values));
    const PhasedValueInput phase_input{phases, ssa, environments, values, inputs, frame};
    auto imported = std::get<ImportedPhases>(BuildPhasedValues(phase_input)).graph;
    check_graph(imported);
    const auto witness = std::ranges::find(imported.exceptional_exits, OpId{2}, &ValueExceptionalExit::op);
    Check(witness != imported.exceptional_exits.end() && witness->handler &&
          witness->handler->dispatch.handler_pc == caught && witness->before_throw == raw.effects.before_throw);
    const auto bound_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(phases));
    const auto at_install = phase_at(phases, install_pc);
    const auto at_catch_body = phase_at(phases, caught);
    const PrivateNameInstallCheck publication[]{{at_install, at_catch_body}};
    const auto writes = std::get<EnvironmentSlotWrites>(AnalyzeEnvironmentSlotWrites(phases, bound_frames,
        {}, {}, {}, {}, publication));
    Check(writes.private_installed.empty());
    ++std::get<CreatePrivateNames>(imported.ops[2].operation).fields;
    Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(imported, phase_input)));
  }
  {
    constexpr auto profile = abc::ProfileId::kDynamic1301;
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 2, {false, false, false, false}));
    const auto receiver = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), 0});
    const auto returned = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    abc::MethodBody method;
    append(method, receiver);
    const auto get_pc = append(method, read);
    const auto set_pc = append(method, store);
    const auto define_pc = append(method, define);
    append(method, receiver);
    const auto has_pc = append(method, test);
    append(method, returned);
    const PrivateFieldId field{{300}, {17}, 2};
    const LexicalAddress address{{loaded.name.level}, {loaded.name.slot}};
    const auto definition = std::get<DefinePrivateProperty>(LiftDefineInstruction(define, frame.registers));
    const LexicalAddress defined_address{{definition.lexical_level}, {definition.lexical_slot}};
    const PrivateFieldId defined_field{field.creator, field.creation, 1};
    const std::array sites{
        PrivateFieldSite{get_pc, address, field, PrivateFieldAction::kRead},
        PrivateFieldSite{set_pc, address, field, PrivateFieldAction::kWrite},
        PrivateFieldSite{define_pc, defined_address, defined_field, PrivateFieldAction::kDefine},
        PrivateFieldSite{has_pc, address, field, PrivateFieldAction::kHas}};
    const auto absence = std::get<SemanticFailure>(BuildSemanticMethod(method, profile, frame.registers));
    Check(absence.kind == SemanticError::kUnprovedPrivateName && absence.pc == get_pc);
    const auto bound = std::get<SemanticMethod>(BuildSemanticMethod(method, profile, frame.registers, {}, {}, &frame, sites));
    const auto proof = std::get<SemanticProof>(VerifySemanticSource(method, bound, frame.registers, frame.locals));
    auto graph = std::get<ValueProgram>(ImportNormalValues(method, bound, proof, frame));
    Check(!VerifyImportedValues(graph, bound, proof, frame));
    const auto check_graph = [&](const ValueProgram& graph) {
      const std::array at{1U, 2U, 3U, 5U};
      for (std::size_t i = 0; i < sites.size(); ++i) {
        const auto& op = graph.ops[at[i]];
        Check(std::get<ValuePrivateField>(op.operation) == ValuePrivateField{sites[i].field, sites[i].action});
        const auto raw = std::get<SemanticInstruction>(LiftSemanticInstruction(method.instructions[at[i]],
            profile, frame.registers, &frame, PrivateNameUse::kObserve));
        Check(op.normal == raw.effects.normal && op.before_throw == raw.effects.before_throw &&
              op.exceptional == raw.effects.exceptional && op.exception_cause == raw.effects.exception_cause);
        const bool writes = i == 1 || i == 2;
        Check(op.use_count == (writes ? 2U : 1U) && op.result.has_value() == !writes);
        Check(graph.uses[op.first_use.value].role == OperandRole::kBase);
        if (writes) {
          Check(graph.uses[op.first_use.value + 1].role == OperandRole::kStoredValue);
          Check(std::get<ValueId>(graph.uses[op.first_use.value + 1].operand) == *graph.ops[1].result);
        }
      }
      Check(graph.values[graph.ops[at.back()].result->value].domain == ValueKinds::Boolean());
    };
    check_graph(graph);
    auto altered = sites;
    ++altered[0].address.slot.value;
    const auto rejected = [&](std::span<const PrivateFieldSite> facts, abc::CodeOffset at) {
      const auto result = BuildSemanticMethod(method, profile, frame.registers, {}, {}, &frame, facts);
      const auto& failure = std::get<SemanticFailure>(result);
      Check(failure.kind == SemanticError::kPrivateFieldPremise && failure.pc == at);
    };
    rejected(altered, get_pc);
    altered = sites;
    altered[0].action = PrivateFieldAction::kHas;
    rejected(altered, get_pc);
    altered = sites;
    altered[2].action = PrivateFieldAction::kWrite;
    rejected(altered, define_pc);
    altered = sites;
    ++altered[2].address.depth.value;
    rejected(altered, define_pc);
    altered = sites;
    altered[0].pc = {};
    rejected(altered, {});
    rejected(std::array{sites[0], sites[0], sites[1], sites[2], sites[3]}, get_pc);
    const PrivateFieldSite unused{{has_pc.value + test.size + returned.size}, address, field, PrivateFieldAction::kHas};
    rejected(std::array{sites[0], sites[1], sites[2], sites[3], unused}, unused.pc);
    std::get<ValuePrivateField>(graph.ops[3].operation).action = PrivateFieldAction::kWrite;
    Check(VerifyImportedValues(graph, bound, proof, frame).has_value());

    const auto handler = append(method, returned);
    method.tries.push_back({get_pc, std::uint32_t{read.size} + store.size + define.size, 0, 1});
    method.handlers.push_back({{}, handler, returned.size});
    const auto phases = std::get<ExceptionFlow>(BuildExceptionFlow(method, profile, frame.registers,
        {}, {}, &frame, {}, {}, PrivateNameUse::kRejectUnproved, nullptr, sites));
    const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(phases));
    IdfQuota rename_work{kDefaultSemanticWork};
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(phases, frame.registers, rename_work));
    std::vector<EntryValueFact> entries;
    for (std::size_t i = 0; i < ssa.Values().size(); ++i)
      if (std::holds_alternative<MethodEntry>(ssa.Values()[i].origin) &&
          std::holds_alternative<abc::RegisterId>(ssa.Values()[i].slot))
        entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
    IdfQuota solve_work{kDefaultSemanticWork};
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(phases, ssa, entries,
        solve_work, {}, PendingExceptionValues::kLanguage));
    const auto inputs = std::get<ExceptionInputProof>(VerifyExceptionInputs(phases, ssa, environments, values));
    const PhasedValueInput phase_input{phases, ssa, environments, values, inputs, frame};
    const auto imported = std::get<ImportedPhases>(BuildPhasedValues(phase_input));
    check_graph(imported.graph);
    const auto throwing = phases.nodes[phase_at(phases, define_pc).value].exception;
    Check(throwing && throwing->target && throwing->target->handler_pc == handler);
    auto wrong_phase = imported.graph;
    std::get<ValuePrivateField>(wrong_phase.ops[3].operation).action = PrivateFieldAction::kWrite;
    Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(wrong_phase, phase_input)));
  }
  {
    abc::MethodBody retry;
    const auto larger_frame = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
        abc::Opcode::kNEWLEXENV_IMM8), 8});
    append(retry, larger_frame);
    const auto first = append(retry, create);
    const auto second = append(retry, create);
    append(retry, pop);
    const auto published = append(retry, exit);
    const auto caught = append(retry, pop);
    append(retry, exit);
    retry.tries.push_back({second, create.size, 0, 1});
    retry.handlers.push_back({{}, caught, static_cast<std::uint32_t>(pop.size + exit.size)});
    const auto phases = std::get<ExceptionFlow>(BuildExceptionFlow(retry, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto layout = std::get<EnvironmentFrames>(EnvironmentFrames::Build(phases));
    const auto a = phase_at(phases, first), b = phase_at(phases, second);
    const auto normal_exit = phase_at(phases, published), exceptional_exit = phase_at(phases, caught);
    const PrivateNameInstallCheck checks[]{{a, b}, {a, normal_exit}, {b, normal_exit},
        {a, exceptional_exit}, {b, exceptional_exit}};
    const auto found = AnalyzeEnvironmentSlotWrites(phases, layout, {}, {}, {}, {}, checks);
    const auto& installed = std::get<EnvironmentSlotWrites>(found).private_installed;
    Check(installed.size() == 2);
    Check(installed[0].check.installation == a && installed[0].check.observer == b);
    Check(installed[1].check.installation == b && installed[1].check.observer == normal_exit);
    Check(!layout.AllocationBefore(normal_exit));
  }
  abc::MethodBody nested;
  append(nested, push);
  append(nested, create);
  append(nested, push);
  const auto child = append(nested, pop);
  const auto parent = append(nested, exit);
  const auto nested_observation = BuildExceptionFlow(nested, abc::ProfileId::kDynamic1301, 2, {}, {},
      nullptr, {}, {}, PrivateNameUse::kObserve);
  const auto& nested_flow = std::get<ExceptionFlow>(nested_observation);
  const auto nested_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(nested_flow));
  const EnvironmentSlotCheck nested_demands[]{{phase_at(nested_flow, child), {}, {0}},
      {phase_at(nested_flow, child), {1}, {0}}, {phase_at(nested_flow, parent), {}, {0}}};
  const auto nested_writes = AnalyzeEnvironmentSlotWrites(nested_flow, nested_frames, {}, {}, {}, nested_demands);
  const auto& nested_slots = std::get<EnvironmentSlotWrites>(nested_writes).uses;
  Check(nested_slots.size() == 3 && nested_slots[2].writer == EnvironmentSlotWriter::kUnproved);
  Check(nested_slots[0].phase == nested_slots[1].phase &&
        nested_slots[0].frame != nested_slots[1].frame);
  Check(std::ranges::count_if(std::span(nested_slots).first(2), [](const auto& slot) {
    return slot.writer == EnvironmentSlotWriter::kAllocation;
  }) == 1);

  {
    const auto captured_name = Decode(std::array<std::uint8_t, 6>{static_cast<std::uint8_t>(
        abc::Opcode::kLDPRIVATEPROPERTY_IMM8_IMM16_IMM16), 0, 1, 0, 1, 0});
    abc::MethodBody member;
    append(member, push);
    append(member, captured_name);
    append(member, define);
    append(member, exit);
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(member, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
    const auto uses = frames.Observations();
    Check(uses.size() == 2);
    Check(std::holds_alternative<EnvironmentFrameEntry>(frames.Definition(uses[0].ancestor.frame)) &&
          uses[0].ancestor.depth.value == 0);
    Check(std::holds_alternative<EnvironmentFramePush>(frames.Definition(uses[1].ancestor.frame)) &&
          uses[1].ancestor.depth.value == 0);
    for (const auto& use : uses)
      Check(std::get<EnvironmentFrameCellAccess>(use.operation).kind == EnvironmentFrameAccessKind::kPrivateName);
  }

  const auto class_creation = Decode(std::array<std::uint8_t, 9>{static_cast<std::uint8_t>(
      abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 1, 0, 2, 0, 0, 0, 0});
  for (const bool joined : {false, true}) {
    abc::MethodBody observed;
    append(observed, push);
    const auto owner = append(observed, class_creation);
    const auto install = append(observed, create);
    const auto normal = append(observed, pop);
    const auto publication = append(observed, exit);
    const auto exceptional = append(observed, pop);
    append(observed, exit);
    const auto handler = joined ? normal : exceptional;
    observed.tries.push_back({install, create.size, 0, 1});
    observed.handlers.push_back({{}, handler, static_cast<std::uint32_t>(pop.size + exit.size)});
    const auto phases = std::get<ExceptionFlow>(BuildExceptionFlow(observed, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(phases));
    const auto creation = phase_at(phases, owner);
    const auto class_commit = phases.nodes[creation.value].successors.front().target;
    Check(phases.nodes[class_commit.value].phase == ExceptionPhase::kCommit);
    const auto installing = phase_at(phases, install);
    const auto published = phase_at(phases, publication);
    const auto on_exception = phase_at(phases, handler);
    const EnvironmentSlotCheck slots[]{{installing, {}, {0}}};
    const PrivateNameInstallCheck checks[]{{installing, published}};
    const PrivateNameClassObservation observers[]{{class_commit, published}, {class_commit, on_exception}};
    const auto found = AnalyzeEnvironmentSlotWrites(phases, frames, {}, {}, {}, slots, checks, observers);
    const auto& facts = std::get<EnvironmentSlotWrites>(found);
    Check(facts.private_classes.size() == 1 && facts.private_classes.front().class_commit == class_commit);
    Check(facts.private_installed.size() == (joined ? 0 : 1));
    Check(facts.observed_installations.size() == (joined ? 0 : 1));
    if (!joined) {
      const auto& linked = facts.observed_installations.front();
      Check(linked.observation.class_commit == class_commit && linked.observation.observer == published);
      Check(linked.frame == facts.private_classes.front().frame &&
            linked.commit == facts.private_installed.front().commit);
    }
  }
  const auto observed_class = [&](const abc::MethodBody& body, abc::CodeOffset installation,
                                  bool check_parent = false) -> std::optional<abc::CodeOffset> {
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
    const auto before = phase_at(flow, installation);
    const EnvironmentSlotCheck demands[]{{before, {}, {0}}, {before, {}, {1}}, {before, {1}, {0}}};
    const auto trained = AnalyzeEnvironmentSlotWrites(flow, frames, {}, {}, {},
        std::span(demands).first(check_parent ? 3 : 2));
    const auto& candidates = std::get<EnvironmentSlotWrites>(trained).private_classes;
    if (candidates.empty()) return {};
    Check(candidates.size() == 1 && candidates[0].installation == before);
    const auto& commit = flow.nodes[candidates[0].class_commit.value];
    Check(commit.phase == ExceptionPhase::kCommit);
    return flow.instructions[commit.instruction.value].pc;
  };

  const auto nop = Decode(std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(abc::Opcode::kNOP)});
  const auto branch = [](abc::Opcode opcode, abc::CodeOffset source, abc::CodeOffset target) {
    const auto displacement = static_cast<std::uint8_t>(target.value - source.value);
    return abc::BodyInstruction{source, Decode(std::array{static_cast<std::uint8_t>(opcode), displacement}), target};
  };
  const auto initializer_store = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0x30}); // Depth 0, outside the three private slots.
  enum class JoinedStore { kNone, kSameFrame, kSelectedFrame };
  for (const auto joined : {JoinedStore::kNone, JoinedStore::kSameFrame, JoinedStore::kSelectedFrame}) {
    abc::MethodBody retained;
    append(retained, push);
    const auto owner = append(retained, class_creation);
    const auto choose = retained.instructions.size();
    const auto test = append(retained, branch(abc::Opcode::kJEQZ_IMM8, {}, {}).decoded);
    const auto initializer = append(retained, initializer_store);
    const auto install = append(retained, create);
    const auto published = append(retained, nop);
    const auto transfer = retained.instructions.size();
    const auto skip = append(retained, branch(abc::Opcode::kJMP_IMM8, {}, {}).decoded);
    const auto other = append(retained, joined == JoinedStore::kSelectedFrame ? pop : initializer_store);
    if (joined == JoinedStore::kSelectedFrame) append(retained, push);
    const auto join = append(retained, joined == JoinedStore::kNone ? nop : initializer_store);
    append(retained, exit);
    retained.instructions[choose] = branch(abc::Opcode::kJEQZ_IMM8, test, other);
    retained.instructions[transfer] = branch(abc::Opcode::kJMP_IMM8, skip, join);
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(retained, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
    const auto commit = [&](abc::CodeOffset pc) { return flow.nodes[phase_at(flow, pc).value].successors.front().target; };
    const EnvironmentSlotCheck at_install[]{{phase_at(flow, install), {}, {3}}};
    const PrivateNameClassObservation at_publication[]{{commit(owner), phase_at(flow, published), LexicalSlot{3}}};
    const auto result = AnalyzeEnvironmentSlotWrites(flow, frames, {}, {}, {}, at_install, {}, at_publication);
    const auto& facts = std::get<EnvironmentSlotWrites>(result);
    Check(facts.uses.size() == 1 && facts.uses.front().unique_write == commit(initializer));
    Check(facts.observed_installations.size() == 1);
    const auto expected = joined == JoinedStore::kNone ? std::optional{commit(initializer)} : std::nullopt;
    Check(facts.observed_installations.front().retained_write == expected);
  }
  for (const bool fresh : {false, true}) {
    abc::MethodBody retained;
    const auto allocation = append(retained, push);
    const auto owner = append(retained, class_creation);
    const auto initializer = append(retained, initializer_store);
    const auto install = append(retained, create);
    const auto published = append(retained, nop);
    if (fresh) append(retained, pop);
    const auto last = retained.instructions.size();
    const auto again = append(retained, branch(abc::Opcode::kJEQZ_IMM8, {}, {}).decoded);
    append(retained, exit);
    retained.instructions[last] = branch(abc::Opcode::kJEQZ_IMM8, again, fresh ? allocation : initializer);
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(retained, abc::ProfileId::kDynamic1301,
        2, {}, {}, nullptr, {}, {}, PrivateNameUse::kObserve));
    const auto frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(flow));
    const auto commit = [&](abc::CodeOffset pc) { return flow.nodes[phase_at(flow, pc).value].successors.front().target; };
    const PrivateNameClassObservation observation[]{{commit(owner), phase_at(flow, published), LexicalSlot{3}}};
    const auto result = AnalyzeEnvironmentSlotWrites(flow, frames, {}, {}, {}, {}, {}, observation);
    const auto& facts = std::get<EnvironmentSlotWrites>(result);
    Check(facts.observed_installations.size() == 1);
    Check(facts.observed_installations.front().retained_write == (fresh ? std::optional{commit(initializer)} : std::nullopt));
  }
  for (const bool competing : {false, true}) {
    abc::MethodBody joined;
    append(joined, push);
    const auto owner = append(joined, class_creation);
    const auto decide = append(joined, branch(abc::Opcode::kJEQZ_IMM8, {}, {}).decoded);
    append(joined, nop);
    const auto jump = append(joined, branch(abc::Opcode::kJMP_IMM8, {}, {}).decoded);
    const auto alternative = append(joined, competing ? class_creation : nop);
    const auto install = append(joined, create);
    append(joined, exit);
    joined.instructions[2] = branch(abc::Opcode::kJEQZ_IMM8, decide, alternative);
    joined.instructions[4] = branch(abc::Opcode::kJMP_IMM8, jump, install);
    Check(observed_class(joined, install) == (competing ? std::nullopt : std::optional(owner)));
  }
  {
    abc::MethodBody entry_class;
    append(entry_class, class_creation);
    append(entry_class, push);
    const auto owner = append(entry_class, class_creation);
    const auto install = append(entry_class, create);
    append(entry_class, exit);
    Check(observed_class(entry_class, install) == owner);
  }
  {
    abc::MethodBody handler;
    append(handler, push);
    const auto protected_class = append(handler, class_creation);
    const auto install = append(handler, create);
    append(handler, exit);
    handler.tries.push_back({protected_class, class_creation.size, 0, 1});
    handler.handlers.push_back({{}, install, static_cast<std::uint32_t>(create.size + exit.size)});
    Check(!observed_class(handler, install));
  }
  {
    abc::MethodBody inner;
    append(inner, push);
    append(inner, class_creation);
    append(inner, push);
    const auto install = append(inner, create);
    append(inner, exit);
    Check(!observed_class(inner, install, true));
  }

  abc::MethodBody repeated;
  const auto header = append(repeated, push);
  const auto repeated_class = append(repeated, class_creation);
  const auto installation = append(repeated, create);
  append(repeated, pop);
  const auto load_condition = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kLDA_V8), 0});
  const auto condition = append(repeated, load_condition);
  const auto backedge_pc = condition.value + load_condition.size;
  const auto backedge = Decode(std::array<std::uint8_t, 2>{static_cast<std::uint8_t>(
      abc::Opcode::kJEQZ_IMM8), static_cast<std::uint8_t>(header.value - backedge_pc)});
  append(repeated, backedge, header);
  append(repeated, exit);
  const auto repeated_observation = BuildExceptionFlow(repeated, abc::ProfileId::kDynamic1301, 2, {}, {},
      nullptr, {}, {}, PrivateNameUse::kObserve);
  const auto& repeated_flow = std::get<ExceptionFlow>(repeated_observation);
  const auto repeated_frames = std::get<EnvironmentFrames>(EnvironmentFrames::Build(repeated_flow));
  const EnvironmentSlotCheck repeated_demand[]{{phase_at(repeated_flow, installation), {}, {0}}};
  const auto repeated_writes = AnalyzeEnvironmentSlotWrites(repeated_flow, repeated_frames, {}, {}, {},
      repeated_demand);
  const auto& repeated_slots = std::get<EnvironmentSlotWrites>(repeated_writes).uses;
  Check(repeated_slots.size() == 1 && repeated_slots.front().writer == EnvironmentSlotWriter::kAllocation);
  Check(observed_class(repeated, installation) == repeated_class);

  abc::PrivateClassBuffer methods;
  methods.methods.push_back({{100}, abc::ClassMethodKind::kGetter, 0});
  methods.methods.push_back({{101}, abc::ClassMethodKind::kSetter, 1});
  methods.instance_methods = 1;
  const auto hole = ValueKinds::Hole();
  const std::array slots{ValueKinds::Defined(), hole, ValueKinds::Unknown(), hole, hole, hole, hole};
  const PushEnvironment frame{slots.size(), {}};
  const auto window = std::get<PrivateNameWindow>(
      ProvePrivateNameWindow(creation, methods, frame, slots));
  Check(window.first.value == 1 && window.fields == 3 && window.methods == 2 &&
        window.instance_brand && window.instance_brand->value == 6);

  auto uncertain = slots;
  uncertain[0] = ValueKinds::Language().Join(hole);
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, frame, uncertain)) ==
        PrivateNameWindowError::kUnprovedFirstHole);
  uncertain[0] = ValueKinds{};
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, frame, uncertain)) ==
        PrivateNameWindowError::kUnprovedFirstHole);
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, {6, {}},
            std::span(slots).first(6))) == PrivateNameWindowError::kSlotRange);
  methods.instance_methods = 0;
  Check(!std::get<PrivateNameWindow>(ProvePrivateNameWindow(creation, methods, {6, {}},
            std::span(slots).first(6))).instance_brand);
  const std::array full{ValueKinds::Defined()};
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, {}, {1, {}}, full)) ==
        PrivateNameWindowError::kSlotRange);
  Check(std::get<PrivateNameWindow>(ProvePrivateNameWindow({0, {}}, {}, {1, {}}, full)).first.value == 1);
  Check(std::get<PrivateNameWindowError>(ProvePrivateNameWindow(creation, methods, {5, {}}, slots)) ==
        PrivateNameWindowError::kInput);
}

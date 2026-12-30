// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_method_import.h"

#include <new>
#include <stdexcept>
#include "abcd/analysis/environment_renewal.h"
#include "phased_value_rules.h"

namespace abcd::analysis {
namespace {
using namespace detail;
using Error = ValueImportError;
void LinkUse(ValueProgram& graph, OperandUse use) {
  const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
  if (const auto* value = std::get_if<ValueId>(&use.operand); value && use.life == ValueLife::kLive) {
    RequirePhase(value->value < graph.values.size(), Error::kInputMismatch);
    auto& definition = graph.values[value->value];
    use.next = definition.first_use;
    if (use.next) graph.uses[use.next->value].previous = id;
    definition.first_use = id;
  }
  graph.uses.push_back(use);
}
void AccountOperands(std::size_t& uses, std::uint32_t count) {
  RequirePhase(count <= std::numeric_limits<std::uint32_t>::max() - uses, Error::kResourceLimit);
  uses += count;
}
}  // namespace

void detail::PhaseImportScope::Assemble(ValueProgram& graph) const {
  const auto& input = input_;
  const auto& reachable = reachable_;
  const auto* reset = reset_;
  const auto& flow = input.flow;
  const auto values = input.ssa.Values();
  RequirePhase(!flow.instructions.empty(), Error::kInvalidGraph);
  if (input.bound) {
    graph.arguments = input.bound->proof.arguments;
    const auto loads = input.bound->proof.initialized_modules;
    graph.initialized_module_sites.reserve(loads.size());
    for (const auto& load : loads) graph.initialized_module_sites.push_back(load.instruction.value);
    graph.guarded_catches = input.bound->proof.guarded;
    graph.environment_renewal = input.bound->environments.renewal;
    graph.environment_demand = input.bound->environments.demand;
  }
  ReservePhaseEntries(graph.phases, flow.nodes.size());
  ReservePhaseEntries(graph.blocks, flow.nodes.size());
  ReservePhaseEntries(graph.ops, flow.instructions.size());
  ReservePhaseEntries(graph.origins, flow.instructions.size());
  ReservePhaseEntries(graph.input.sites, flow.instructions.size());
  graph.input.sites.resize(flow.instructions.size());
  ReservePhaseEntries(graph.values, values.size());
  ReservePhaseEntries(graph.input.values, values.size());
  ReservePhaseEntries(graph.exceptional_exits, exceptional_);
  ReservePhaseEntries(graph.edges, edges_);
  const auto reads = input.ssa.AllReads();
  std::size_t uses = input.ssa.AllInputs().size();
  constexpr auto max_uses = std::numeric_limits<std::uint32_t>::max();
  RequirePhase(uses <= max_uses && reads.size() <= max_uses - uses, Error::kResourceLimit);
  const auto required = uses + reads.size();
  ReservePhaseEntries(graph.uses, literal_hint_ <= max_uses - required ? required + literal_hint_ : required);
  for (std::size_t b = 0; b < flow.nodes.size(); ++b) {
    const auto& node = flow.nodes[b];
    RequirePhase(node.instruction.value < flow.instructions.size(), Error::kInputMismatch);
    const auto& instruction = flow.instructions[node.instruction.value];
    const WorkBlockId block{static_cast<std::uint32_t>(b)};
    const OpId op{node.instruction.value};
    const bool live = reachable[b] == PhaseReachability::kReachable;
    graph.blocks.push_back({{static_cast<std::uint32_t>(graph.ops.size())},
        node.phase == ExceptionPhase::kBefore ? 1U : 0U,
        {static_cast<std::uint32_t>(graph.edges.size())}, live ? node.successor_count : std::uint8_t{0}});
    graph.phases.push_back({{block.value}, {op.value}, node.phase,
        node.phase == ExceptionPhase::kCatch ? std::nullopt : std::optional{op}, reachable[b]});
    for (std::uint8_t e = 0; live && e < node.successor_count; ++e) {
      const auto& edge = node.successors[e];
      RequirePhase(edge.target.value < flow.nodes.size(), Error::kInvalidGraph);
      graph.edges.push_back({block, {edge.target.value}, PhaseEdgeKind(edge.kind), e});
    }
    if (node.phase != ExceptionPhase::kBefore) continue;
    RequirePhase(op.value == graph.ops.size(), Error::kInputMismatch, instruction.pc);
    graph.input.sites[op.value] = op;
    const bool projected = reset && reset->ResetTransport(node.instruction);
    RequirePhase(!projected || (live && !node.exception &&
        instruction.effects.exceptional == ExceptionalCompletion::kImpossible), Error::kInputMismatch);
    // Normalized async retains file provenance independently of working PC.
    // This does not admit raw suspension: operation import still controls it.
    graph.origins.push_back({{op.value}, instruction.pc, instruction.origin,
        projected ? OriginDisposition::kElidedResetTransport : OriginDisposition::kRetained});
    graph.ops.push_back({live ? ImportValueOperation(instruction.operation, instruction.pc) : ValueOperation{ValueNop{}},
        block, 0, {}, 0, {},
        live ? instruction.effects.normal : LanguageEffect::kNone,
        live ? instruction.effects.before_throw : LanguageEffect::kNone,
        live ? instruction.effects.exceptional : ExceptionalCompletion::kImpossible, {op.value},
        live && !projected ? ValueLife::kLive : ValueLife::kRemoved,
        live ? instruction.effects.exception_cause : ExceptionCause::kUnclassified,
        OperandProvenance::kImported});
    if (live && node.exception) {
      std::optional<ValueHandler> handler;
      if (node.exception->target) {
        for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
          if (edge.kind == ExceptionArcKind::kException) {
            RequirePhase(!handler, Error::kInputMismatch);
            handler = ValueHandler{*node.exception->target, {edge.target.value}};
          }
        }
        RequirePhase(handler.has_value(), Error::kInputMismatch);
      }
      graph.exceptional_exits.push_back({op, {op.value}, instruction.effects.before_throw, handler});
    }
  }
  for (std::size_t v = 0; v < values.size(); ++v) {
    const auto& value = values[v];
    ValueDefinition definition{ImportEntryValue(value.slot, input.frame, input.FrameLocals()),
        input.values.Facts()[v], {}};
    if (reset && reset->reset_values[v]) definition.life = ValueLife::kRemoved;
    if (const auto* result = std::get_if<InstructionValue>(&value.origin)) {
      RequirePhase(result->instruction.value < flow.nodes.size(), Error::kInputMismatch);
      RequirePhase(reachable[result->instruction.value] == PhaseReachability::kReachable, Error::kInputMismatch);
      const auto& phase = graph.phases[result->instruction.value];
      const WorkBlockId block{result->instruction.value};
      if (phase.phase == ExceptionPhase::kCatch) {
        definition.origin = CatchDefinition{block};
      } else {
        RequirePhase(phase.phase == ExceptionPhase::kCommit && phase.operation &&
            phase.operation->value < graph.ops.size(), Error::kInputMismatch);
        definition.origin = OpResult{*phase.operation, block};
        auto& op = graph.ops[phase.operation->value];
        RequirePhase(!op.result, Error::kInputMismatch);
        op.result = ValueId{static_cast<std::uint32_t>(v)};
      }
    } else if (const auto* phi = std::get_if<PhiValue>(&value.origin)) {
      RequirePhase(phi->block.value < reachable.size() &&
          reachable[phi->block.value] == PhaseReachability::kReachable, Error::kInvalidPhi);
      definition.origin = PhiDefinition{{phi->block.value}};
    }
    graph.values.push_back(definition);
    graph.input.values.push_back({static_cast<std::uint32_t>(v)});
  }
  std::size_t cursor = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    auto& op = graph.ops[i];
    const auto& instruction = flow.instructions[i];
    op.first_use = {static_cast<std::uint32_t>(graph.uses.size())};
    if (reachable[op.block.value] != PhaseReachability::kReachable) continue;
    const auto operands = OperandView::ForImport(instruction);
    RequirePhase(operands.MatchesResult(op.result, values), Error::kInputMismatch, instruction.pc);
    const auto count = operands.Count();
    AccountOperands(uses, count);
    for (std::uint32_t ordinal = 0; ordinal < count; ++ordinal) {
      const auto operand = operands.At(ordinal);
      RequirePhase(operand.has_value(), Error::kOperandMismatch);
      if (std::holds_alternative<EmptyArray>(operand->value)) continue;
      ValueOperand value;
      std::optional<InputRead> occurrence;
      if (operand->read_ordinal) {
        RequirePhase(cursor < reads.size(), Error::kInputMismatch);
        const auto& read = reads[cursor++];
        RequirePhase(read.instruction.value == op.block.value && read.ordinal == *operand->read_ordinal &&
            read.value.value < values.size() && MatchesOperandSlot(values[read.value.value].slot, operand->value),
            Error::kInputMismatch, instruction.pc);
        value = ValueId{read.value.value};
        occurrence = InputRead{{static_cast<std::uint32_t>(i)}, read.ordinal};
      } else value = PhaseLiteral(operand->value);
      LinkUse(graph, {OpId{static_cast<std::uint32_t>(i)}, operand->role, operand->purpose,
          value, {}, occurrence, {}, {}, op.life});
      ++op.use_count;
    }
  }
  RequirePhase(cursor == reads.size(), Error::kInputMismatch);
  for (const auto& incoming : input.ssa.AllInputs()) {
    IncomingKey key = MethodEntryKey{};
    if (const auto* edge = std::get_if<SsaEdge>(&incoming.edge)) {
      RequirePhase(edge->source.value < graph.blocks.size(), Error::kInvalidPhi);
      const auto& source = graph.blocks[edge->source.value];
      RequirePhase(edge->successor < source.edge_count, Error::kInvalidPhi);
      key = EdgeId{source.first_edge.value + edge->successor};
    }
    LinkUse(graph, {ValueId{incoming.phi.value}, OperandRole::kPhiInput, ReadPurpose::kOperand,
        ValueId{incoming.value.value}, key, {}, {}, {}, graph.values[incoming.phi.value].life});
  }
}

std::optional<ValueImportFailure> detail::PhaseImportScope::Populate(
    const PhaseImportInput& input, ValueProgram& graph,
    std::optional<MethodAnalysisContext>* context) {
  try {
    const PhaseImportScope checked(input);
    try {
      checked.Assemble(graph);
    } catch (const ValueImportFailure&) {
      // Operand admission used to precede graph assembly. Keep that error
      // priority for malformed inputs without decoding every successful
      // instruction twice just to reserve storage.
      auto uses = input.ssa.AllInputs().size();
      RequirePhase(uses <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      for (std::size_t b = 0; b < input.flow.nodes.size(); ++b) {
        const auto& node = input.flow.nodes[b];
        if (node.phase != ExceptionPhase::kBefore ||
            checked.reachable_[b] == PhaseReachability::kUnreachable) continue;
        const auto& instruction = input.flow.instructions[node.instruction.value];
        AccountOperands(uses, OperandView::ForImport(instruction).Count());
      }
      throw;
    }
    // All writes are complete. Validate availability once at the final
    // address and retain it only for an active method, never a detached IR.
    if (context) context->emplace(graph).EnsurePhased();
    checked.CheckGraph(graph);
    return {};
  } catch (const ValueImportFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return ValueImportFailure{Error::kResourceLimit, {}};
  } catch (const std::length_error&) { return ValueImportFailure{Error::kResourceLimit, {}}; }
}
detail::PhasedMethodImport::PhasedMethodImport(const PhasedValueInput& input)
    : failure_(PhaseImportScope::Populate(PhaseImportInput{input}, values_.graph, &analysis_)) {
  if (failure_) analysis_.reset();
}
static std::variant<ImportedPhases, ValueImportFailure> BuildPhaseGraph(
    const PhaseImportInput& input) {
  ImportedPhases values;
  if (auto failure = PhaseImportScope::Populate(input, values.graph, nullptr)) return *failure;
  return values;
}
std::variant<ImportedPhases, ValueImportFailure> BuildPhasedValues(
    const PhasedValueInput& input) {
  return BuildPhaseGraph(PhaseImportInput{input});
}
std::variant<FramedValueProgram, ValueImportFailure> BuildFramedValues(
    const FramedValueInput& input) {
  auto imported = BuildPhaseGraph(PhaseImportInput{input});
  auto* graph = std::get_if<ImportedPhases>(&imported);
  if (!graph) return std::get<ValueImportFailure>(imported);
  auto analyzed = AnalyzeEnvironmentSlotWrites(input.flow, *input.frames, {});
  if (const auto* failure = std::get_if<EnvironmentFrameError>(&analyzed))
    return ValueImportFailure{*failure == EnvironmentFrameError::kWorkLimit ? Error::kWorkLimit :
        *failure == EnvironmentFrameError::kResourceLimit ? Error::kResourceLimit : Error::kInputMismatch, {}};
  return FramedValueProgram{std::move(*graph), input.frames, std::get<EnvironmentSlotWrites>(std::move(analyzed))};
}
std::variant<ValueProgram, ValueImportFailure> ImportPhasedValues(
    const PhasedValueInput& input) {
  auto built = BuildPhasedValues(input);
  if (auto* result = std::get_if<ImportedPhases>(&built)) return std::move(result->graph);
  return std::get<ValueImportFailure>(built);
}
}  // namespace abcd::analysis

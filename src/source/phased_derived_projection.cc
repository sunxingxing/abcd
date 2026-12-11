// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_derived_projection.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "../analysis/value_phi.h"
#include "abcd/source/capture_preservation.h"
#include "constructor_forwarding.h"
#include "derived_value_states.h"
#include "derived_result_domains.h"
#include "evaluation_plan.h"
#include "phased_function_file.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = DerivedProjectionError;
using State = DerivedValueState;

void Require(bool ok, Error error) {
  if (!ok) throw error;
}

void Reserve(auto& values, std::size_t count, TreeCheckBudget& budget) {
  using T = typename std::decay_t<decltype(values)>::value_type;
  budget.Admit(count, sizeof(T));
  values.reserve(count);
  budget.Admit(values.capacity() - count, sizeof(T));
}

const SemanticInstruction& Instruction(const ExceptionFlow& flow, ExceptionNodeId node) {
  Require(node.value < flow.nodes.size(), Error::kOrigin);
  const auto site = flow.nodes[node.value].instruction;
  Require(site.value < flow.instructions.size(), Error::kOrigin);
  return flow.instructions[site.value];
}

struct CaptureRead {
  ReceiverCapture capture;
  ExceptionNodeId before;
  LocalCellId cell;
  InstructionId site;
};

std::vector<CaptureRead> IndexCaptureReads(const ValueProgram& graph,
    const CellPlan* cells, std::span<const FunctionBinding> children,
    const ExceptionLocals& locals, std::span<const std::optional<ExceptionNodeId>> before,
    TreeCheckBudget& budget) {
  if (!cells || children.empty() || locals.capture_scopes.empty()) return {};
  Require(cells->revision == graph.revision && cells->cfg_revision == graph.cfg_revision,
      Error::kRevision);
  std::vector<std::optional<EnvironmentId>> allocations;
  budget.Array(allocations, before.size());
  for (std::uint32_t i = 0; i < locals.plan.allocations.size(); ++i) {
    budget.Step();
    if (const auto allocation = locals.plan.allocations[i]) {
      Require(allocation->value < allocations.size() && !allocations[allocation->value], Error::kOrigin);
      allocations[allocation->value] = EnvironmentId{i};
    }
  }
  const auto original = [&](OpId id) {
    Require(id.value < graph.ops.size() && graph.ops[id.value].origin.value < graph.origins.size(),
        Error::kOrigin);
    const auto site = graph.origins[graph.ops[id.value].origin.value].site;
    Require(site.value < graph.input.sites.size() && graph.input.sites[site.value] == id,
        Error::kOrigin);
    return site.value;
  };
  std::size_t count = 0;
  for (const auto& child : children) {
    budget.Step();
    Require(child.captures.size() <= SIZE_MAX - count, Error::kResourceLimit);
    count += child.captures.size();
  }
  std::vector<CaptureRead> reads;
  Reserve(reads, count, budget);
  for (const auto& child : children) {
    budget.Step();
    if (child.captures.empty()) continue;
    const auto site = original(child.creation);
    Require(site < before.size() && before[site] &&
        before[site]->value < locals.capture_entries.size(), Error::kOrigin);
    const auto point = locals.capture_entries[before[site]->value];
    if (!point) continue;
    for (const auto cell : child.captures) {
      budget.Step();
      Require(cell.value < cells->cells.size(), Error::kOrigin);
      const auto* storage = std::get_if<AllocatedCell>(&cells->cells[cell.value].storage);
      if (!storage) continue;
      // The local SSA below has no implicit copy across renewed activations.
      budget.Step(1 + std::bit_width(cells->renewals.size()));
      if (FindRenewedCell(*cells, cell)) continue;
      const auto allocation = original(storage->allocation);
      if (!allocations[allocation]) continue;
      const auto key = std::pair(*allocations[allocation], storage->slot.value);
      const auto local = std::lower_bound(locals.plan.cells.begin(), locals.plan.cells.end(), key,
          [&](const auto& item, auto expected) {
            budget.Step();
            return std::pair(item.environment, item.slot.value) < expected;
          });
      if (local == locals.plan.cells.end() || std::pair(local->environment, local->slot.value) != key)
        continue;
      const LocalCellId id{static_cast<std::uint32_t>(local - locals.plan.cells.begin())};
      const auto scope = std::upper_bound(locals.capture_scopes.begin(), locals.capture_scopes.end(),
          std::pair(id.value, point), [&](auto expected, const auto& item) {
            budget.Step();
            return expected < std::pair(item.cell.value, item.begin);
          });
      if (scope == locals.capture_scopes.begin() || (scope - 1)->cell.value != id.value || point >= (scope - 1)->end)
        continue;
      reads.push_back({{child.creation, cell}, *before[site], id, {}});
    }
  }
  std::sort(reads.begin(), reads.end(), [&](const auto& a, const auto& b) {
    budget.Step();
    return std::pair(a.before, a.capture) < std::pair(b.before, b.capture);
  });
  const auto unique = std::unique(reads.begin(), reads.end(), [&](const auto& a, const auto& b) {
    budget.Step();
    return a.capture == b.capture;
  });
  reads.erase(unique, reads.end());
  return reads;
}

struct LocalValueIndex {
  RegisterSsa ssa;
  std::vector<InstructionId> phase_sites;
  std::vector<ExceptionNodeId> original_nodes;
  std::vector<CaptureRead> captures;
  std::vector<LocalCell> cells;
  std::vector<std::optional<InstructionId>> allocations;
};

// The same sparse SSA builder used for registers handles one analysis slot
// per owned lexical cell. Explicit stores define only their Commit node.
// The ordinary phase local proof discharges initialization and capture
// preservation. No dominating-store witness is reused as a reaching value.
std::optional<LocalValueIndex> LocalValues(const ValueProgram& graph, const PhasedValueInput& input,
    std::span<const std::optional<ExceptionNodeId>> before,
    std::span<const std::optional<ExceptionNodeId>> commits,
    std::span<const CapturePreservation> preserved, const CellPlan* cells,
    std::span<const FunctionBinding> children, TreeCheckBudget& budget) {
  const auto& flow = input.flow;
  auto verified = ProveExceptionLocals(flow, input.environments, budget.Remaining(),
                                       preserved, ClosureWrites::kUnknown);
  if (const auto* error = std::get_if<ExceptionLocalFailure>(&verified)) {
    if (error->kind == ExceptionLocalError::kResourceLimit) throw Error::kResourceLimit;
    // Register-backed receivers may still be proved. Unknown lexical origins
    // stay unknown and cannot justify dropping a receiver check.
    return {};
  }
  auto& locals = std::get<ExceptionLocals>(verified);
  if (locals.plan.cells.empty()) return {};
  budget.Admit(locals.AllocatedBytes(), 1);
  budget.Step(locals.plan.work_units);
  auto captures = IndexCaptureReads(graph, cells, children, locals, before, budget);
  Require(captures.size() <= UINT32_MAX - flow.nodes.size(), Error::kResourceLimit);
  NormalFlow topology;
  std::vector<RegisterSite> sites;
  std::vector<InstructionId> phase_sites;
  std::vector<ExceptionNodeId> original_nodes;
  budget.Array(topology.blocks, flow.nodes.size());
  budget.Array(phase_sites, flow.nodes.size());
  budget.Array(sites, flow.nodes.size() + captures.size());
  budget.Array(original_nodes, sites.size());
  std::uint32_t next_site = 0;
  std::size_t next_capture = 0;
  for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
    budget.Step();
    const auto& node = flow.nodes[i];
    const auto pc = Instruction(flow, {i}).pc;
    auto& block = topology.blocks[i];
    block.begin = block.end = pc;
    block.first_instruction = next_site;
    phase_sites[i] = {next_site};
    sites[next_site].pc = pc;
    original_nodes[next_site++] = {i};
    // These are analysis-only reads of exactly the cells that the original
    // creation captures. The phase graph, ABC and source IR remain unchanged.
    while (next_capture < captures.size() && captures[next_capture].before.value == i) {
      budget.Step();
      auto& capture = captures[next_capture++];
      capture.site = {next_site};
      auto& read = sites[next_site];
      read.pc = pc;
      read.effect.reads[0] = abc::RegisterId{capture.cell.value};
      read.effect.read_count = 1;
      original_nodes[next_site++] = {i};
    }
    block.instruction_count = next_site - block.first_instruction;
    Require(node.successor_count <= block.successors.size(), Error::kOrigin);
    block.successor_count = node.successor_count;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      budget.Step();
      const auto target = node.successors[e].target;
      Require(target.value < flow.nodes.size(), Error::kOrigin);
      block.successors[e] = {{target.value}, FlowEdgeKind::kTaken};
    }
  }
  for (const auto& access : locals.plan.accesses) {
    budget.Step();
    const auto i = access.instruction.value;
    Require(i < before.size() && before[i] && commits[i] &&
        access.cell.value < locals.plan.cells.size(), Error::kOrigin);
    const abc::RegisterId cell{access.cell.value};
    if (access.kind == LocalAccessKind::kLoad) {
      auto& effect = sites[phase_sites[before[i]->value].value].effect;
      Require(!effect.read_count, Error::kOrigin);
      effect.reads[0] = cell;
      effect.read_count = 1;
    } else {
      auto& effect = sites[phase_sites[commits[i]->value].value].effect;
      Require(!effect.write, Error::kOrigin);
      effect.write = cell;
    }
  }
  IdfQuota work{budget.Remaining().work};
  auto ssa = RegisterSsa::BuildSites(sites, topology, locals.plan.cells.size(), work,
                                     {budget.Remaining().bytes});
  if (auto* values = std::get_if<RegisterSsa>(&ssa)) {
    budget.Step(work.Consumed());
    budget.Admit(values->AllocatedBytes(), 1);
    return LocalValueIndex{std::move(*values), std::move(phase_sites),
                           std::move(original_nodes), std::move(captures),
                           std::move(locals.plan.cells), std::move(locals.plan.allocations)};
  }
  if (const auto* failure = std::get_if<RegisterUseFailure>(&ssa)) {
    if (failure->kind == RegisterUseError::kResourceLimit) throw Error::kResourceLimit;
    if (failure->kind == RegisterUseError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kOrigin;
  }
  throw Error::kResourceLimit;
}

State Literal(const ScalarValue& value) {
  const auto* special = std::get_if<SpecialValue>(&value);
  return special && *special == SpecialValue::kUndefined ? State::kUndefined : State::kOther;
}

bool RegisterOperand(const ScalarValue& value) {
  return std::holds_alternative<Accumulator>(value) || std::holds_alternative<abc::RegisterId>(value);
}

bool ConstructsReceiver(const SemanticOperation& operation) {
  return std::holds_alternative<SuperRange>(operation) || std::holds_alternative<SuperSpread>(operation) ||
      std::holds_alternative<SuperForward>(operation);
}

class ReceiverProof {
 public:
  ReceiverProof(const ValueProgram& graph, const PhasedValueInput& input, TreeCheckBudget& budget)
      : graph_(graph), input_(input), budget_(budget) {}

  void Index(std::span<const CapturePreservation> preserved,
      const CellPlan* working_cells, std::span<const FunctionBinding> children) {
    const auto& flow = input_.flow;
    budget_.Array(before_, flow.instructions.size());
    budget_.Array(commits_, flow.instructions.size());
    bool lexical = false;
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
      budget_.Step();
      const auto& node = flow.nodes[i];
      const auto& instruction = Instruction(flow, {i});
      if (node.phase == ExceptionPhase::kCatch) continue;
      auto& original = node.phase == ExceptionPhase::kBefore ? before_ : commits_;
      Require(!original[node.instruction.value], Error::kOrigin);
      original[node.instruction.value] = ExceptionNodeId{i};
      lexical |= std::holds_alternative<LexicalLoad>(instruction.operation);
    }
    const auto locals = lexical || !children.empty() ?
        LocalValues(graph_, input_, before_, commits_, preserved, working_cells, children, budget_) :
        std::nullopt;
    const auto registers = input_.ssa.Values();
    const auto cells = locals ? locals->ssa.Values() : std::span<const RegisterValue>{};
    Require(registers.size() <= UINT32_MAX && cells.size() <= UINT32_MAX - registers.size(), Error::kResourceLimit);
    budget_.Array(states_, registers.size() + cells.size());
    std::vector<DerivedValueEdge> equations;
    Reserve(equations, states_.size() + input_.ssa.AllInputs().size() +
        (locals ? locals->ssa.AllInputs().size() : 0), budget_);
    const auto source = [&](std::size_t i) {
      Require(i < before_.size() && before_[i], Error::kOrigin);
      budget_.Step(1 + std::bit_width(input_.ssa.AllReads().size()));
      return input_.ssa.Reads(*before_[i]);
    };
    for (std::size_t v = 0; v < registers.size(); ++v) {
      budget_.Step();
      const auto& value = registers[v];
      if (std::holds_alternative<PhiValue>(value.origin)) continue;
      auto& state = states_[v];
      state = State::kOther;
      if (std::holds_alternative<MethodEntry>(value.origin)) {
        const auto* slot = std::get_if<abc::RegisterId>(&value.slot);
        if (slot && input_.frame.this_value == *slot) state = State::kUndefined;
        if (slot && input_.frame.function == *slot) state = State::kConstructor;
        if (slot && input_.frame.new_target == *slot) state = State::kNewTarget;
        continue;
      }
      const auto* definition = std::get_if<InstructionValue>(&value.origin);
      if (!definition) continue;
      const ExceptionNodeId node{definition->instruction.value};
      const auto& instruction = Instruction(flow, node);
      if (flow.nodes[node.value].phase != ExceptionPhase::kCommit) continue;
      const auto site = flow.nodes[node.value].instruction.value;
      const auto& op = instruction.operation;
      if (ConstructsReceiver(op)) {
        state = State::kSuper;
      } else if (const auto* assignment = std::get_if<ScalarAssignment>(&op)) {
        if (const auto* scalar = std::get_if<ScalarValue>(&assignment->expression)) {
          if (RegisterOperand(*scalar) && instruction.effects.normal == LanguageEffect::kNone &&
              instruction.effects.exceptional == ExceptionalCompletion::kImpossible) {
            const auto reads = source(site);
            Require(reads.size() == 1, Error::kOrigin);
            equations.push_back({reads[0].value.value, v});
            state = State::kBottom;
          } else state = Literal(*scalar);
        }
      } else if (locals && std::holds_alternative<LexicalLoad>(op)) {
        Require(before_[site].has_value(), Error::kOrigin);
        budget_.Step(1 + std::bit_width(locals->ssa.AllReads().size()));
        const auto reads = locals->ssa.Reads(locals->phase_sites[before_[site]->value]);
        if (!reads.empty()) {
          Require(reads.size() == 1 && reads[0].value.value < cells.size(), Error::kOrigin);
          equations.push_back({registers.size() + reads[0].value.value, v});
          state = State::kBottom;
        }
      }
    }
    for (const auto& arm : input_.ssa.AllInputs()) {
      budget_.Step();
      equations.push_back({arm.value.value, arm.phi.value});
    }
    for (std::size_t v = 0; v < cells.size(); ++v) {
      budget_.Step();
      const auto& value = cells[v];
      if (std::holds_alternative<PhiValue>(value.origin)) continue;
      const auto* definition = std::get_if<InstructionValue>(&value.origin);
      if (!definition) { states_[registers.size() + v] = State::kOther; continue; }
      Require(locals && definition->instruction.value < locals->original_nodes.size(), Error::kOrigin);
      const auto node = locals->original_nodes[definition->instruction.value];
      Require(std::holds_alternative<LexicalStore>(Instruction(flow, node).operation) &&
          flow.nodes[node.value].phase == ExceptionPhase::kCommit, Error::kOrigin);
      const auto reads = source(flow.nodes[node.value].instruction.value);
      Require(reads.size() == 1, Error::kOrigin);
      equations.push_back({reads[0].value.value, registers.size() + v});
    }
    if (locals) for (const auto& arm : locals->ssa.AllInputs()) {
      budget_.Step();
      equations.push_back({registers.size() + arm.value.value, registers.size() + arm.phi.value});
    }
    SolveDerivedValueStates(states_, equations, budget_);
    if (!locals) return;
    const auto receiver_cell = IndexLexicalReceiver(*locals);
    if (locals->captures.empty()) return;
    Reserve(captures_, locals->captures.size(), budget_);
    for (const auto& read : locals->captures) {
      // The binding protocol proves this cell agrees with the native receiver.
      // ProvePaths tracks the successful edges of guards and still requires
      // the receiver to be initialized at creation with no later replacement.
      budget_.Step();
      if (receiver_cell && receiver_cell->value == read.cell.value) {
        captures_.push_back(read);
        continue;
      }
      budget_.Step(1 + std::bit_width(locals->ssa.AllReads().size()));
      const auto value = locals->ssa.Reads(read.site);
      Require(value.size() == 1 && value.front().value.value < cells.size(), Error::kOrigin);
      if (states_[registers.size() + value.front().value.value] == State::kSuper)
        captures_.push_back(read);
    }
    if (captures_.empty()) return;
    capture_cell_count_ = locals->cells.size();
    Reserve(other_writes_, cells.size(), budget_);
    for (std::size_t v = 0; v < cells.size(); ++v) {
      budget_.Step();
      const auto* definition = std::get_if<InstructionValue>(&cells[v].origin);
      if (!definition || states_[registers.size() + v] == State::kSuper) continue;
      const auto* slot = std::get_if<abc::RegisterId>(&cells[v].slot);
      Require(slot && slot->value < capture_cell_count_ &&
          definition->instruction.value < locals->original_nodes.size(), Error::kOrigin);
      other_writes_.push_back({locals->original_nodes[definition->instruction.value], {slot->value}});
    }
  }

  DerivedProjection Check(const FunctionContext& owner, std::vector<ReceiverCapture>& receiver_captures,
                          std::vector<UseId>& property_receivers,
                          std::span<const ConstructorReturnPort> return_ports) {
    const auto& flow = input_.flow;
    DerivedProjection result{graph_.revision, graph_.cfg_revision, {}};
    std::size_t calls = 0, forwards = 0, guards = 0, returns = 0, properties = 0;
    for (const auto& instruction : flow.instructions) {
      budget_.Step();
      calls += ConstructsReceiver(instruction.operation);
      forwards += std::holds_alternative<SuperForward>(instruction.operation);
      guards += std::holds_alternative<SuperCheck>(instruction.operation);
      returns += std::holds_alternative<ReturnOperation>(instruction.operation);
      properties += IsDerivedSuperProperty(instruction.operation);
    }
    Require(calls != 0, Error::kForwardingMissing);
    std::vector<bool> frame_changes;
    if (forwards) {
      auto inspected = InspectInvocationFrame(flow, input_.ssa, before_, graph_, owner, budget_.Remaining());
      if (const auto* error = std::get_if<Error>(&inspected)) throw *error;
      auto frame = std::get<InvocationFrameWrites>(std::move(inspected));
      budget_.Admit(frame.allocated_bytes, 1); budget_.Step(frame.work);
      frame_changes = std::move(frame.changes);
      result.form = DerivedConstructorForm::kInvocationRest;
    }
    Reserve(result.calls, calls, budget_);
    Reserve(result.guards, guards, budget_);
    Reserve(property_receivers, properties, budget_);
    auto identity = AnalyzeValueIdentities(graph_, budget_.Remaining());
    if (const auto* error = std::get_if<ValueSimplifyError>(&identity))
      throw *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit :
            *error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit : Error::kOperand;
    const auto& canonical = std::get<ValueIdentities>(identity);
    budget_.Step(canonical.work);
    budget_.Admit(canonical.allocated_bytes, 1);
    const auto retained = [&](std::size_t site) -> std::optional<OpId> {
      const auto id = graph_.input.sites[site];
      if (!id || id->value >= graph_.ops.size()) return std::nullopt;
      const auto& op = graph_.ops[id->value];
      const auto& instruction = flow.instructions[site];
      if (op.life != ValueLife::kLive || op.origin.value >= graph_.origins.size() ||
          op.first_use.value > graph_.uses.size() || op.use_count > graph_.uses.size() - op.first_use.value)
        return std::nullopt;
      const auto& origin = graph_.origins[op.origin.value];
      if (origin.site.value == site && origin.pc == instruction.pc && origin.original == instruction.origin &&
          origin.disposition == OriginDisposition::kRetained && op.normal == instruction.effects.normal &&
          op.before_throw == instruction.effects.before_throw && op.exceptional == instruction.effects.exceptional &&
          op.exception_cause == instruction.effects.exception_cause) return id;
      return std::nullopt;
    };
    const auto actual = [&](std::size_t site) {
      const auto id = retained(site);
      Require(id.has_value(), Error::kOrigin);
      return *id;
    };
    const auto matches_operand = [&](OpId id, std::uint32_t ordinal, SsaValueId original, OperandRole role,
                                    ReadPurpose purpose) {
      const auto& op = graph_.ops[id.value];
      if (ordinal >= op.use_count || original.value >= graph_.input.values.size()) return false;
      const auto& use = graph_.uses[op.first_use.value + ordinal];
      const auto* value = std::get_if<ValueId>(&use.operand);
      const auto expected = graph_.input.values[original.value];
      return use.owner == decltype(use.owner){id} && use.role == role && use.purpose == purpose &&
          use.life == ValueLife::kLive &&
          value && value->value < canonical.canonical.size() && expected.value < canonical.canonical.size() &&
          canonical.canonical[value->value] == canonical.canonical[expected.value];
    };
    const auto operand = [&](OpId id, std::uint32_t ordinal, SsaValueId original, OperandRole role,
                             ReadPurpose purpose = ReadPurpose::kOperand) {
      Require(matches_operand(id, ordinal, original, role, purpose), Error::kOperand);
    };
    for (std::size_t site = 0; site < flow.instructions.size(); ++site) {
      budget_.Step();
      const auto& op = flow.instructions[site].operation;
      if (const auto* range = std::get_if<SuperRange>(&op)) {
        const auto id = actual(site);
        const auto& work = graph_.ops[id.value];
        const auto* call = std::get_if<ValueSuperCall>(&work.operation);
        Require(call && work.result && range->callee == SuperCalleeSource::kInvocationFunction &&
            call->callee == range->callee && call->source == SuperArgumentSource::kExplicit &&
            call->arguments == range->count && call->cache_slot == range->cache_slot &&
            work.use_count == range->count, Error::kOrigin);
        const auto reads = Reads(site);
        Require(reads.size() == range->count, Error::kOperand);
        for (std::uint32_t argument = 0; argument < reads.size(); ++argument) {
          budget_.Step();
          operand(id, argument, reads[argument].value, OperandRole::kArgument);
        }
        result.calls.push_back(id);
      } else if (const auto* spread = std::get_if<SuperSpread>(&op)) {
        const auto id = actual(site);
        const auto& work = graph_.ops[id.value];
        const auto* call = std::get_if<ValueSuperSpread>(&work.operation);
        const auto reads = Reads(site);
        Require(call && work.result && work.use_count == 2 && call->cache_slot == spread->cache_slot &&
            reads.size() == 2 && states_[reads[0].value.value] == State::kConstructor, Error::kOperand);
        operand(id, 0, reads[0].value, OperandRole::kConstructor);
        operand(id, 1, reads[1].value, OperandRole::kInput);
        result.calls.push_back(id);
      } else if (const auto* returned = std::get_if<ReturnOperation>(&op)) {
        if (RegisterOperand(returned->value) && before_[site]) {
          const auto id = actual(site);
          const auto reads = Reads(site);
          Require(std::holds_alternative<ValueReturn>(graph_.ops[id.value].operation) &&
              graph_.ops[id.value].use_count == 1 && reads.size() == 1, Error::kOperand);
          operand(id, 0, reads[0].value, OperandRole::kReturnValue);
        }
      } else if (std::holds_alternative<SuperForward>(op)) {
        const auto id = actual(site);
        const auto& work = graph_.ops[id.value];
        const auto* call = std::get_if<ValueSuperCall>(&work.operation);
        const auto reads = Reads(site);
        Require(call && call->source == SuperArgumentSource::kInvocationFrame &&
            call->callee == SuperCalleeSource::kInvocationFunction && !call->arguments && !call->cache_slot &&
            work.result && work.use_count == 1 && reads.size() == 1 &&
            states_[reads.front().value.value] == State::kConstructor, Error::kOperand);
        operand(id, 0, reads.front().value, OperandRole::kConstructor, ReadPurpose::kProtocol);
        result.calls.push_back(id);
      } else if (const auto* check = std::get_if<SuperCheck>(&op)) {
        const auto id = actual(site);
        const auto& work = graph_.ops[id.value];
        const auto* guard = std::get_if<ValueSuperCheck>(&work.operation);
        const auto reads = Reads(site);
        Require(guard && guard->kind == check->kind && !work.result && work.use_count == 1 &&
            reads.size() == 1, Error::kOperand);
        operand(id, 0, reads[0].value, OperandRole::kGuardValue, ReadPurpose::kProtocol);
        if (check->kind == SuperCheckKind::kRequireUninitialized)
          Require(lexical_bindings_.empty()
              ? states_[reads[0].value.value] == State::kUndefined
              : receiver_events_[before_[site]->value] == ReceiverEvent::kBindingCheck, Error::kOperand);
        result.guards.push_back(id);
      } else if (before_[site] && IsDerivedSuperProperty(op)) {
        const auto reads = Reads(site);
        if (reads.empty() || states_[reads.front().value.value] != State::kSuper) continue;
        const auto id = retained(site);
        // A combined or eliminated property still goes through the ordinary tree check.
        if (id && matches_operand(*id, 0, reads.front().value, OperandRole::kBase, ReadPurpose::kOperand))
          property_receivers.push_back(graph_.ops[id->value].first_use);
      }
    }
    std::vector<OpId> implicit_guards;
    if (!return_ports.empty()) {
      result.native.emplace();
      Reserve(implicit_guards, return_ports.size(), budget_);
      Reserve(result.native->implicit_returns, return_ports.size(), budget_);
      const auto at = [&](ExceptionNodeId node) {
        Require(node.value < flow.nodes.size() && flow.nodes[node.value].phase == ExceptionPhase::kBefore,
            Error::kOrigin);
        return actual(flow.nodes[node.value].instruction.value);
      };
      const auto input = [&](OpId id, OperandRole role) {
        const auto& op = graph_.ops[id.value];
        Require(op.use_count == 1 && op.first_use.value < graph_.uses.size(), Error::kOperand);
        const auto& use = graph_.uses[op.first_use.value];
        const auto* value = std::get_if<ValueId>(&use.operand);
        Require(use.owner == decltype(use.owner){id} && use.role == role && value &&
            value->value < canonical.canonical.size(), Error::kOperand);
        return canonical.canonical[value->value];
      };
      for (const auto& port : return_ports) {
        budget_.Step();
        const auto guard = at(port.guard), completion = at(port.completion);
        const auto* check = std::get_if<ValueSuperCheck>(&graph_.ops[guard.value].operation);
        Require(check && check->kind == SuperCheckKind::kRequireInitialized &&
            std::holds_alternative<ValueReturn>(graph_.ops[completion.value].operation) &&
            !flow.nodes[port.guard.value].exception &&
            input(guard, OperandRole::kGuardValue) == input(completion, OperandRole::kReturnValue), Error::kOperand);
        implicit_guards.push_back(guard);
        result.native->implicit_returns.push_back(completion);
      }
      const auto less = [&](auto a, auto b) { budget_.Step(); return a < b; };
      std::ranges::sort(implicit_guards, less);
      std::ranges::sort(result.native->implicit_returns, less);
    }
    ProvePaths(result, receiver_captures, returns, frame_changes, canonical.canonical, implicit_guards);
    std::sort(result.calls.begin(), result.calls.end(), [&](auto a, auto b) { budget_.Step(); return a < b; });
    std::sort(result.guards.begin(), result.guards.end(), [&](auto a, auto b) { budget_.Step(); return a < b; });
    std::sort(property_receivers.begin(), property_receivers.end(), [&](auto a, auto b) { budget_.Step(); return a < b; });
    result.call = result.calls.front();
    return result;
  }

 private:
  enum class ReceiverEvent : std::uint8_t { kNone, kEntry, kBindingCheck, kBindingStore };
  struct ReceiverPosition {
    std::optional<ExceptionNodeId> previous;
    std::optional<ExceptionNodeId> segment;
    std::uint32_t order = 0;
  };

  // Stop at the original Phi/Catch. An SSA copy observes its reaching
  // definition, while a loop-carried Phi can observe a prior activation.
  SsaValueId RegisterRoot(SsaValueId value) const {
    const auto values = input_.ssa.Values();
    if (copy_roots_.empty()) budget_.Array(copy_roots_, values.size());
    const auto source = [&](SsaValueId id) -> std::optional<SsaValueId> {
      const auto* origin = std::get_if<InstructionValue>(&values[id.value].origin);
      if (!origin) return {};
      const ExceptionNodeId node{origin->instruction.value};
      const auto& phase = input_.flow.nodes[node.value];
      if (phase.phase != ExceptionPhase::kCommit) return {};
      const auto& instruction = Instruction(input_.flow, node);
      const auto* assignment = std::get_if<ScalarAssignment>(&instruction.operation);
      const auto* scalar = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
      if (!scalar || !RegisterOperand(*scalar) || instruction.effects.normal != LanguageEffect::kNone ||
          instruction.effects.exceptional != ExceptionalCompletion::kImpossible) return {};
      const auto operands = Reads(phase.instruction.value);
      Require(operands.size() == 1, Error::kOrigin);
      return operands.front().value;
    };
    auto id = value;
    std::size_t depth = 0;
    while (!copy_roots_[id.value]) {
      budget_.Step();
      const auto parent = source(id);
      if (!parent) { copy_roots_[id.value] = id; break; }
      Require(++depth <= values.size(), Error::kOrigin);
      id = *parent;
    }
    const auto root = *copy_roots_[id.value];
    while (value != id && !copy_roots_[value.value]) {
      budget_.Step();
      const auto parent = source(value);
      Require(parent.has_value(), Error::kOrigin);
      copy_roots_[value.value] = root;
      value = *parent;
    }
    return root;
  }

  std::optional<LocalCellId> IndexLexicalReceiver(const LocalValueIndex& locals) {
    const auto& flow = input_.flow;
    bool needed = false;
    std::size_t calls = 0;
    for (std::size_t site = 0; site < flow.instructions.size(); ++site) {
      budget_.Step();
      const auto& op = flow.instructions[site].operation;
      calls += ConstructsReceiver(op);
      if (const auto* check = std::get_if<SuperCheck>(&op);
          check && check->kind == SuperCheckKind::kRequireUninitialized) {
        const auto reads = Reads(site);
        if (reads.size() == 1 && states_[reads[0].value.value] != State::kUndefined) needed = true;
      }
    }
    if (!needed || !calls) return {};

    const auto values = input_.ssa.Values();
    const auto loaded_cell = [&](ExceptionNodeId commit) -> std::optional<abc::RegisterId> {
      const auto& node = flow.nodes[commit.value];
      if (node.phase != ExceptionPhase::kCommit ||
          !std::holds_alternative<LexicalLoad>(Instruction(flow, commit).operation)) return {};
      budget_.Step(1 + std::bit_width(locals.ssa.AllReads().size()));
      const auto load = before_[node.instruction.value];
      if (!load) return {};
      const auto loaded = locals.ssa.Reads(locals.phase_sites[load->value]);
      if (loaded.size() == 1)
        if (const auto* cell = std::get_if<abc::RegisterId>(&locals.ssa.Values()[loaded.front().value.value].slot))
          return *cell;
      return {};
    };
    const auto value_node = [&](SsaValueId id) -> std::optional<ExceptionNodeId> {
      if (const auto* def = std::get_if<InstructionValue>(&values[RegisterRoot(id).value].origin))
        return ExceptionNodeId{def->instruction.value};
      return {};
    };
    std::optional<abc::RegisterId> carrier;
    for (std::size_t site = 0; site < flow.instructions.size(); ++site) {
      budget_.Step();
      const auto* check = std::get_if<SuperCheck>(&flow.instructions[site].operation);
      if (!check || check->kind != SuperCheckKind::kRequireUninitialized) continue;
      const auto reads = Reads(site);
      Require(reads.size() == 1, Error::kOperand);
      const auto def = value_node(reads.front().value);
      const auto cell = def ? loaded_cell(*def) : std::nullopt;
      Require(cell && (!carrier || carrier == cell), Error::kOperand);
      carrier = cell;
    }
    Require(carrier.has_value(), Error::kOperand);
    const auto is_carrier = [&](const RegisterValue& value) {
      const auto* cell = std::get_if<abc::RegisterId>(&value.slot);
      return cell && *cell == *carrier;
    };

    const auto normal_exit = [](const ExceptionNode& node) -> std::optional<ExceptionNodeId> {
      std::optional<ExceptionNodeId> target;
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        if (node.successors[e].kind == ExceptionArcKind::kException) continue;
        if (target) return {};
        target = node.successors[e].target;
      }
      return target;
    };
    budget_.Array(receiver_positions_, flow.nodes.size());
    budget_.Array(receiver_events_, flow.nodes.size());
    Require(carrier->value < locals.cells.size(), Error::kOrigin);
    const auto owner = locals.cells[carrier->value].environment.value;
    Require(owner < locals.allocations.size() && locals.allocations[owner], Error::kOrigin);
    const auto allocation = locals.allocations[owner]->value;
    Require(allocation < commits_.size() && commits_[allocation], Error::kOrigin);
    receiver_events_[commits_[allocation]->value] = ReceiverEvent::kEntry;
    std::vector<std::uint8_t> incoming;
    budget_.Array(incoming, flow.nodes.size());
    for (const auto& node : flow.nodes) for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      budget_.Step();
      auto& count = incoming[node.successors[e].target.value];
      if (count < 2) ++count;
    }
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
      budget_.Step();
      const auto next = normal_exit(flow.nodes[i]);
      if (next && incoming[next->value] == 1) receiver_positions_[next->value].previous = ExceptionNodeId{i};
    }
    const auto next = [&](ExceptionNodeId at) {
      budget_.Step();
      const auto target = normal_exit(flow.nodes[at.value]);
      Require(target && receiver_positions_[target->value].previous == at, Error::kOperand);
      return *target;
    };
    const auto harmless = [&](ExceptionNodeId at) {
      const auto& instruction = Instruction(flow, at);
      if (instruction.effects.exceptional != ExceptionalCompletion::kImpossible) return false;
      if (instruction.effects.normal == LanguageEffect::kNone) return true;
      const auto commit = commits_[flow.nodes[at.value].instruction.value];
      return commit && loaded_cell(*commit) == carrier;
    };
    // Construction and binding are separate ports of native super. The
    // original must reach both in order, with no observation, bypass or
    // divergence between them. This route supports propagation to the same
    // caller. Handlers with stage-sensitive snapshots need a separate proof.
    Reserve(lexical_bindings_, calls, budget_);
    std::vector<std::optional<ExceptionNodeId>> visited;
    budget_.Array(visited, flow.nodes.size());
    const auto pass = [&](ExceptionNodeId at, ExceptionNodeId call) {
      Require(!visited[at.value] && harmless(at), Error::kOperand);
      visited[at.value] = call;
      return next(at);
    };
    for (std::size_t site = 0; site < flow.instructions.size(); ++site) {
      budget_.Step();
      if (!ConstructsReceiver(flow.instructions[site].operation)) continue;
      Require(before_[site] && commits_[site] && graph_.input.sites[site], Error::kOrigin);
      const auto& construction = flow.nodes[before_[site]->value].exception;
      Require(construction && !construction->target, Error::kOperand);
      const auto call = *commits_[site];
      auto at = next(call);
      for (;;) {
        const auto* check = std::get_if<SuperCheck>(&Instruction(flow, at).operation);
        if (flow.nodes[at.value].phase == ExceptionPhase::kBefore &&
            check && check->kind == SuperCheckKind::kRequireUninitialized) break;
        at = pass(at, call);
      }
      const auto guard_site = flow.nodes[at.value].instruction.value;
      const auto& binding = flow.nodes[at.value].exception;
      Require(binding && !binding->target && graph_.input.sites[guard_site] &&
              receiver_events_[at.value] == ReceiverEvent::kNone, Error::kOperand);
      const auto read = Reads(guard_site);
      const auto load = value_node(read.front().value);
      // The observed old receiver must be read on this exact call-to-bind
      // corridor, before any publication of the newly constructed object.
      Require(load && visited[load->value] == call, Error::kOperand);
      receiver_events_[at.value] = ReceiverEvent::kBindingCheck;
      lexical_bindings_.push_back({*graph_.input.sites[guard_site], *graph_.input.sites[site]});
      at = next(next(at)); // Original successful guard Commit.
      while (!std::holds_alternative<LexicalStore>(Instruction(flow, at).operation)) at = pass(at, call);
      const auto stored_site = flow.nodes[at.value].instruction.value;
      Require(flow.nodes[at.value].phase == ExceptionPhase::kBefore && commits_[stored_site] &&
              Instruction(flow, at).effects.exceptional == ExceptionalCompletion::kImpossible, Error::kOperand);
      const auto storage = *commits_[stored_site];
      Require(next(at) == storage, Error::kOperand);
      budget_.Step(1 + std::bit_width(locals.ssa.Values().size()));
      const auto write = locals.ssa.Write(locals.phase_sites[storage.value]);
      const auto stored = Reads(stored_site);
      Require(write && is_carrier(locals.ssa.Values()[write->value]) &&
              stored.size() == 1 && value_node(stored.front().value) == call &&
              receiver_events_[storage.value] == ReceiverEvent::kNone, Error::kOperand);
      receiver_events_[storage.value] = ReceiverEvent::kBindingStore;
    }

    for (const auto& write : locals.ssa.Values()) {
      budget_.Step();
      const auto* def = std::get_if<InstructionValue>(&write.origin);
      if (!def || !is_carrier(write)) continue;
      const auto node = locals.original_nodes[def->instruction.value];
      if (receiver_events_[node.value] == ReceiverEvent::kBindingStore) continue;
      const auto reads = Reads(flow.nodes[node.value].instruction.value);
      Require(reads.size() == 1 && states_[reads.front().value.value] == State::kUndefined, Error::kOperand);
      receiver_events_[node.value] = ReceiverEvent::kEntry;
    }
    budget_.Array(receiver_loads_, values.size());
    for (std::uint32_t i = 0; i < values.size(); ++i) {
      budget_.Step();
      const auto def = value_node({i});
      if (def && loaded_cell(*def) == carrier) receiver_loads_[i] = def;
    }
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
      budget_.Step();
      if (receiver_events_[i] == ReceiverEvent::kBindingStore || receiver_events_[i] == ReceiverEvent::kEntry)
        if (const auto succ = normal_exit(flow.nodes[i])) receiver_positions_[succ->value].previous.reset();
    }
    for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
      budget_.Step();
      if (receiver_positions_[i].previous) continue;
      auto at = ExceptionNodeId{i};
      for (std::uint32_t order = 0;; ++order) {
        budget_.Step();
        auto& position = receiver_positions_[at.value];
        Require(!position.segment, Error::kOrigin);
        position.segment = ExceptionNodeId{i};
        position.order = order;
        const auto target = normal_exit(flow.nodes[at.value]);
        if (!target || receiver_positions_[target->value].previous != at) break;
        at = *target;
      }
    }
    return LocalCellId{carrier->value};
  }

  bool CurrentLexicalReceiver(SsaValueId value, ExceptionNodeId reader) const {
    if (receiver_loads_.empty() || !receiver_loads_[value.value]) return false;
    const auto& read = receiver_positions_[reader.value];
    const auto& load = receiver_positions_[receiver_loads_[value.value]->value];
    return read.segment && read.segment == load.segment && read.order > load.order;
  }

  std::span<const SsaRead> Reads(std::size_t site) const {
    Require(site < before_.size() && before_[site], Error::kOrigin);
    budget_.Step(1 + std::bit_width(input_.ssa.AllReads().size()));
    return input_.ssa.Reads(*before_[site]);
  }

  void ProvePaths(DerivedProjection& result, std::vector<ReceiverCapture>& receiver_captures,
                  std::size_t returns, const std::vector<bool>& frame_changes,
                  std::span<const ValueId> canonical, std::span<const OpId> implicit_guards) const {
    constexpr auto before = static_cast<std::uint8_t>(ReceiverState::kUninitialized);
    constexpr auto after = static_cast<std::uint8_t>(ReceiverState::kInitialized);
    enum NewTargetState : std::uint8_t { kOriginal = 1, kReplaced = 2 };
    struct PathState {
      std::uint8_t receiver = 0;
      std::uint8_t new_target = 0;
      bool past_join = false;
      bool commit_after_join = false;
      bool frame_changed = false;
      bool operator==(const PathState&) const = default;
    };
    const auto& flow = input_.flow;
    std::vector<PathState> incoming;
    std::vector<ExceptionNodeId> pending;
    budget_.Array(incoming, flow.nodes.size());
    // Two alternatives per state, a mixed receiver and its later commit,
    // and one monotone dirty bit when forwarding reads the physical slots.
    const std::size_t changes = frame_changes.empty() ? 6 : 7;
    Require(flow.nodes.size() <= SIZE_MAX / changes, Error::kResourceLimit);
    Reserve(pending, flow.nodes.size() * changes, budget_);
    incoming[0] = {before, kOriginal};
    pending.push_back({0});
    const auto receiver_event = [&](ExceptionNodeId id) {
      return receiver_events_.empty() ? ReceiverEvent::kNone : receiver_events_[id.value];
    };
    const auto on_edge = [&](ExceptionNodeId id, const ExceptionNode& node, const SemanticOperation& operation,
                             std::uint8_t receiver, ExceptionArcKind edge) -> std::uint8_t {
      const auto event = receiver_event(id);
      if (event == ReceiverEvent::kBindingStore ||
          (lexical_bindings_.empty() && node.phase == ExceptionPhase::kCommit && ConstructsReceiver(operation))) return after;
      if (event == ReceiverEvent::kBindingCheck)
        return receiver & (edge == ExceptionArcKind::kException ? after : before);
      if (node.phase == ExceptionPhase::kBefore) {
        if (const auto* check = std::get_if<SuperCheck>(&operation)) {
          if (check->kind == SuperCheckKind::kRequireInitialized)
            return receiver & (edge == ExceptionArcKind::kException ? before : after);
          if (edge == ExceptionArcKind::kException) return 0;
        }
      }
      return receiver;
    };
    for (std::size_t i = 0; i < pending.size(); ++i) {
      budget_.Step();
      const auto id = pending[i];
      const auto& node = flow.nodes[id.value];
      const auto& instruction = Instruction(flow, id);
      const auto& operation = instruction.operation;
      auto state = incoming[id.value];
      state.past_join |= state.receiver == (before | after);
      if (receiver_event(id) == ReceiverEvent::kEntry || receiver_event(id) == ReceiverEvent::kBindingStore)
        Require(state.receiver == before, Error::kOperand);
      if (node.phase != ExceptionPhase::kCatch && ConstructsReceiver(operation)) {
        Require(!lexical_bindings_.empty() || state.receiver == before, Error::kForwardingRepeated);
        Require(state.new_target == kOriginal, Error::kForwardingNewTarget);
        if (std::holds_alternative<SuperForward>(operation))
          Require(!state.frame_changed, Error::kForwardingFrameChanged);
        if (node.phase == ExceptionPhase::kCommit) state.commit_after_join |= state.past_join;
      }
      if (!frame_changes.empty() && node.phase == ExceptionPhase::kCommit)
        state.frame_changed |= frame_changes[id.value];
      // The runtime reads the physical new.target slot, even when it is absent
      // from the call's explicit operands. Only a completed write can change
      // it. Copies of the original invocation value can restore it.
      const auto& write = instruction.effects.normal_registers.write;
      const auto* register_write = write ? std::get_if<abc::RegisterId>(&*write) : nullptr;
      if (node.phase == ExceptionPhase::kCommit && register_write &&
          *register_write == *input_.frame.new_target) {
        const auto value = input_.ssa.Write(id);
        Require(value && value->value < states_.size(), Error::kOrigin);
        state.new_target = states_[value->value] == State::kNewTarget ? kOriginal : kReplaced;
      }
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        budget_.Step();
        const auto& edge = node.successors[e];
        const auto receiver = on_edge(id, node, operation, state.receiver, edge.kind);
        if (!receiver) continue;
        Require(edge.target.value < incoming.size(), Error::kOrigin);
        auto& target = incoming[edge.target.value];
        const PathState joined{static_cast<std::uint8_t>(target.receiver | receiver),
                               static_cast<std::uint8_t>(target.new_target | state.new_target),
                               target.past_join || state.past_join,
                               target.commit_after_join || state.commit_after_join,
                               target.frame_changed || state.frame_changed};
        if (joined == target) continue;
        target = joined;
        pending.push_back(edge.target);
      }
    }
    // The edge transfer above is conditional on the original guard observing
    // the native receiver. Discharge that assumption on original SSA, using
    // the exact predecessor of each Phi input rather than its merged type.
    const auto values = input_.ssa.Values();
    enum class DemandKind { kReceiver, kExplicitResult };
    struct Demand { SsaValueId value; std::uint8_t receiver; DemandKind kind; };
    struct Demanded { std::uint8_t receiver = 0, result = 0; };
    std::optional<DerivedResultDomains> domains;
    const auto register_root = [&](SsaValueId id) { return RegisterRoot(id); };
    std::vector<Demanded> demanded;
    std::vector<Demand> demands;
    const auto require_value = [&](SsaValueId id, std::uint8_t receiver, bool newer_commit, DemandKind kind,
                                   ExceptionNodeId point, std::optional<std::uint8_t> edge = {}) {
      if (!receiver) return;
      if ((receiver == after && states_[id.value] == State::kSuper) ||
          (receiver == before && states_[id.value] == State::kUndefined)) return;
      if (kind == DemandKind::kExplicitResult && receiver == after) {
        const auto kinds = input_.values.Facts()[id.value];
        if (kinds.IsDefined()) return;
        if (kinds.IsLanguage()) {
          if (!domains) domains.emplace(graph_, input_, canonical, before_, commits_, states_, register_root, budget_);
          if (domains->Defined(RegisterRoot(id), point, edge)) return;
        }
      }
      Require(states_[id.value] == State::kOther, Error::kOperand);
      // A mixed Phi can serve the successful arm of a check. If a later
      // Commit can reach this use, the Phi's pre-Commit value may be stale.
      Require(!(receiver & after) || !newer_commit, Error::kOperand);
      if (demanded.empty()) {
        budget_.Array(demanded, values.size());
        // A value may need the before/after receiver separately from its
        // explicit result obligation. Grow the queue only for observed work.
        Reserve(demands, values.size(), budget_);
      }
      auto& seen = kind == DemandKind::kReceiver ? demanded[id.value].receiver : demanded[id.value].result;
      if ((seen & receiver) == receiver) return;
      seen |= receiver;
      if (demands.size() == demands.capacity()) {
        Require(demands.size() <= demands.max_size() / 2, Error::kResourceLimit);
        const auto previous = demands.capacity();
        Reserve(demands, previous * 2, budget_);
        budget_.Release(previous * sizeof(Demand));
      }
      demands.push_back({id, receiver, kind});
    };
    if (!lexical_bindings_.empty() || !implicit_guards.empty()) {
      if (!result.native) result.native.emplace();
      Reserve(result.native->reads, result.guards.size(), budget_);
      Reserve(result.native->bindings, lexical_bindings_.size(), budget_);
      result.native->bindings.assign(lexical_bindings_.begin(), lexical_bindings_.end());
      std::sort(result.native->bindings.begin(), result.native->bindings.end(), [&](const auto& a, const auto& b) {
        budget_.Step(); return a.guard < b.guard;
      });
    }
    for (std::size_t site = 0; site < flow.instructions.size(); ++site) {
      budget_.Step();
      if (!before_[site] || !incoming[before_[site]->value].receiver) continue;
      const auto& reached = incoming[before_[site]->value];
      const auto receiver = reached.receiver;
      const auto& operation = flow.instructions[site].operation;
      if (const auto* check = std::get_if<SuperCheck>(&operation);
          check && check->kind == SuperCheckKind::kRequireInitialized) {
        const auto value = Reads(site).front().value;
        if (!CurrentLexicalReceiver(value, *before_[site]))
          require_value(value, receiver, reached.commit_after_join, DemandKind::kReceiver, *before_[site]);
        const auto guard = *graph_.input.sites[site];
        budget_.Step(1 + std::bit_width(implicit_guards.size()));
        if ((receiver & before) && !std::ranges::binary_search(implicit_guards, guard)) {
          if (!result.native) {
            result.native.emplace();
            Reserve(result.native->reads, result.guards.size(), budget_);
          }
          result.native->reads.push_back(guard);
        }
      } else if (const auto* returned = std::get_if<ReturnOperation>(&operation)) {
        Require(receiver == after, Error::kForwardingMissing);
        const auto reads = Reads(site);
        Require(RegisterOperand(returned->value) && reads.size() == 1, Error::kForwardingReturn);
        if (!CurrentLexicalReceiver(reads.front().value, *before_[site])) {
          bool implicit = false;
          if (result.native && !result.native->implicit_returns.empty()) {
            budget_.Step(1 + std::bit_width(result.native->implicit_returns.size()));
            implicit = std::ranges::binary_search(result.native->implicit_returns, *graph_.input.sites[site]);
          }
          require_value(reads.front().value, after, reached.commit_after_join,
              implicit ? DemandKind::kReceiver : DemandKind::kExplicitResult, *before_[site]);
        }
      }
    }
    for (std::size_t i = 0; i < demands.size(); ++i) {
      budget_.Step();
      const auto [id, receiver, kind] = demands[i];
      const auto& origin = values[id.value].origin;
      if (const auto* phi = std::get_if<PhiValue>(&origin)) {
        const auto entry = incoming[phi->block.value].receiver;
        Require((entry & receiver) == receiver, Error::kOperand);
        for (const auto& input : input_.ssa.Inputs(id)) {
          budget_.Step();
          const auto* edge = std::get_if<SsaEdge>(&input.edge);
          if (!edge) { require_value(input.value, before, false, kind, {}); continue; }
          const auto source = edge->source.value;
          const auto& node = flow.nodes[source];
          const auto& reached = incoming[source];
          if (!reached.receiver) continue;
          const auto& operation = Instruction(flow, {source}).operation;
          const bool newer_commit = reached.commit_after_join ||
              (reached.past_join && node.phase == ExceptionPhase::kCommit && ConstructsReceiver(operation));
          require_value(input.value, on_edge(ExceptionNodeId{source}, node, operation, reached.receiver,
              node.successors[edge->successor].kind), newer_commit, kind, {source}, edge->successor);
        }
      } else {
        const auto* def = std::get_if<InstructionValue>(&origin);
        Require(def != nullptr, Error::kOperand);
        const ExceptionNodeId node{def->instruction.value};
        const auto& ins = Instruction(flow, node);
        const auto* assignment = std::get_if<ScalarAssignment>(&ins.operation);
        const auto* scalar = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
        Require(flow.nodes[node.value].phase == ExceptionPhase::kCommit && scalar &&
            RegisterOperand(*scalar) && ins.effects.normal == LanguageEffect::kNone &&
            ins.effects.exceptional == ExceptionalCompletion::kImpossible, Error::kOperand);
        const auto reads = Reads(flow.nodes[node.value].instruction.value);
        Require(reads.size() == 1, Error::kOperand);
        // The demand already checked freshness at the actual reader.
        // A pure transport cannot change either the value or that result.
        require_value(reads.front().value, receiver, false, kind, *before_[flow.nodes[node.value].instruction.value]);
      }
    }
    if (result.native) {
      auto& native = *result.native;
      Reserve(native.calls, result.calls.size(), budget_);
      native.calls.assign(result.calls.begin(), result.calls.end());
      Reserve(native.returns, returns, budget_);
      for (std::uint32_t i = 0; i < graph_.ops.size(); ++i) {
        budget_.Step(); const auto& op = graph_.ops[i];
        if (op.life != ValueLife::kLive || !std::holds_alternative<ValueReturn>(op.operation)) continue;
        Require(native.returns.size() < native.returns.capacity(), Error::kOrigin);
        native.returns.push_back({i});
      }
      const auto by_id = [&](auto a, auto b) { budget_.Step(); return a < b; };
      std::sort(native.calls.begin(), native.calls.end(), by_id);
      std::sort(native.reads.begin(), native.reads.end(), by_id);
      const auto end = std::remove_if(result.guards.begin(), result.guards.end(), [&](auto id) {
        budget_.Step(1 + std::bit_width(native.reads.size()));
        return std::ranges::binary_search(native.reads, id);
      });
      result.guards.erase(end, result.guards.end());
    }
    if (captures_.empty()) return;
    std::vector<std::uint8_t> changed;
    budget_.Array(changed, capture_cell_count_);
    // Captured cells stay live. A reaching receiver at creation is insufficient
    // if the parent can overwrite it later. Every certified creation follows
    // a successful super; no non-receiver store may commit in that state.
    // Child writes were independently excluded by the original capture proof.
    for (const auto& write : other_writes_) {
      budget_.Step();
      if (incoming[write.commit.value].receiver & after) changed[write.cell.value] = 1;
    }
    Reserve(receiver_captures, captures_.size(), budget_);
    for (const auto& read : captures_) {
      budget_.Step();
      if (incoming[read.before.value].receiver == after && !changed[read.cell.value])
        receiver_captures.push_back(read.capture);
    }
    std::sort(receiver_captures.begin(), receiver_captures.end(), [&](auto a, auto b) {
      budget_.Step();
      return a < b;
    });
  }

  mutable std::vector<std::optional<SsaValueId>> copy_roots_;
  const ValueProgram& graph_;
  const PhasedValueInput& input_;
  TreeCheckBudget& budget_;
  std::vector<std::optional<ExceptionNodeId>> before_, commits_;
  std::vector<State> states_;
  std::vector<ReceiverEvent> receiver_events_;
  std::vector<ReceiverPosition> receiver_positions_;
  std::vector<std::optional<ExceptionNodeId>> receiver_loads_;
  std::vector<DerivedBindingCheck> lexical_bindings_;
  struct OtherWrite {
    ExceptionNodeId commit;
    LocalCellId cell;
  };
  std::size_t capture_cell_count_ = 0;
  std::vector<CaptureRead> captures_;
  std::vector<OtherWrite> other_writes_;
};
}  // namespace

bool PhasedDerivedProjection::Matches(
    const FilePhasedFunction& owner, const analysis::ValueProgram& graph) const {
  return owner_ == &owner && &owner.Phases().Graph() == &graph &&
      revision_ == graph.revision && cfg_ == graph.cfg_revision;
}

std::variant<PhasedDerivedProjection, DerivedProjectionError> PhasedDerivedProjection::Prove(
    const FilePhasedFunction& function, const FunctionContext& owner,
    analysis::SemanticBudget allowance, const DerivedCaptureInput* captures,
    const CellPlan* cells, std::span<const FunctionBinding> children) {
  try {
    Require(owner.Callable() == CallableKind::kDerivedConstructor && owner.ConstructorSite() &&
        function.MatchesOwner(owner), Error::kOwner);
    const auto& graph = function.Phases().Graph();
    const auto input = function.Phases().TreeInput(function.Body()).input;
    Require(!input.flow.nodes.empty() && input.flow.nodes.size() <= UINT32_MAX &&
        graph.input.sites.size() == input.flow.instructions.size() &&
        graph.input.values.size() == input.ssa.Values().size() && input.frame == owner.Frame() &&
        input.frame.this_value && input.frame.function && input.frame.new_target, Error::kOrigin);
    TreeCheckBudget budget(allowance);
    budget.Admit(1, sizeof(PhasedDerivedProjection));
    CapturePreservations preserved;
    if (captures) {
      Require(captures->file.Size() == owner.Identity().file_size && !captures->file.CheckReadConsistency() &&
          captures->header.file_size == owner.Identity().file_size &&
          captures->header.profile == owner.Identity().profile &&
          captures->header.version == owner.Identity().abc_version &&
          captures->lookup.Find(owner.Target()) == owner.Position() &&
          owner.Position().value < captures->index.methods.size() &&
          captures->index.methods[owner.Position().value].offset == owner.Target() &&
          captures->index.methods[owner.Position().value].owner_offset == function.Record(), Error::kOwner);
      MethodConstants constants(captures->file, captures->header, captures->index, owner.Target(), {});
      auto checked = ProveCapturePreservation(function.Body(), constants, &captures->lookup, budget.Remaining());
      if (const auto* error = std::get_if<SourceFailure>(&checked))
        throw error->kind == SourceError::kResourceLimit ? Error::kResourceLimit : Error::kProtocol;
      preserved = std::get<CapturePreservations>(std::move(checked));
      budget.Admit(preserved.AllocatedBytes(), 1);
      budget.Step(preserved.work_units);
    }
    ReceiverProof proof(graph, input, budget);
    proof.Index(preserved.sites, cells, children);
    std::vector<ReceiverCapture> receivers;
    std::vector<UseId> property_receivers;
    auto result = proof.Check(owner, receivers, property_receivers, function.Phases().ConstructorReturns());
    result.work = budget.Work();
    return PhasedDerivedProjection(function, std::move(result), std::move(receivers), std::move(property_receivers));
  } catch (Error error) { return error; }
    catch (TreeStructureError error) {
      return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
    }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

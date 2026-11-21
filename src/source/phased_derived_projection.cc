#include "phased_derived_projection.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "../analysis/value_phi.h"
#include "abcd/source/capture_preservation.h"
#include "derived_value_states.h"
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

// The same sparse SSA builder used for registers handles one analysis slot
// per owned lexical cell. Explicit stores define only their Commit node.
// The ordinary phase local proof discharges initialization and capture
// preservation. No dominating-store witness is reused as a reaching value.
std::optional<RegisterSsa> LocalValues(const PhasedValueInput& input,
    std::span<const std::optional<ExceptionNodeId>> before,
    std::span<const std::optional<ExceptionNodeId>> commits,
    std::span<const CapturePreservation> preserved, TreeCheckBudget& budget) {
  const auto& flow = input.flow;
  auto verified = ProveExceptionLocals(flow, input.environments, budget.Remaining(),
                                       preserved, ClosureWrites::kUnknown);
  if (const auto* error = std::get_if<ExceptionLocalFailure>(&verified)) {
    if (error->kind == ExceptionLocalError::kResourceLimit) throw Error::kResourceLimit;
    // Register-backed receivers may still be proved. Unknown lexical origins
    // stay unknown and cannot justify dropping a receiver check.
    return {};
  }
  const auto& locals = std::get<ExceptionLocals>(verified);
  if (locals.plan.cells.empty()) return {};
  budget.Admit(locals.AllocatedBytes(), 1);
  budget.Step(locals.plan.work_units);
  NormalFlow topology;
  std::vector<RegisterSite> sites;
  budget.Array(topology.blocks, flow.nodes.size());
  budget.Array(sites, flow.nodes.size());
  for (std::uint32_t i = 0; i < flow.nodes.size(); ++i) {
    budget.Step();
    const auto& node = flow.nodes[i];
    const auto pc = Instruction(flow, {i}).pc;
    auto& block = topology.blocks[i];
    block.begin = block.end = pc;
    block.first_instruction = i;
    block.instruction_count = 1;
    sites[i].pc = pc;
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
      auto& effect = sites[before[i]->value].effect;
      Require(!effect.read_count, Error::kOrigin);
      effect.reads[0] = cell;
      effect.read_count = 1;
    } else {
      auto& effect = sites[commits[i]->value].effect;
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
    return std::move(*values);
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

class ReceiverProof {
 public:
  ReceiverProof(const ValueProgram& graph, const PhasedValueInput& input, TreeCheckBudget& budget)
      : graph_(graph), input_(input), budget_(budget) {}

  void Index(std::span<const CapturePreservation> preserved) {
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
    const auto locals = lexical ? LocalValues(input_, before_, commits_, preserved, budget_) : std::nullopt;
    const auto registers = input_.ssa.Values();
    const auto cells = locals ? locals->Values() : std::span<const RegisterValue>{};
    Require(registers.size() <= UINT32_MAX && cells.size() <= UINT32_MAX - registers.size(), Error::kResourceLimit);
    budget_.Array(states_, registers.size() + cells.size());
    std::vector<DerivedValueEdge> equations;
    Reserve(equations, states_.size() + input_.ssa.AllInputs().size() +
        (locals ? locals->AllInputs().size() : 0), budget_);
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
      if (std::holds_alternative<SuperRange>(op) || std::holds_alternative<SuperSpread>(op)) {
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
        budget_.Step(1 + std::bit_width(locals->AllReads().size()));
        const auto reads = locals->Reads({before_[site]->value});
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
      const ExceptionNodeId node{definition->instruction.value};
      Require(std::holds_alternative<LexicalStore>(Instruction(flow, node).operation) &&
          flow.nodes[node.value].phase == ExceptionPhase::kCommit, Error::kOrigin);
      const auto reads = source(flow.nodes[node.value].instruction.value);
      Require(reads.size() == 1, Error::kOrigin);
      equations.push_back({reads[0].value.value, registers.size() + v});
    }
    if (locals) for (const auto& arm : locals->AllInputs()) {
      budget_.Step();
      equations.push_back({registers.size() + arm.value.value, registers.size() + arm.phi.value});
    }
    SolveDerivedValueStates(states_, equations, budget_);
  }

  DerivedProjection Check() {
    const auto& flow = input_.flow;
    DerivedProjection result{graph_.revision, graph_.cfg_revision, {}};
    std::size_t calls = 0, guards = 0;
    for (const auto& instruction : flow.instructions) {
      budget_.Step();
      calls += std::holds_alternative<SuperRange>(instruction.operation) ||
          std::holds_alternative<SuperSpread>(instruction.operation);
      guards += std::holds_alternative<SuperCheck>(instruction.operation);
    }
    Require(calls != 0, Error::kForwardingMissing);
    Reserve(result.calls, calls, budget_);
    Reserve(result.guards, guards, budget_);
    auto identity = AnalyzeValueIdentities(graph_, budget_.Remaining());
    if (const auto* error = std::get_if<ValueSimplifyError>(&identity))
      throw *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit :
            *error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit : Error::kOperand;
    const auto& canonical = std::get<ValueIdentities>(identity);
    budget_.Step(canonical.work);
    budget_.Admit(canonical.allocated_bytes, 1);
    const auto actual = [&](std::size_t site) {
      Require(graph_.input.sites[site].has_value(), Error::kOrigin);
      const auto id = *graph_.input.sites[site];
      Require(id.value < graph_.ops.size(), Error::kOrigin);
      const auto& op = graph_.ops[id.value];
      const auto& instruction = flow.instructions[site];
      Require(op.life == ValueLife::kLive && op.origin.value < graph_.origins.size() &&
          op.first_use.value <= graph_.uses.size() && op.use_count <= graph_.uses.size() - op.first_use.value,
          Error::kOrigin);
      const auto& origin = graph_.origins[op.origin.value];
      Require(origin.site.value == site && origin.pc == instruction.pc && origin.original == instruction.origin &&
          origin.disposition == OriginDisposition::kRetained && op.normal == instruction.effects.normal &&
          op.before_throw == instruction.effects.before_throw && op.exceptional == instruction.effects.exceptional &&
          op.exception_cause == instruction.effects.exception_cause,
          Error::kOrigin);
      return id;
    };
    const auto operand = [&](OpId id, std::uint32_t ordinal, SsaValueId original, OperandRole role,
                             ReadPurpose purpose = ReadPurpose::kOperand) {
      const auto& op = graph_.ops[id.value];
      Require(ordinal < op.use_count && original.value < graph_.input.values.size(), Error::kOperand);
      const auto& use = graph_.uses[op.first_use.value + ordinal];
      const auto* value = std::get_if<ValueId>(&use.operand);
      const auto expected = graph_.input.values[original.value];
      Require(use.owner == decltype(use.owner){id} && use.role == role && use.purpose == purpose &&
          use.life == ValueLife::kLive &&
          value && value->value < canonical.canonical.size() && expected.value < canonical.canonical.size() &&
          canonical.canonical[value->value] == canonical.canonical[expected.value], Error::kOperand);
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
        throw Error::kForwardingHandlers;
      } else if (const auto* check = std::get_if<SuperCheck>(&op)) {
        const auto id = actual(site);
        const auto& work = graph_.ops[id.value];
        const auto* guard = std::get_if<ValueSuperCheck>(&work.operation);
        const auto reads = Reads(site);
        Require(guard && guard->kind == check->kind && !work.result && work.use_count == 1 &&
            reads.size() == 1, Error::kOperand);
        operand(id, 0, reads[0].value, OperandRole::kGuardValue, ReadPurpose::kProtocol);
        const auto state = states_[reads[0].value.value];
        Require(check->kind == SuperCheckKind::kNoop ||
            (check->kind == SuperCheckKind::kRequireInitialized && state == State::kSuper) ||
            (check->kind == SuperCheckKind::kRequireUninitialized && state == State::kUndefined), Error::kOperand);
        result.guards.push_back(id);
      }
    }
    ProvePaths();
    std::sort(result.calls.begin(), result.calls.end(), [&](auto a, auto b) { budget_.Step(); return a < b; });
    std::sort(result.guards.begin(), result.guards.end(), [&](auto a, auto b) { budget_.Step(); return a < b; });
    result.call = result.calls.front();
    return result;
  }

 private:
  std::span<const SsaRead> Reads(std::size_t site) const {
    Require(site < before_.size() && before_[site], Error::kOrigin);
    budget_.Step(1 + std::bit_width(input_.ssa.AllReads().size()));
    return input_.ssa.Reads(*before_[site]);
  }

  void ProvePaths() const {
    constexpr auto before = static_cast<std::uint8_t>(ReceiverState::kUninitialized);
    constexpr auto after = static_cast<std::uint8_t>(ReceiverState::kInitialized);
    enum NewTargetState : std::uint8_t { kOriginal = 1, kReplaced = 2 };
    struct PathState {
      std::uint8_t receiver = 0;
      std::uint8_t new_target = 0;
      bool operator==(const PathState&) const = default;
    };
    const auto& flow = input_.flow;
    std::vector<PathState> incoming;
    std::vector<ExceptionNodeId> pending;
    budget_.Array(incoming, flow.nodes.size());
    // Each of the two facts can learn at most two incoming alternatives.
    constexpr std::size_t kChanges = 4;
    Require(flow.nodes.size() <= SIZE_MAX / kChanges, Error::kResourceLimit);
    Reserve(pending, flow.nodes.size() * kChanges, budget_);
    incoming[0] = {before, kOriginal};
    pending.push_back({0});
    for (std::size_t i = 0; i < pending.size(); ++i) {
      budget_.Step();
      const auto id = pending[i];
      const auto& node = flow.nodes[id.value];
      const auto& instruction = Instruction(flow, id);
      const auto& operation = instruction.operation;
      auto state = incoming[id.value];
      if (node.phase != ExceptionPhase::kCatch &&
          (std::holds_alternative<SuperRange>(operation) || std::holds_alternative<SuperSpread>(operation))) {
        Require(state.receiver == before, Error::kForwardingRepeated);
        Require(state.new_target == kOriginal, Error::kForwardingNewTarget);
        if (node.phase == ExceptionPhase::kCommit) state.receiver = after;
      }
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
      if (node.phase == ExceptionPhase::kBefore) {
        if (const auto* check = std::get_if<SuperCheck>(&operation)) {
          if (check->kind == SuperCheckKind::kRequireInitialized)
            Require(state.receiver == after, Error::kOperand);
        }
        if (const auto* returned = std::get_if<ReturnOperation>(&operation)) {
          Require(state.receiver == after, Error::kForwardingMissing);
          const auto reads = Reads(node.instruction.value);
          Require(RegisterOperand(returned->value) && reads.size() == 1 &&
              states_[reads[0].value.value] == State::kSuper, Error::kForwardingReturn);
        }
      }
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        budget_.Step();
        const auto& edge = node.successors[e];
        if (node.phase == ExceptionPhase::kBefore && edge.kind == ExceptionArcKind::kException &&
            std::holds_alternative<SuperCheck>(operation)) continue;
        Require(edge.target.value < incoming.size(), Error::kOrigin);
        auto& target = incoming[edge.target.value];
        const PathState joined{static_cast<std::uint8_t>(target.receiver | state.receiver),
                               static_cast<std::uint8_t>(target.new_target | state.new_target)};
        if (joined == target) continue;
        target = joined;
        pending.push_back(edge.target);
      }
    }
  }

  const ValueProgram& graph_;
  const PhasedValueInput& input_;
  TreeCheckBudget& budget_;
  std::vector<std::optional<ExceptionNodeId>> before_, commits_;
  std::vector<State> states_;
};
}  // namespace

bool PhasedDerivedProjection::Matches(
    const FilePhasedFunction& owner, const analysis::ValueProgram& graph) const {
  return owner_ == &owner && &owner.Phases().Graph() == &graph &&
      revision_ == graph.revision && cfg_ == graph.cfg_revision;
}

std::variant<PhasedDerivedProjection, DerivedProjectionError> PhasedDerivedProjection::Prove(
    const FilePhasedFunction& function, const FunctionContext& owner,
    analysis::SemanticBudget allowance, const DerivedCaptureInput* captures) {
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
      Require(captures->file.Size() == owner.Identity().file_size && !captures->file.CheckUnchanged() &&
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
    proof.Index(preserved.sites);
    auto result = proof.Check();
    result.work = budget.Work();
    return PhasedDerivedProjection(function, std::move(result));
  } catch (Error error) { return error; }
    catch (TreeStructureError error) {
      return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
    }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

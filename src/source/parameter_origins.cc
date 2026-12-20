// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "parameter_origins.h"
#include "flow_components.h"
#include "abcd/analysis/exception_flow.h"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
using namespace analysis;
using Error = ParameterNameError;
enum class OriginKind : std::uint8_t { kBottom, kParameter, kOther };
struct Origin {
  OriginKind kind = OriginKind::kBottom;
  std::uint32_t parameter = 0;
  auto operator<=>(const Origin&) const = default;
};
Origin Join(Origin left, Origin right) {
  if (left.kind == OriginKind::kBottom) return right;
  if (right.kind == OriginKind::kBottom || left == right) return left;
  return {OriginKind::kOther};
}
// One row per value. Copies borrow a single source ID, phis borrow the
// contiguous input run already owned by RegisterSsa. No adjacency rebuild.
struct OriginRow {
  std::size_t first = SIZE_MAX;
  std::uint32_t parameter = 0;
  OriginKind kind = OriginKind::kBottom;
  bool copy : 1 = false;
  bool observed : 1 = false;
  bool named : 1 = false;
  bool inherited : 1 = false;
};
struct OriginInputs {
  std::span<const OriginRow> rows;
  std::span<const PhiInput> inputs;
  std::size_t Size() const { return rows.size(); }
  std::size_t First(std::uint32_t value) const { return rows[value].first; }
  std::size_t Next(std::uint32_t value, std::size_t edge) const {
    if (rows[value].copy || ++edge == inputs.size() || inputs[edge].phi.value != value)
      return SIZE_MAX;
    return edge;
  }
  std::uint32_t Target(std::uint32_t value, std::size_t edge) const {
    return rows[value].copy ? static_cast<std::uint32_t>(edge) : inputs[edge].value.value;
  }
};
// Emit the Before/Commit/Catch blocks directly in register-SSA order.
// Observations are read-only sites at the start of a Before block. The
// original read site immediately precedes its Commit, even with observations.
constexpr BlockId Before(std::uint32_t instruction) { return {2 * instruction}; }
constexpr BlockId Commit(std::uint32_t instruction) { return {2 * instruction + 1}; }
struct ParameterFlow {
  explicit ParameterFlow(PhaseArena& scratch)
      : sites(&scratch), queries(&scratch), copies(&scratch), unknown_before(&scratch) {}
  NormalFlow graph;
  std::pmr::vector<RegisterSite> sites;
  std::pmr::vector<InstructionId> queries;
  std::pmr::vector<std::uint8_t> copies;
  std::pmr::vector<std::uint8_t> unknown_before;
};
ParameterFlow BuildParameterFlow(const abc::FrameLayout& frame, const abc::MethodBody& body,
    abc::ProfileId profile, std::span<const ParameterObservation> observations, PhaseArena& scratch) {
  auto normal = BuildNormalFlow(body);
  const auto* graph = std::get_if<NormalFlow>(&normal);
  if (!graph) {
    if (std::get<FlowFailure>(normal).kind == FlowError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kUnproven;
  }
  auto selected = BuildExceptionDispatch(body, profile);
  const auto* dispatch = std::get_if<ExceptionDispatch>(&selected);
  if (!dispatch) {
    if (std::get<DispatchFailure>(selected).kind == DispatchError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kUnproven;
  }
  constexpr std::size_t kInstructionPhases = 2;  // Original Before/Commit timing.
  const auto count = body.instructions.size();
  constexpr auto kNodeLimit = std::numeric_limits<std::uint32_t>::max();
  if (body.handlers.size() > kNodeLimit || count > (kNodeLimit - body.handlers.size()) / kInstructionPhases)
    throw Error::kResourceLimit;
  const auto base = count * kInstructionPhases;
  const auto blocks = base + body.handlers.size();
  if (observations.size() > kNodeLimit - blocks) throw Error::kResourceLimit;
  // Count into row ends, then fill backwards to get stable row starts.
  std::pmr::vector<std::uint32_t> starts(count + 1, &scratch);
  for (const auto& item : observations) {
    if (item.instruction.value >= count || item.reg.value >= frame.registers)
      throw Error::kUnproven;
    ++starts[item.instruction.value];
  }
  for (std::size_t i = 1; i < starts.size(); ++i) starts[i] += starts[i - 1];
  std::pmr::vector<std::uint32_t> order(observations.size(), &scratch);
  for (auto i = observations.size(); i-- > 0;)
    order[--starts[observations[i].instruction.value]] = static_cast<std::uint32_t>(i);

  ParameterFlow result(scratch);
  result.graph.blocks.resize(blocks);
  result.queries.resize(observations.size());
  result.sites.reserve(blocks + observations.size());
  result.copies.resize(blocks + observations.size());
  std::pmr::vector<BlockId> opaque{&scratch};
  const auto start = [&](BlockId id, abc::CodeOffset pc) -> FlowBlock& {
    auto& block = result.graph.blocks[id.value];
    block.begin = block.end = pc;
    block.first_instruction = static_cast<std::uint32_t>(result.sites.size());
    block.instruction_count = 1;
    return block;
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto& instruction = body.instructions[i];
    const auto pc = instruction.offset;
    auto lifted = LiftSemanticInstruction(instruction, profile, frame.registers, &frame);
    const auto* known = std::get_if<SemanticInstruction>(&lifted);
    if (!known) {
      const auto kind = std::get<SemanticFailure>(lifted).kind;
      if (kind == SemanticError::kResourceLimit) throw Error::kResourceLimit;
      if (kind != SemanticError::kUnsupportedInstruction) throw Error::kUnproven;
    }
    if (!known || *abc::GetControlTransfer(instruction.decoded.opcode) == abc::ControlTransfer::kSuspend)
      opaque.push_back(Before(i));
    auto& entry = start(Before(i), pc);
    for (auto p = starts[i]; p < starts[i + 1]; ++p) {
      const auto q = order[p];
      result.queries[q] = InstructionId{static_cast<std::uint32_t>(result.sites.size())};
      RegisterEffect observation;
      observation.read_count = 1;
      observation.reads[0] = observations[q].reg;
      result.sites.push_back({pc, observation});
      ++entry.instruction_count;
    }
    RegisterEffect read, write;
    if (known) {
      read = known->effects.normal_registers;
      write.write = read.write;
      read.write.reset();
    }
    result.sites.push_back({pc, read});
    const auto completion = known ? known->effects.exceptional : ExceptionalCompletion::kMayThrow;
    if (completion != ExceptionalCompletion::kAlwaysThrow)
      entry.successors[entry.successor_count++] = {Commit(i), FlowEdgeKind::kTaken};
    if (completion != ExceptionalCompletion::kImpossible) {
      if (const auto target = dispatch->Find(pc))
        entry.successors[entry.successor_count++] = {{static_cast<std::uint32_t>(base + target->handler.value)},
            FlowEdgeKind::kTaken};
    }
    start(Commit(i), pc);
    const auto* copy = known ? std::get_if<ScalarAssignment>(&known->operation) : nullptr;
    const auto* source = copy ? std::get_if<ScalarValue>(&copy->expression) : nullptr;
    result.copies[result.sites.size()] = source && (std::holds_alternative<Accumulator>(*source) ||
                                                  std::holds_alternative<abc::RegisterId>(*source));
    result.sites.push_back({pc, write});
  }
  for (std::size_t h = 0; h < body.handlers.size(); ++h) {
    const auto pc = body.handlers[h].offset;
    const auto found = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
        [](const abc::BodyInstruction& instruction, abc::CodeOffset target) { return instruction.offset < target; });
    if (found == body.instructions.end() || found->offset != pc) throw Error::kUnproven;
    auto& node = start({static_cast<std::uint32_t>(base + h)}, pc);
    node.successor_count = 1;
    node.successors[0] = {Before(static_cast<std::uint32_t>(found - body.instructions.begin())),
                          FlowEdgeKind::kTaken};
    RegisterEffect caught;
    caught.write = Accumulator{};
    result.sites.push_back({pc, caught});
  }
  for (const auto& block : graph->blocks) {
    for (std::uint32_t i = block.first_instruction; i < block.first_instruction + block.instruction_count; ++i) {
      auto& exit = result.graph.blocks[Commit(i).value];
      if (i + 1 < block.first_instruction + block.instruction_count) {
        exit.successor_count = 1;
        exit.successors[0] = {Before(i + 1), FlowEdgeKind::kTaken};
      } else {
        exit.successor_count = block.successor_count;
        for (std::size_t e = 0; e < block.successor_count; ++e)
          exit.successors[e] = {Before(graph->blocks[block.successors[e].target.value].first_instruction),
              block.successors[e].kind == FlowEdgeKind::kFallthrough ?
                  FlowEdgeKind::kFallthrough : FlowEdgeKind::kTaken};
      }
    }
  }
  // Unknown semantics invalidate entry-origin facts only after they execute,
  // along all original control/dispatch paths. Earlier observations survive
  // unless a real backedge/handler path can return with unknown frame state.
  // This is not a fabricated NoOperation or a whitelist of source producers.
  if (opaque.empty()) return result;
  result.unknown_before.resize(result.graph.blocks.size());
  std::pmr::vector<BlockId> pending{&scratch};
  pending.reserve(result.graph.blocks.size());
  std::pmr::vector<std::uint8_t> reachable(result.graph.blocks.size(), &scratch);
  reachable[0] = 1; pending.push_back({0});
  for (std::size_t head = 0; head < pending.size(); ++head) {
    const auto& node = result.graph.blocks[pending[head].value];
    for (std::size_t e = 0; e < node.successor_count; ++e) {
      const auto target = node.successors[e].target;
      if (!reachable[target.value]) { reachable[target.value] = 1; pending.push_back(target); }
    }
  }
  pending.clear();
  const auto mark = [&](BlockId id) {
    if (!result.unknown_before[id.value]) {
      result.unknown_before[id.value] = 1; pending.push_back(id);
    }
  };
  for (const auto id : opaque) if (reachable[id.value]) {
    const auto& node = result.graph.blocks[id.value];
    for (std::size_t e = 0; e < node.successor_count; ++e) mark(node.successors[e].target);
  }
  for (std::size_t head = 0; head < pending.size(); ++head) {
    const auto& node = result.graph.blocks[pending[head].value];
    for (std::size_t e = 0; e < node.successor_count; ++e) mark(node.successors[e].target);
  }
  return result;
}
}
std::variant<ObservedParameters, Error> ObserveParameters(
    const abc::FrameLayout& frame, const abc::MethodBody& body, abc::ProfileId profile,
    std::span<const ParameterObservation> observations) {
  try {
    PhaseArena scratch;
    const auto flow = BuildParameterFlow(frame, body, profile, observations, scratch);
    // Queries add no definition or language effect. The shared pruned SSA
    // supplies precisely the joins demanded by actual reads and observations.
    auto built = RegisterSsa::BuildSites(flow.sites, flow.graph, frame.registers);
    const auto* ssa = std::get_if<RegisterSsa>(&built);
    if (!ssa) {
      if (const auto* failure = std::get_if<RegisterUseFailure>(&built))
        if (failure->kind == RegisterUseError::kResourceLimit) return Error::kResourceLimit;
      if (const auto* failure = std::get_if<IdfError>(&built))
        if (*failure == IdfError::kResourceLimit) return Error::kResourceLimit;
      if (const auto* failure = std::get_if<DominatorError>(&built))
        if (*failure == DominatorError::kResourceLimit) return Error::kResourceLimit;
      if (const auto* failure = std::get_if<SsaError>(&built))
        if (*failure == SsaError::kResourceLimit) return Error::kResourceLimit;
      return Error::kUnproven;
    }
    std::pmr::vector<OriginRow> rows(ssa->ValueCount(), &scratch);
    const OriginInputs graph_inputs{rows, ssa->AllInputs()};
    std::size_t phi = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto value = ssa->ValueAt(i);
      auto& row = rows[i];
      if (std::holds_alternative<MethodEntry>(value.origin)) {
        const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
        if (reg && reg->value >= frame.first_parameter.value &&
            reg->value - frame.first_parameter.value < frame.parameters) {
          row.kind = OriginKind::kParameter;
          row.parameter = reg->value - frame.first_parameter.value;
        } else row.kind = OriginKind::kOther;
        continue;
      }
      if (std::holds_alternative<PhiValue>(value.origin)) {
        if (phi < graph_inputs.inputs.size() && graph_inputs.inputs[phi].phi.value == i) {
          row.first = phi;
          do { ++phi; } while (phi < graph_inputs.inputs.size() && graph_inputs.inputs[phi].phi.value == i);
        }
        continue;
      }
      const auto& definition = std::get<InstructionValue>(value.origin);
      const auto site = definition.instruction.value;
      if (flow.copies[site]) {
        const auto reads = ssa->Reads({site - 1});
        if (reads.size() != 1) return Error::kUnproven;
        row.first = reads.front().value.value;
        row.copy = true;
      } else row.kind = OriginKind::kOther;
    }
    if (phi != graph_inputs.inputs.size()) return Error::kUnproven;

    // Record each eligible observation once. Until publication result holds
    // SSA IDs, including multiple observations of the same definition.
    ObservedParameters result(flow.queries.size());
    for (std::size_t i = 0; i < flow.queries.size(); ++i) {
      const auto reads = ssa->Reads(flow.queries[i]);
      if (reads.empty()) continue;
      if (reads.size() != 1) return Error::kUnproven;
      if (!flow.unknown_before.empty() && flow.unknown_before[Before(observations[i].instruction.value).value])
        continue;
      const auto id = reads.front().value.value;
      rows[id].observed = true;
      result[i] = id;
    }
    // The graph points from a copy/phi to its inputs. Tarjan emits the
    // upstream components first. All members agree on the join of external
    // origins. Internal edges see bottom and no published name until the
    // entire group is ready, so a cycle cannot name itself as its ancestor.
    VisitFlowComponents(graph_inputs, [&](std::span<const std::uint32_t> members) {
      Origin joined;
      bool observed = false;
      bool inherited = false;
      for (const auto id : members) {
        const auto& row = rows[id];
        joined = Join(joined, {row.kind, row.parameter});
        observed |= row.observed;
        for (auto e = graph_inputs.First(id); e != SIZE_MAX; e = graph_inputs.Next(id, e)) {
          const auto& source = rows[graph_inputs.Target(id, e)];
          joined = Join(joined, {source.kind, source.parameter});
          inherited |= source.named;
        }
      }
      for (const auto id : members) {
        auto& row = rows[id];
        row.kind = joined.kind;
        row.parameter = joined.parameter;
        row.inherited = inherited;
        row.named = inherited || (observed && joined.kind == OriginKind::kParameter);
      }
    });
    for (auto& id : result) if (id) {
      const auto& row = rows[*id];
      if (row.kind == OriginKind::kParameter && !row.inherited) id = row.parameter;
      else id.reset();
    }
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}

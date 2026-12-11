// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/local_ssa.h"
#include "abcd/analysis/block_order.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <tuple>

#include "abcd/analysis/semantic_ir.h"
#include "abcd/analysis/linear_lexicals.h"
#include "capture_writes.h"

namespace abcd::analysis {
namespace {
constexpr std::uint8_t kKnownWriter = 1;
constexpr std::uint8_t kUnknownCapture = 2;
std::variant<LocalSsa, LocalSsaError> BuildLocalSsa(
    const abc::MethodBody& body, const NormalFlow& graph,
    const RegisterSsa& registers, std::uint64_t frame_size,
    abc::ProfileId profile, IdfBudget budget,
    std::uint64_t work, std::span<const CapturePreservation> preserved,
    std::span<const SemanticInstruction> semantics,
    const EnvironmentFlow* bound) {
  using Error = LocalSsaError;
  if (!body.tries.empty() || !body.handlers.empty()) return Error::kControlFlow;
  try {
    auto remaining_work = work;
    const auto charge = [&](std::uint64_t amount = 1) {
      if (amount > remaining_work) throw Error::kResourceLimit;
      remaining_work -= amount;
    };
    // Allocation identity needs a single activation. A backwards PC does not
    // prove repetition; the shared reachable DAG proof owns that obligation.
    for (const auto& block : graph.blocks) charge(3 * (1 + block.successor_count));
    auto ordered = OrderAcyclicBlocks(graph, {}, {budget.bytes});
    if (const auto* error = std::get_if<OrderError>(&ordered))
      return *error == OrderError::kResourceLimit ? Error::kResourceLimit : Error::kControlFlow;
    const auto& order = std::get<BlockOrder>(ordered);
    if (order.work.allocated_bytes > budget.bytes) return Error::kResourceLimit;
    budget.bytes -= order.work.allocated_bytes;
    std::optional<EnvironmentFlow> environments;
    if (!bound) {
      auto analyzed = AnalyzeEnvironments(body, graph, frame_size, {budget.bytes});
      if (const auto* error = std::get_if<EnvironmentFlowFailure>(&analyzed))
        return error->kind == EnvironmentFlowError::kResourceLimit
                   ? Error::kResourceLimit : Error::kEnvironment;
      environments.emplace(std::get<EnvironmentFlow>(std::move(analyzed)));
      bound = &*environments;
      if (bound->allocated_bytes > budget.bytes) return Error::kResourceLimit;
      budget.bytes -= bound->allocated_bytes;
      charge(bound->instruction_visits);
    }
    if ((!semantics.empty() && semantics.size() != body.instructions.size()) ||
        bound->before.size() != body.instructions.size())
      return Error::kInstruction;
    if (bound->bindings.size() > budget.bytes / sizeof(LocalCell))
      return Error::kResourceLimit;
    std::vector<LocalCell> cells;
    cells.reserve(bound->bindings.size());
    if (cells.capacity() > budget.bytes / sizeof(LocalCell)) return Error::kResourceLimit;
    budget.bytes -= cells.capacity() * sizeof(LocalCell);
    for (const auto& site : bound->bindings) {
      charge();
      if (const auto* owner = std::get_if<EnvironmentId>(&site.binding.environment))
        cells.push_back({*owner, site.binding.slot});
    }
    std::sort(cells.begin(), cells.end(), [&](auto a, auto b) {
      charge();
      return LocalCellKey(a) < LocalCellKey(b);
    });
    cells.erase(std::unique(cells.begin(), cells.end(), [&](auto a, auto b) {
      charge();
      return LocalCellKey(a) == LocalCellKey(b);
    }), cells.end());
    if (cells.size() > UINT32_MAX ||
        body.instructions.size() > UINT32_MAX ||
        body.instructions.size() > budget.bytes / sizeof(RegisterSite))
      return Error::kResourceLimit;
    std::vector<RegisterSite> sites(body.instructions.size());
    if (sites.capacity() > budget.bytes / sizeof(RegisterSite)) return Error::kResourceLimit;
    budget.bytes -= sites.capacity() * sizeof(RegisterSite);
    if (sites.size() > budget.bytes / sizeof(LocalReadState)) return Error::kResourceLimit;
    std::vector<LocalReadState> read_states(sites.size());
    if (read_states.capacity() > budget.bytes / sizeof(LocalReadState)) return Error::kResourceLimit;
    budget.bytes -= read_states.capacity() * sizeof(LocalReadState);
    if (sites.size() > budget.bytes / sizeof(std::optional<InstructionRank>)) return Error::kResourceLimit;
    std::vector<std::optional<InstructionRank>> site_order(sites.size());
    if (site_order.capacity() > budget.bytes / sizeof(std::optional<InstructionRank>)) return Error::kResourceLimit;
    budget.bytes -= site_order.capacity() * sizeof(std::optional<InstructionRank>);
    if (registers.Values().size() > UINT32_MAX ||
        registers.Values().size() > budget.bytes) return Error::kResourceLimit;
    std::vector<std::uint8_t> environment_values(registers.Values().size());
    if (environment_values.capacity() > budget.bytes) return Error::kResourceLimit;
    budget.bytes -= environment_values.capacity();
    std::optional<InstructionId> unpreserved_capture;
    std::vector<std::uint8_t> capture_writes;
    std::size_t preservation = 0;
    for (std::size_t i = 1; i < preserved.size(); ++i)
      if (preserved[i - 1].pc >= preserved[i].pc) return Error::kInstruction;
    std::size_t binding = 0;
    for (std::size_t i = 0; i < sites.size(); ++i) {
      charge();
      const auto& instruction = body.instructions[i];
      sites[i].pc = instruction.offset;
      // No implicit bytecode rewriting: this effect program only describes
      // accesses to cell bindings, never the instruction's VM register effect.
      std::optional<SemanticInstruction> lifted;
      if (semantics.empty()) {
        auto decoded = LiftSemanticInstruction(instruction, profile, frame_size);
        auto* semantic = std::get_if<SemanticInstruction>(&decoded);
        if (!semantic) return Error::kInstruction;
        lifted.emplace(std::move(*semantic));
      }
      const auto* semantic = lifted ? &*lifted : &semantics[i];
      if (semantic->pc != instruction.offset) return Error::kInstruction;
      const auto& operation = semantic->operation;
      if (std::holds_alternative<CurrentEnvironment>(operation))
        return Error::kEnvironment;
      if (std::holds_alternative<PushEnvironment>(operation)) {
        const auto value = registers.Write(InstructionId{static_cast<std::uint32_t>(i)});
        if (value) {
          if (value->value >= environment_values.size()) return Error::kInstruction;
          environment_values[value->value] = 1;
        } else if (bound->before[i]) {
          return Error::kInstruction;
        }
      }
      // Literal buffers can install method templates capturing the current
      // environment too. Without decoded literal evidence, both object and
      // array buffers are barriers, even when this particular buffer is plain.
      const bool capture = std::holds_alternative<FunctionCreation>(operation) ||
                           std::holds_alternative<ClassCreation>(operation) ||
                           std::holds_alternative<BufferedObjectCreation>(operation) ||
                           std::holds_alternative<BufferedArrayCreation>(operation);
      const CapturePreservation* effect = nullptr;
      if (preservation < preserved.size() && preserved[preservation].pc <= instruction.offset) {
        if (!capture || preserved[preservation].pc != instruction.offset)
          return Error::kInstruction;
        effect = &preserved[preservation++];
      }
      if (capture && bound->before[i]) {
        if (!effect) {
          if (!unpreserved_capture) unpreserved_capture = InstructionId{static_cast<std::uint32_t>(i)};
          read_states[i] = LocalReadState::kUnknownCapture;
        } else if (!effect->writes.empty() && !cells.empty()) {
          if (capture_writes.empty()) {
            if (cells.size() > budget.bytes) return Error::kResourceLimit;
            capture_writes.resize(cells.size());
            if (capture_writes.capacity() > budget.bytes) return Error::kResourceLimit;
            budget.bytes -= capture_writes.capacity();
          }
          if (!MarkCaptureWrites(bound->environments, *bound->before[i],
                                 effect->writes, cells, capture_writes, charge))
            return Error::kEnvironment;
          read_states[i] = LocalReadState::kKnownWriter;
        }
      }
      if (binding >= bound->bindings.size() || bound->bindings[binding].instruction != i)
        continue;
      const auto& site = bound->bindings[binding++];
      const auto* owner = std::get_if<EnvironmentId>(&site.binding.environment);
      if (!owner) continue;
      const LocalCell cell{*owner, site.binding.slot};
      const auto found = std::lower_bound(cells.begin(), cells.end(), cell,
          [&](auto a, auto b) { charge(); return LocalCellKey(a) < LocalCellKey(b); });
      if (found == cells.end() || LocalCellKey(*found) != LocalCellKey(cell)) return Error::kEnvironment;
      const abc::RegisterId slot{static_cast<std::uint32_t>(found - cells.begin())};
      if (std::holds_alternative<LexicalLoad>(operation)) {
        sites[i].effect.reads[0] = slot;
        sites[i].effect.read_count = 1;
      } else if (std::holds_alternative<LexicalStore>(operation)) {
        sites[i].effect.write = slot;
      } else {
        return Error::kInstruction;
      }
    }
    if (preservation != preserved.size()) return Error::kInstruction;
    if (graph.blocks.size() > budget.bytes) return Error::kResourceLimit;
    std::vector<std::uint8_t> exposed(graph.blocks.size());
    if (exposed.capacity() > budget.bytes) return Error::kResourceLimit;
    budget.bytes -= exposed.capacity();
    // The reachable DAG carries exposure to unknown and known writers in one
    // pass. The method-wide union bounds known writes after any such writer.
    // This may conservatively join unrelated paths, with no per-cell CFG walk.
    std::uint32_t rank = 0;
    for (const auto id : order.blocks) {
      charge(); const auto& block = graph.blocks[id.value];
      auto captured = exposed[id.value];
      if (block.first_instruction > sites.size() ||
          block.instruction_count > sites.size() - block.first_instruction) return Error::kInstruction;
      for (std::size_t i = block.first_instruction;
          i < std::size_t(block.first_instruction) + block.instruction_count; ++i) {
        charge();
        const auto read = sites[i].effect.read_count && !capture_writes.empty() &&
            capture_writes[std::get<abc::RegisterId>(sites[i].effect.reads[0]).value];
        const auto barrier = read_states[i];
        const bool exposed_read = (captured & kUnknownCapture) || ((captured & kKnownWriter) && read);
        read_states[i] = exposed_read ? LocalReadState::kExposed : LocalReadState::kPreserved;
        site_order[i] = InstructionRank{rank++};
        if (barrier == LocalReadState::kUnknownCapture) captured |= kUnknownCapture;
        if (barrier == LocalReadState::kKnownWriter) captured |= kKnownWriter;
      }
      for (std::size_t e = 0; e < block.successor_count; ++e) {
        charge(); exposed[block.successors[e].target.value] |= captured;
      }
    }
    // Reject even a private copy of a raw environment identity; admitting
    // copy chains would require a separate escape proof. Phi inputs count as
    // uses even when the phi result is otherwise dead.
    for (const auto& read : registers.AllReads()) {
      charge();
      if (read.value.value >= environment_values.size()) return Error::kInstruction;
      if (environment_values[read.value.value]) return Error::kEnvironment;
    }
    for (std::size_t i = 0; i < registers.Values().size(); ++i) {
      charge();
      if (!std::holds_alternative<PhiValue>(registers.Values()[i].origin)) continue;
      for (const auto& input : registers.Inputs(SsaValueId{static_cast<std::uint32_t>(i)})) {
        charge();
        if (input.value.value >= environment_values.size()) return Error::kInstruction;
        if (environment_values[input.value.value]) return Error::kEnvironment;
      }
    }
    std::vector<LocalCaptureWrite> written;
    if (!capture_writes.empty()) {
      std::size_t count = 0;
      for (auto writes : capture_writes) { charge(); count += writes; }
      if (count > budget.bytes / sizeof(LocalCaptureWrite)) return Error::kResourceLimit;
      written.reserve(count);
      if (written.capacity() > budget.bytes / sizeof(LocalCaptureWrite)) return Error::kResourceLimit;
      budget.bytes -= written.capacity() * sizeof(LocalCaptureWrite);
      for (std::size_t c = 0; c < cells.size(); ++c) {
        charge();
        if (!capture_writes[c]) continue;
        const auto& cell = cells[c];
        if (cell.environment.value >= bound->allocations.size()) return Error::kEnvironment;
        const auto& allocation = bound->allocations[cell.environment.value];
        if (allocation.environment != cell.environment) return Error::kEnvironment;
        written.push_back({InstructionId{allocation.instruction}, cell.slot});
      }
      std::sort(written.begin(), written.end(), [&](const auto& a, const auto& b) {
        charge();
        return std::tie(a.allocation.value, a.slot.value) < std::tie(b.allocation.value, b.slot.value);
      });
    }
    IdfQuota quota{remaining_work};
    auto built = RegisterSsa::BuildSites(sites, graph, cells.size(), quota, budget);
    auto* values = std::get_if<RegisterSsa>(&built);
    if (!values) {
      if (const auto* error = std::get_if<RegisterUseFailure>(&built))
        return error->kind == RegisterUseError::kResourceLimit ||
                       error->kind == RegisterUseError::kWorkLimit
                   ? Error::kResourceLimit : Error::kInstruction;
      if (const auto* error = std::get_if<IdfError>(&built))
        return *error == IdfError::kResourceLimit || *error == IdfError::kWorkLimit
                   ? Error::kResourceLimit : Error::kControlFlow;
      if (const auto* error = std::get_if<DominatorError>(&built))
        return *error == DominatorError::kResourceLimit
                   ? Error::kResourceLimit : Error::kControlFlow;
      return Error::kResourceLimit;  // SsaError has only byte/work exhaustion.
    }
    charge(quota.Consumed());
    return LocalSsa{std::move(*values), unpreserved_capture, std::move(written),
                    std::move(read_states), std::move(site_order), work - remaining_work};
  } catch (LocalSsaError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace

std::variant<LocalSsa, LocalSsaError> BuildLocalSsa(
    const abc::MethodBody& body, const NormalFlow& graph, const RegisterSsa& registers,
    std::uint64_t frame_size, abc::ProfileId profile, IdfBudget budget,
    std::uint64_t work, std::span<const CapturePreservation> preserved) {
  return BuildLocalSsa(body, graph, registers, frame_size, profile, budget,
                       work, preserved, {}, nullptr);
}

std::variant<LocalSsa, LocalSsaError> BuildLocalSsa(
    const abc::MethodBody& body, const SemanticMethod& method,
    const EnvironmentFlow& environments, std::uint64_t frame_size,
    IdfBudget budget, std::uint64_t work,
    std::span<const CapturePreservation> preserved) {
  if (method.instructions.size() != body.instructions.size())
    return LocalSsaError::kInstruction;
  return BuildLocalSsa(body, method.flow, method.ssa, frame_size, abc::ProfileId::kUnknown,
                       budget, work, preserved, method.instructions, &environments);
}
}  // namespace abcd::analysis

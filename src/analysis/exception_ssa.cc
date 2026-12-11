// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/exception_ssa.h"
#include "abcd/analysis/hole_guard.h"
#include "idf_scratch.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace abcd::analysis {
std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
ExceptionSsa::BuildRegisters(const ExceptionFlow& flow,
    std::uint64_t frame_size, PhaseRegisters registers, IdfQuota& quota, IdfBudget budget,
    DominatorTree* dominance) {
  const auto consumed = quota.Consumed();
  const auto count = flow.nodes.size();
  constexpr auto kSiteBytes = sizeof(RegisterSite);
  if (count > UINT32_MAX || count > budget.bytes / kSiteBytes)
    return SsaError::kResourceLimit;
  try {
    std::vector<RegisterSite> sites;
    bool local_guard = false;
    sites.reserve(count);
    if (sites.capacity() > budget.bytes / kSiteBytes)
      return SsaError::kResourceLimit;
    for (std::size_t i = 0; i < count; ++i) {
      if (!quota.Take(1)) return SsaError::kWorkLimit;
      const auto& node = flow.nodes[i];
      if (node.instruction.value >= flow.instructions.size())
        return RegisterUseFailure{RegisterUseError::kInvalidGraph, {}};
      const auto& instruction = flow.instructions[node.instruction.value];
      if (dominance && node.exception && node.exception->target &&
          AccumulatorGuard(std::get_if<HoleGuard>(&instruction.operation))) local_guard = true;
      const auto effect = registers(instruction, node.phase);
      if (!effect) return RegisterUseFailure{RegisterUseError::kInvalidGraph, instruction.pc};
      sites.push_back({instruction.pc, *effect});
    }
    const auto retained = sites.capacity() * kSiteBytes;
    auto built = RegisterSsa::BuildPhases(sites, flow, {}, frame_size, quota,
                                         {budget.bytes - retained}, local_guard ? dominance : nullptr);
    if (auto* value = std::get_if<RegisterSsa>(&built)) {
      value->work.peak_bytes += retained;
      value->work.units = quota.Consumed() - consumed;
    }
    return built;
  } catch (const std::bad_alloc&) { return SsaError::kResourceLimit;
  } catch (const std::length_error&) { return SsaError::kResourceLimit; }
}

std::variant<ExceptionSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
ExceptionSsa::Build(const ExceptionFlow& flow, std::uint64_t frame_size,
                    IdfQuota& quota, IdfBudget budget) {
  const auto effects = [](const SemanticInstruction& instruction, ExceptionPhase phase)
      -> std::optional<RegisterEffect> {
    RegisterEffect effect;
    switch (phase) {
      case ExceptionPhase::kBefore:
        effect = instruction.effects.normal_registers;
        effect.write.reset();
        break;
      case ExceptionPhase::kCommit:
        effect.write = instruction.effects.normal_registers.write;
        break;
      case ExceptionPhase::kCatch:
        effect.write = Accumulator{};
        break;
    }
    return effect;
  };
  DominatorTree dominance;
  auto built = BuildRegisters(flow, frame_size, effects, quota, budget, &dominance);
  return std::visit([&](auto&& value)
      -> std::variant<ExceptionSsa, RegisterUseFailure, IdfError, DominatorError, SsaError> {
    using T = std::remove_cvref_t<decltype(value)>;
    if constexpr (std::is_same_v<T, RegisterSsa>) {
      ExceptionSsa result{std::move(value)};
      try {
        if (!dominance.nodes.empty()) result.IndexGuardCopies(flow, dominance, quota, budget);
        return result;
      } catch (const detail::IdfWorkLimit&) { return SsaError::kWorkLimit; }
        catch (const std::bad_alloc&) { return SsaError::kResourceLimit; }
        catch (const std::length_error&) { return SsaError::kResourceLimit; }
    } else return value;
  }, std::move(built));
}

bool ExceptionSsa::HiddenGuardCopies(InstructionId load, InstructionId guard) const {
  return std::binary_search(hidden_.begin(), hidden_.end(), std::pair{load, guard});
}

// Reuse the renaming tree while it is live. A single-predecessor catch
// can read a spill directly, without an exceptional phi. Conversely a
// later throw after the guard commits may safely carry the same spill.
void ExceptionSsa::IndexGuardCopies(const ExceptionFlow& flow, const DominatorTree& dom,
                                    IdfQuota& quota, IdfBudget budget) {
  const auto charge = [&](std::size_t units) {
    if (!quota.Take(units)) throw detail::IdfWorkLimit{};
    registers_.work.units += units;
  };
  detail::IdfScratch scratch{budget.bytes};
  scratch.Retain(registers_.AllocatedBytes());
  scratch.Retain(dom.nodes.capacity() * sizeof(DominatorNode));
  struct Sites { std::optional<ExceptionNodeId> before, commit; };
  struct Pair { InstructionId load, guard; ExceptionNodeId success; bool exposed = false; };
  std::pmr::vector<Sites> sites(flow.instructions.size(), {}, &scratch);
  std::pmr::vector<Pair> pairs{&scratch};
  std::pmr::vector<std::optional<std::size_t>> owners{&scratch};
  charge(flow.nodes.size() + sites.size());
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    const auto& node = flow.nodes[n];
    auto& site = sites[node.instruction.value];
    if (node.phase == ExceptionPhase::kBefore) site.before = ExceptionNodeId{n};
    if (node.phase == ExceptionPhase::kCommit) site.commit = ExceptionNodeId{n};
  }
  charge(sites.size());
  for (std::size_t i = 0; i < sites.size(); ++i) {
    const auto& op = flow.instructions[i].operation;
    if (!std::holds_alternative<SendableLoad>(op) && !std::holds_alternative<ModuleLoad>(op)) continue;
    auto end = i + 1;
    while (end < sites.size() &&
           AccumulatorCopy(std::get_if<ScalarAssignment>(&flow.instructions[end].operation))) ++end;
    charge(end - i);
    if (end == i + 1 || end == sites.size() || !sites[i].commit || !sites[end].before ||
        !sites[end].commit || !AccumulatorGuard(std::get_if<HoleGuard>(&flow.instructions[end].operation))) continue;
    const auto& guard = flow.nodes[sites[end].before->value];
    if (!guard.exception || !guard.exception->target) continue;
    charge(std::bit_width(Values().size()) + 1);
    const auto result = Write(*sites[i].commit);
    if (!result) continue;
    if (owners.empty()) { charge(Values().size()); owners.resize(Values().size()); }
    const auto index = pairs.size();
    pairs.push_back({{static_cast<std::uint32_t>(i)}, {static_cast<std::uint32_t>(end)}, *sites[end].commit});
    for (auto k = i + 1; k < end; ++k) {
      charge(std::bit_width(AllReads().size()) + std::bit_width(Values().size()) + 1);
      if (!sites[k].before || !sites[k].commit) { pairs.back().exposed = true; break; }
      const auto reads = Reads(*sites[k].before);
      const auto written = Write(*sites[k].commit);
      if (reads.size() != 1 || !written) { pairs.back().exposed = true; break; }
      const auto source = reads.front().value;
      if (source == result || owners[source.value] == index) owners[written->value] = index;
    }
  }
  if (!pairs.empty()) {
    charge(AllReads().size() + AllInputs().size() + pairs.size());
    for (const auto& read : AllReads()) {
      const auto owner = owners[read.value.value];
      if (!owner) continue;
      auto& pair = pairs[*owner];
      const auto at = flow.nodes[read.instruction.value].instruction;
      if (pair.load < at && at < pair.guard) continue;
      if (!dom.Dominates({pair.success.value}, {read.instruction.value})) pair.exposed = true;
    }
    for (const auto& input : AllInputs()) {
      const auto owner = owners[input.value.value];
      if (!owner) continue;
      auto& pair = pairs[*owner];
      const auto* edge = std::get_if<SsaEdge>(&input.edge);
      if (!edge || !dom.Dominates({pair.success.value}, edge->source)) pair.exposed = true;
    }
    scratch.Retain(pairs.size() * sizeof(hidden_.front()));
    hidden_.reserve(pairs.size());
    scratch.Retain((hidden_.capacity() - pairs.size()) * sizeof(hidden_.front()));
    for (const auto& pair : pairs) if (!pair.exposed) hidden_.emplace_back(pair.load, pair.guard);
  }
  registers_.work.peak_bytes = std::max(registers_.work.peak_bytes, scratch.Peak());
}
}  // namespace abcd::analysis

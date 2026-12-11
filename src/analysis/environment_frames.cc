// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/exception_ssa.h"

#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "phase_environment.h"

namespace abcd::analysis {
namespace {
using Error = EnvironmentFrameError;
using detail::FrameTransition;
constexpr abc::RegisterId kCurrentFrame{0};
static_assert(kMaxNormalSuccessors <= std::numeric_limits<std::uint8_t>::digits);

std::optional<RegisterEffect> FrameRegisters(const SemanticInstruction& instruction,
                                             ExceptionPhase phase) {
  const auto change = detail::EnvironmentTransition(instruction, phase);
  if (!change) return {};
  RegisterEffect effect;
  effect.reads[effect.read_count++] = kCurrentFrame;
  if (*change != FrameTransition::kRetain) effect.write = kCurrentFrame;
  return effect;
}

template<class T>
Error FrameError(const T& error) {
  if constexpr (std::is_enum_v<T>) {
    if constexpr (requires { T::kResourceLimit; })
      if (error == T::kResourceLimit) return Error::kResourceLimit;
    if constexpr (requires { T::kWorkLimit; })
      if (error == T::kWorkLimit) return Error::kWorkLimit;
  }
  return Error::kInput;
}

bool ReserveBytes(std::size_t& bytes, std::size_t count, std::size_t width) {
  if (count > bytes / width) return false;
  bytes -= count * width;
  return true;
}
bool TakeWork(std::uint64_t& work, std::uint64_t count = 1) {
  if (count > work) return false;
  work -= count;
  return true;
}
}  // namespace

std::optional<EnvironmentFrameId> EnvironmentFrames::Before(ExceptionNodeId phase) const {
  return phase.value < phases_.size() ? phases_[phase.value].before : State{};
}

std::optional<EnvironmentFrameId> EnvironmentFrames::After(ExceptionNodeId phase) const {
  return phase.value < phases_.size() ? phases_[phase.value].after : State{};
}

std::span<const EnvironmentFrameInput> EnvironmentFrames::Inputs(EnvironmentFrameId id) const {
  if (id.value >= definitions_.size()) return {};
  const auto* phi = std::get_if<EnvironmentFramePhi>(&definitions_[id.value]);
  return phi ? std::span(inputs_).subspan(phi->first_input, phi->input_count)
             : std::span<const EnvironmentFrameInput>{};
}

std::size_t EnvironmentFrames::AllocatedBytes() const {
  return phases_.capacity() * sizeof(Phase) +
      definitions_.capacity() * sizeof(EnvironmentFrameDefinition) +
      inputs_.capacity() * sizeof(EnvironmentFrameInput) +
      anchors_.capacity() * sizeof(Anchor) +
      local_frames_.capacity() * sizeof(LocalFrame) +
      (ancestry_ ? ancestry_->AllocatedBytes() : 0) +
      observations_.capacity() * sizeof(EnvironmentFrameObservation);
}

std::variant<EnvironmentFrames, EnvironmentFrameError> EnvironmentFrames::Build(
    const ExceptionFlow& flow, SemanticBudget budget) {
  try {
    EnvironmentFrames frames;
    auto work = budget.work;
    {
      IdfQuota ssa_work{work};
      auto lifted = ExceptionSsa::BuildRegisters(flow, 1, FrameRegisters, ssa_work, {budget.bytes});
      work -= ssa_work.Consumed();
      const auto* ssa = std::get_if<RegisterSsa>(&lifted);
      if (!ssa) return std::visit([](const auto& error) { return FrameError(error); }, lifted);
      const auto values = ssa->Values();
      if (values.size() > UINT32_MAX || ssa->AllInputs().size() > UINT32_MAX)
        return Error::kResourceLimit;
      auto bytes = budget.bytes;
      if (!ReserveBytes(bytes, ssa->AllocatedBytes(), 1) ||
          !ReserveBytes(bytes, flow.nodes.size(), sizeof(Phase)) ||
          !ReserveBytes(bytes, values.size(), sizeof(EnvironmentFrameDefinition)) ||
          !ReserveBytes(bytes, ssa->AllInputs().size(), sizeof(EnvironmentFrameInput)))
        return Error::kResourceLimit;
      if (!TakeWork(work, flow.nodes.size()) || !TakeWork(work, values.size()) ||
          !TakeWork(work, ssa->AllReads().size()) || !TakeWork(work, ssa->AllInputs().size()))
        return Error::kWorkLimit;
      frames.phases_.resize(flow.nodes.size());
      frames.definitions_.resize(values.size());
      frames.inputs_.reserve(ssa->AllInputs().size());
      for (const auto& read : ssa->AllReads()) {
        const EnvironmentFrameId id{read.value.value};
        frames.phases_[read.instruction.value] = {id, id};
      }
      for (std::uint32_t v = 0; v < values.size(); ++v) {
        auto& definition = frames.definitions_[v];
        if (const auto* phi = std::get_if<PhiValue>(&values[v].origin)) {
          definition = EnvironmentFramePhi{{phi->block.value}};
        } else if (const auto* origin = std::get_if<InstructionValue>(&values[v].origin)) {
          const ExceptionNodeId id{origin->instruction.value};
          const auto& node = flow.nodes[id.value];
          const auto change = detail::EnvironmentTransition(flow.instructions[node.instruction.value], node.phase);
          auto& phase = frames.phases_[id.value];
          if (!phase.before || !change || *change == FrameTransition::kRetain) return Error::kCorrespondence;
          definition = *change == FrameTransition::kPush
              ? EnvironmentFrameDefinition{EnvironmentFramePush{id, *phase.before,
                    std::get<PushEnvironment>(flow.instructions[node.instruction.value].operation).slots}}
              : EnvironmentFrameDefinition{EnvironmentFramePop{id, *phase.before}};
          phase.after = EnvironmentFrameId{v};
        }
      }
      for (const auto& input : ssa->AllInputs()) {
        auto& phi = std::get<EnvironmentFramePhi>(frames.definitions_[input.phi.value]);
        if (phi.input_count == 0)
          phi.first_input = static_cast<std::uint32_t>(frames.inputs_.size());
        const auto* edge = std::get_if<SsaEdge>(&input.edge);
        std::variant<EnvironmentFrameEntry, EnvironmentFrameEdge> incoming{EnvironmentFrameEntry{}};
        if (edge) {
          const auto& arc = flow.nodes[edge->source.value].successors[edge->successor];
          incoming = EnvironmentFrameEdge{{edge->source.value}, edge->successor, arc.kind};
        }
        frames.inputs_.push_back({incoming, {input.value.value}});
        ++phi.input_count;
      }
      if (frames.AllocatedBytes() > budget.bytes - ssa->AllocatedBytes())
        return Error::kResourceLimit;
    }
    const auto observed = frames.BuildObservations(flow, {budget.bytes, work});
    if (const auto* failure = std::get_if<Error>(&observed)) return *failure;
    work -= std::get<std::uint64_t>(observed);
    const auto verified = frames.Verify(flow, {budget.bytes, work});
    if (const auto* failure = std::get_if<Error>(&verified)) return *failure;
    frames.work_ = budget.work - work + std::get<std::uint64_t>(verified);
    return frames;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::Verify(
    const ExceptionFlow& flow, SemanticBudget budget) const {
  const auto count = flow.nodes.size();
  if (!count || phases_.size() != count || !phases_[0].before) return Error::kCorrespondence;
  auto bytes = budget.bytes;
  if (!ReserveBytes(bytes, AllocatedBytes(), 1) ||
      !ReserveBytes(bytes, count, sizeof(ExceptionNodeId) + 2 * sizeof(std::uint8_t)))
    return Error::kResourceLimit;
  auto work = budget.work;
  try {
    if (!TakeWork(work, count)) return Error::kWorkLimit;
    std::vector<ExceptionNodeId> queue;
    queue.reserve(count);
    std::vector<std::uint8_t> seen(count), phi_edges(count);
    if (queue.capacity() > count || seen.capacity() > count || phi_edges.capacity() > count)
      return Error::kResourceLimit;
    queue.push_back({0});
    seen[0] = true;
    State entry;
    bool entry_phi_input = false;
    for (std::uint32_t v = 0; v < definitions_.size(); ++v) {
      if (!TakeWork(work)) return Error::kWorkLimit;
      const EnvironmentFrameId id{v};
      const auto& definition = definitions_[v];
      if (std::holds_alternative<EnvironmentFrameEntry>(definition)) {
        if (entry) return Error::kCorrespondence;
        entry = id;
      } else if (const auto* phi = std::get_if<EnvironmentFramePhi>(&definition)) {
        if (Before(phi->phase) != id || phi->input_count == 0) return Error::kCorrespondence;
        for (const auto& input : Inputs(id)) {
          if (!TakeWork(work)) return Error::kWorkLimit;
          if (const auto* edge = std::get_if<EnvironmentFrameEdge>(&input.edge)) {
            if (edge->source.value >= count || After(edge->source) != input.value)
              return Error::kCorrespondence;
            const auto& node = flow.nodes[edge->source.value];
            if (edge->ordinal >= node.successor_count || edge->ordinal >= node.successors.size())
              return Error::kCorrespondence;
            const auto& arc = node.successors[edge->ordinal];
            const auto bit = std::uint8_t{1} << edge->ordinal;
            if (arc.target != phi->phase || arc.kind != edge->kind ||
                (phi_edges[edge->source.value] & bit)) return Error::kCorrespondence;
            phi_edges[edge->source.value] |= bit;
          } else {
            if (entry_phi_input || phi->phase.value != 0 ||
                !std::holds_alternative<EnvironmentFrameEntry>(Definition(input.value)))
              return Error::kCorrespondence;
            entry_phi_input = true;
          }
        }
      }
    }
    if (!entry || (!entry_phi_input && Before({0}) != entry)) return Error::kCorrespondence;
    for (std::size_t i = 0; i < queue.size(); ++i) {
      if (!TakeWork(work)) return Error::kWorkLimit;
      const auto phase = queue[i];
      const auto& node = flow.nodes[phase.value];
      if (node.instruction.value >= flow.instructions.size() || node.successor_count > node.successors.size())
        return Error::kInput;
      const auto before = Before(phase), after = After(phase);
      if (!before || !after) return Error::kCorrespondence;
      const auto change = detail::EnvironmentTransition(flow.instructions[node.instruction.value], node.phase);
      if (!change) return Error::kInput;
      switch (*change) {
        case FrameTransition::kRetain:
          if (before != after) return Error::kCorrespondence;
          break;
        case FrameTransition::kPush: {
          const auto* push = std::get_if<EnvironmentFramePush>(&Definition(*after));
          const auto& allocation = std::get<PushEnvironment>(flow.instructions[node.instruction.value].operation);
          if (!push || push->phase != phase || push->parent != before || push->slots != allocation.slots)
            return Error::kCorrespondence;
          break;
        }
        case FrameTransition::kPop: {
          const auto* pop = std::get_if<EnvironmentFramePop>(&Definition(*after));
          if (!pop || pop->phase != phase || pop->frame != before) return Error::kCorrespondence;
          break;
        }
      }
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        if (!TakeWork(work)) return Error::kWorkLimit;
        const auto& arc = node.successors[e];
        if (arc.target.value >= count) return Error::kInput;
        const bool exceptional = arc.kind == ExceptionArcKind::kException;
        if (exceptional != (flow.nodes[arc.target.value].phase == ExceptionPhase::kCatch) ||
            (exceptional && node.phase != ExceptionPhase::kBefore))
          return Error::kInput;
        const auto input = Before(arc.target);
        if (!input) return Error::kCorrespondence;
        const auto* phi = std::get_if<EnvironmentFramePhi>(&Definition(*input));
        const bool join = phi && phi->phase == arc.target;
        const bool recorded = (phi_edges[phase.value] & (std::uint8_t{1} << e)) != 0;
        if (join != recorded || (!join && input != after)) return Error::kCorrespondence;
        if (!seen[arc.target.value]) {
          seen[arc.target.value] = true;
          queue.push_back(arc.target);
        }
      }
    }
    std::size_t observation = 0;
    for (std::uint32_t n = 0; n < count; ++n) {
      if (!TakeWork(work)) return Error::kWorkLimit;
      if (bool(seen[n]) != Before({n}).has_value() || bool(seen[n]) != After({n}).has_value())
        return Error::kCorrespondence;
      if (!seen[n] || flow.nodes[n].phase != ExceptionPhase::kBefore) continue;
      const auto operation = Observe(flow.instructions[flow.nodes[n].instruction.value].operation);
      if (!operation) continue;
      if (observation >= observations_.size() || observations_[observation].phase != ExceptionNodeId{n} ||
          observations_[observation].operation != *operation) return Error::kCorrespondence;
      ++observation;
    }
    if (observation != observations_.size()) return Error::kCorrespondence;
    return budget.work - work;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::analysis

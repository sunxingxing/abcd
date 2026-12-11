// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/exception_inputs.h"

#include <bit>

#include "abcd/analysis/environment_renewal.h"
#include "argument_inputs.h"
#include "register_copy.h"

namespace abcd::analysis {
std::variant<ExceptionInputProof, ExceptionInputFailure> VerifyExceptionInputs(
    const ExceptionFlow& flow, const ExceptionSsa& ssa,
    const EnvironmentFlow& environments, const ExceptionValueFlow& values,
    std::uint64_t work, const ArgumentFrameFact* arguments, ExceptionInputDomain domain,
    std::span<const LanguageLoadFact> initialized_modules, std::size_t bytes) {
  using Error = ExceptionInputError;
  ExceptionInputProof proof;
  const auto fail = [&](Error kind, abc::CodeOffset pc = {},
                       std::optional<ExceptionNodeId> node = {},
                       std::optional<SsaValueId> value = {}) {
    return ExceptionInputFailure{kind, pc, node, value, proof.work_units};
  };
  if (flow.nodes.size() != environments.before.size() ||
      flow.nodes.size() > UINT32_MAX ||
      values.Facts().size() != ssa.Values().size())
    return fail(Error::kMismatchedAnalysis);
  if (environments.renewal) {
    const auto& e = *environments.renewal;
    if (e.flow.get() != &flow || e.ssa.get() != &ssa)
      return fail(Error::kMismatchedAnalysis);
    const auto checked =
        VerifyRenewedEnvironmentFlow(e, environments, {bytes, work});
    if (!std::holds_alternative<std::uint64_t>(checked))
      return fail(Error::kMismatchedAnalysis);
    proof.work_units += std::get<std::uint64_t>(checked);
  }
  if (values.GuardedPayloads()) {
    try {
      const auto& owner = *values.GuardedPayloads();
      if ((owner.flow && owner.flow.get()!=&flow) || (owner.ssa && owner.ssa.get()!=&ssa))
        throw ExceptionThrowDomainFailure{ExceptionThrowDomainError::kInput};
      if (!owner.HasOwnedInputs()) {
        RawEventArena arena{{bytes, work}};
        VerifyGuardedCatchPayloads(flow, ssa, owner.Payloads(), arena);
        proof.work_units += arena.Work();
      }
      proof.guarded = values.GuardedPayloads();
    } catch (const ExceptionThrowDomainFailure& error) {
      auto failure = fail(error.kind==ExceptionThrowDomainError::kResourceLimit ||
          error.kind==ExceptionThrowDomainError::kWorkLimit?Error::kResourceLimit:Error::kMismatchedAnalysis);
      failure.throw_domain = error.kind; return failure;
    } catch (const RawEventFailure& error) {
      return fail(error.kind == RawEventError::kWorkLimit || error.kind == RawEventError::kResourceLimit
          ? Error::kResourceLimit : Error::kMismatchedAnalysis);
    } catch (const std::bad_alloc&) { return fail(Error::kResourceLimit); }
  }
  const auto reads = ssa.AllReads();
  std::optional<ArgumentWindow> window;
  std::size_t cursor = 0;
  const auto charge = [&](std::uint64_t units = 1) {
    if (units > work - proof.work_units) return false;
    proof.work_units += units;
    return true;
  };
  detail::EntryAccumulatorOrigin entry_accumulator{bytes};
  const auto commit_site = [&](InstructionId site) -> std::optional<InstructionId> {
    if (site.value >= flow.nodes.size()) return {};
    const auto& node = flow.nodes[site.value];
    if (node.phase != ExceptionPhase::kCommit || node.instruction.value >= flow.instructions.size()) return {};
    return node.instruction;
  };
  const auto copy_input = [&](InstructionId site) -> std::optional<SsaValueId> {
    const auto instruction = commit_site(site);
    if (!site.value || !instruction) return {};
    // The flow stores each instruction's Before and Commit pair together.
    // Use the Before identity since Commit has no register reads.
    const ExceptionNodeId before{site.value - 1};
    if (flow.nodes[before.value].phase != ExceptionPhase::kBefore ||
        flow.nodes[before.value].instruction != *instruction ||
        !detail::RegisterTransport(flow.instructions[instruction->value].operation)) return {};
    const auto operands = ssa.Reads(before);
    if (operands.size() != 1) return {};
    return operands.front().value;
  };
  const auto charge_origin = [&](std::uint64_t units) {
    if (!charge(units)) throw detail::IdfWorkLimit{};
  };
  std::optional<InstructionId> previous_module;
  for (const auto& premise : initialized_modules) {
    if (!charge()) return fail(Error::kResourceLimit);
    if (premise.instruction.value >= flow.instructions.size() ||
        (previous_module && premise.instruction <= *previous_module)) return fail(Error::kMismatchedAnalysis);
    const auto* load = std::get_if<ModuleLoad>(&flow.instructions[premise.instruction.value].operation);
    if (!load || load->space != ModuleSpace::kLocal) return fail(Error::kMismatchedAnalysis);
    previous_module = premise.instruction;
  }
  proof.initialized_modules = initialized_modules;
  for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
    if (!charge()) return fail(Error::kResourceLimit);
    const ExceptionNodeId id{static_cast<std::uint32_t>(i)};
    const auto& node = flow.nodes[i];
    if (node.instruction.value >= flow.instructions.size())
      return fail(Error::kMismatchedAnalysis, {}, id);
    const auto& instruction = flow.instructions[node.instruction.value];
    const auto pc = instruction.pc;
    const bool snapshot = node.phase == ExceptionPhase::kBefore &&
        environments.Reachable(i) &&
        std::holds_alternative<ArgumentSnapshot>(instruction.operation);
    const bool forwarding = node.phase == ExceptionPhase::kBefore &&
        environments.Reachable(i) && std::holds_alternative<SuperForward>(instruction.operation);
    if (snapshot || forwarding) {
      // The count/tail are implicit invocation inputs even when no declared
      // register is read. Never infer ownership from an empty SSA read list.
      if (!arguments || !flow.frame || arguments->frame != *flow.frame)
        return fail(Error::kArgumentOwner, pc, id);
      if (!window) {
        const auto built = ArgumentWindow::Build(arguments->frame);
        const auto* valid = std::get_if<ArgumentWindow>(&built);
        if (!valid) return fail(Error::kArgumentOwner, pc, id);
        window = *valid;
        proof.arguments = *arguments;
      }
    }
    if (snapshot) {
      if (!MatchesArgumentSnapshot(instruction, *window) ||
          node.successor_count > node.successors.size())
        return fail(Error::kMismatchedAnalysis, pc, id);
      std::optional<ExceptionNodeId> commit;
      for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
        if (!charge()) return fail(Error::kResourceLimit, pc, id);
        if (edge.kind != ExceptionArcKind::kNormal) continue;
        if (commit || edge.target.value >= flow.nodes.size())
          return fail(Error::kMismatchedAnalysis, pc, id);
        commit = edge.target;
      }
      if (!commit || flow.nodes[commit->value].phase != ExceptionPhase::kCommit ||
          flow.nodes[commit->value].instruction != node.instruction)
        return fail(Error::kMismatchedAnalysis, pc, id);
      if (!charge(std::bit_width(ssa.Values().size()) + 1))
        return fail(Error::kResourceLimit, pc, id);
      const auto result = ssa.Write(*commit);
      if (!result || result->value >= ssa.Values().size())
        return fail(Error::kMismatchedAnalysis, pc, id);
      const auto& value = ssa.Values()[result->value];
      const auto* origin = std::get_if<InstructionValue>(&value.origin);
      if (!std::holds_alternative<Accumulator>(value.slot) || !origin ||
          origin->instruction.value != commit->value)
        return fail(Error::kMismatchedAnalysis, pc, id);
    }
    if (cursor < reads.size() && reads[cursor].instruction.value < i)
      return fail(Error::kMismatchedAnalysis, pc, id);
    std::uint32_t ordinal = 0;
    while (cursor < reads.size() && reads[cursor].instruction.value == i) {
      if (!charge()) return fail(Error::kResourceLimit, pc, id);
      const auto& read = reads[cursor++];
      if (node.phase != ExceptionPhase::kBefore)
        return fail(Error::kMismatchedAnalysis, pc, id, read.value);
      if (!environments.Reachable(i)) {
        // Both inputs have the same verified owner. Only the renewal view
        // excluded lexical allocation failures, so the scalar graph needs
        // to be built under the same policy before replay can continue.
        const auto* renewal = environments.renewal.get();
        const bool resource_only = renewal && !renewal->proof.excluded.empty() &&
            renewal->proof.alternative_arrivals.empty();
        return fail(resource_only ? Error::kResourceReachability : Error::kMismatchedAnalysis,
            pc, id, read.value);
      }
      if (read.value.value >= values.Facts().size())
        return fail(Error::kMismatchedAnalysis, pc, id, read.value);
      if (snapshot) {
        const auto slot = window->At(ordinal);
        const auto* reg = std::get_if<abc::RegisterId>(&ssa.Values()[read.value.value].slot);
        if (!slot || read.ordinal != ordinal || !reg || *reg != *slot)
          return fail(Error::kMismatchedAnalysis, pc, id, read.value);
        ++ordinal;
      }
      const auto kinds = values.Facts()[read.value.value];
      const bool hole_transport = domain == ExceptionInputDomain::kHoleTransport &&
          !kinds.IsEmpty() && !kinds.Contains(VmValueKind::kEnvironment) &&
          !kinds.Contains(VmValueKind::kOtherInternal) &&
          !kinds.Contains(VmValueKind::kPropertyEnumerator) && !kinds.Contains(VmValueKind::kPatternRecord);
      const bool enumerator = kinds == ValueKinds::PropertyEnumerator() &&
          AcceptsPropertyEnumerator(instruction.operation);
      const bool record = kinds == ValueKinds::PatternRecord() && AcceptsPatternRecord(instruction.operation);
      const bool consumer = std::holds_alternative<ArrayPatternOperation>(instruction.operation) &&
          std::get<ArrayPatternOperation>(instruction.operation).action != PatternAction::kAcquire;
      // Only VM IR may retain these opaque copies. Subsequent Before reads,
      // including actual handler and resumed uses, still face the domain check.
      bool opaque_copy = false;
      if (domain == ExceptionInputDomain::kHoleTransport && kinds == ValueKinds::Unknown() &&
          detail::RegisterTransport(instruction.operation)) {
        try {
          opaque_copy = entry_accumulator.Prove(read.value, ssa, copy_input, charge_origin);
        } catch (const detail::IdfWorkLimit&) {
          return fail(Error::kResourceLimit, pc, id, read.value);
        } catch (const std::bad_alloc&) {
          return fail(Error::kResourceLimit, pc, id, read.value);
        }
      }
      if ((consumer && !record) ||
          (!record && !kinds.IsLanguage() && !hole_transport && !enumerator && !opaque_copy) ||
          (std::holds_alternative<NextPropertyName>(instruction.operation) && !enumerator)) {
        std::optional<InternalValueEvidence> evidence;
        if (const auto reason = InternalReason(kinds); reason == InternalValueReason::kMixed) {
          auto input = detail::DiagnoseMixedRegisterInput(ssa, flow.instructions, read.value,
              commit_site, copy_input,
              [&](InstructionId, SsaValueId value) { return values.Facts()[value.value].IsLanguage(); },
              charge);
          if (input) {
            auto producer = ssa.Values()[read.value.value].origin;
            if (auto* operation = std::get_if<InstructionValue>(&producer)) {
              // The diagnosed identity path started at this exact Commit.
              operation->instruction = *commit_site(operation->instruction);
            }
            evidence = InternalValueEvidence{reason, read.value, node.instruction,
                read.ordinal, producer, kinds};
            evidence->input = std::move(input);
          }
        }
        auto failure = fail(Error::kInternalValue, pc, id, read.value);
        failure.internal_value = std::move(evidence);
        return failure;
      }
      ++proof.reads;
    }
    if (snapshot && ordinal != window->Count())
      return fail(Error::kMismatchedAnalysis, pc, id);
  }
  if (cursor != reads.size()) return fail(Error::kMismatchedAnalysis);
  return proof;
}
}  // namespace abcd::analysis

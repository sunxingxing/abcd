// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "argument_inputs.h"

#include <bit>

namespace abcd::analysis {
bool MatchesArgumentSnapshot(const SemanticInstruction& instruction,
                             const ArgumentWindow& window) {
  const auto* snapshot = std::get_if<ArgumentSnapshot>(&instruction.operation);
  const auto& effect = instruction.effects;
  const auto& registers = effect.normal_registers;
  constexpr auto kEffects = LanguageEffect::kArgumentsRead | LanguageEffect::kAllocation;
  return snapshot && snapshot->window.First() == window.First() &&
      snapshot->window.Count() == window.Count() && registers.read_count == 0 &&
      registers.range && registers.range->first == window.First() &&
      registers.range->count == window.Count() && registers.write &&
      std::holds_alternative<Accumulator>(*registers.write) &&
      effect.normal == kEffects && effect.before_throw == kEffects &&
      effect.exceptional == ExceptionalCompletion::kMayThrow;
}

std::variant<ArgumentInputCheck, SemanticProofFailure> VerifyArgumentInputs(
    const abc::MethodBody& body, const SemanticMethod& method,
    std::uint64_t frame_size, std::uint32_t first_abi_register,
    const ArgumentFrameFact* arguments,
    std::span<const std::optional<EnvironmentRef>> before) {
  ArgumentInputCheck checked;
  using Error = SemanticProofError;
  if (body.instructions.size() != method.instructions.size() || before.size() != body.instructions.size())
    return SemanticProofFailure{Error::kSsaMismatch, {}};
  std::optional<ArgumentWindow> window;
  const auto& ssa = method.ssa;
  std::size_t cursor = 0;
  for (std::size_t i = 0; i < body.instructions.size(); ++i) {
    const auto& site = body.instructions[i];
    const auto fail = [&](Error error) { return SemanticProofFailure{error, site.offset}; };
    const bool encoded = site.decoded.opcode == abc::Opcode::kGETUNMAPPEDARGS;
    const auto& instruction = method.instructions[i];
    const auto* snapshot = std::get_if<ArgumentSnapshot>(&instruction.operation);
    if (encoded != (snapshot != nullptr)) return fail(Error::kSsaMismatch);
    const bool forwarding = std::holds_alternative<SuperForward>(instruction.operation);
    const bool encoded_forward = site.decoded.opcode == abc::Opcode::kCALLRUNTIME_SUPERCALLFORWARDALLARGS_PREF_V8;
    if (forwarding != encoded_forward) return fail(Error::kSsaMismatch);
    if (!snapshot && !forwarding) continue;
    if (!arguments) return fail(Error::kArgumentOwner);
    if (!window) {
      if (arguments->frame.registers != frame_size ||
          arguments->frame.locals != first_abi_register)
        return fail(Error::kArgumentOwner);
      const auto built = ArgumentWindow::Build(arguments->frame);
      const auto* valid = std::get_if<ArgumentWindow>(&built);
      if (!valid) return fail(Error::kArgumentOwner);
      window = *valid;
      checked.fact = *arguments;
    }
    // Direct forwarding also owns the raw invocation count/tail. Its explicit
    // constructor read remains in ordinary SSA; physical argument writes are
    // checked against the original frame by the native constructor projection.
    if (forwarding) continue;
    if (site.decoded.operand_count != 0 || instruction.pc != site.offset ||
        !MatchesArgumentSnapshot(instruction, *window))
      return fail(Error::kSsaMismatch);
    const InstructionId id{static_cast<std::uint32_t>(i)};
    while (cursor < ssa.ReadCount()) {
      const auto run = ssa.ReadRun(cursor);
      if (run.first.instruction >= id) break;
      cursor += run.count;
    }
    if (!before[i]) {
      if ((cursor < ssa.ReadCount() && ssa.ReadRun(cursor).first.instruction == id) || ssa.Write(id))
        return fail(Error::kSsaMismatch);
      continue;
    }
    std::uint32_t ordinal = 0;
    while (cursor < ssa.ReadCount()) {
      const auto run = ssa.ReadRun(cursor);
      const auto& read = run.first;
      if (read.instruction != id) break;
      // Multi-element runs certify consecutive entry registers. Check the
      // start and remaining length against the independent invocation window.
      const auto slot = window->At(ordinal);
      if (!slot || read.ordinal != ordinal || run.count > window->Count() - ordinal ||
          read.value.value >= ssa.ValueCount() || run.count > ssa.ValueCount() - read.value.value)
        return fail(Error::kSsaMismatch);
      const auto value = ssa.ValueAt(read.value.value);
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (!reg || *reg != *slot) return fail(Error::kSsaMismatch);
      cursor += run.count;
      ordinal += run.count;
    }
    if (ordinal != window->Count()) return fail(Error::kSsaMismatch);
    const auto result = method.ssa.Write(id);
    if (!result || result->value >= ssa.ValueCount()) return fail(Error::kSsaMismatch);
    const auto value = ssa.ValueAt(result->value);
    const auto* origin = std::get_if<InstructionValue>(&value.origin);
    if (!std::holds_alternative<Accumulator>(value.slot) || !origin || origin->instruction != id)
      return fail(Error::kSsaMismatch);
  }
  return checked;
}
}  // namespace abcd::analysis

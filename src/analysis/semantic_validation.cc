// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/semantic_validation.h"
#include "abcd/analysis/module_initialization.h"

#include <algorithm>
#include <new>
#include <stdexcept>

#include "../phase_arena.h"
#include "semantic_locals.h"
#include "argument_inputs.h"
#include "frame_entry.h"
#include "register_copy.h"

namespace abcd::analysis {
namespace {
SemanticProofFailure Fail(SemanticProofError kind,
                          abc::CodeOffset pc = {}) {
  return {kind, pc};
}
bool AcceptsProtocolHole(const SemanticOperation& operation, const RegisterValue& value) {
  if (std::holds_alternative<ScalarAssignment>(operation)) return detail::RegisterTransport(operation);
  if (const auto* creation = std::get_if<ClassCreation>(&operation)) {
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    return reg && *reg == creation->parent;
  }
  // The guard inspects the VM sentinel without exposing it as a JS value.
  if (std::holds_alternative<SuperCheck>(operation))
    return std::holds_alternative<Accumulator>(value.slot);
  return false;
}

}  // namespace

SemanticProofResult VerifySemanticSource(const abc::MethodBody& body,
                                         const SemanticMethod& method,
                                         std::uint64_t frame_size,
                                         std::uint32_t first_abi_register,
                                         CapturedValues captures,
                                         std::span<const LanguageLoadFact> initialized_modules,
                                         ClosureWrites closure_writes,
                                         std::span<const CapturePreservation> preserved,
                                         CallResultValues calls, FrameReceiver receiver,
                                         const ArgumentFrameFact* arguments, ArithmeticSemantics arithmetic, GlobalReadValues globals,
                                         ModuleReadPolicy module_reads,
                                         FrameLocalInitialization frame_locals) {
  try {
  if (first_abi_register > frame_size ||
      method.instructions.size() != body.instructions.size())
    return Fail(SemanticProofError::kResourceLimit);
  auto environments = AnalyzeEnvironments(
      body, method.flow, frame_size);
  auto* bound = std::get_if<EnvironmentFlow>(&environments);
  if (!bound) {
    const auto& failure = std::get<EnvironmentFlowFailure>(environments);
    return Fail(failure.kind == EnvironmentFlowError::kResourceLimit
                    ? SemanticProofError::kResourceLimit
                    : SemanticProofError::kEnvironment,
                failure.offset);
  }
  // Normal SSA renames only entry-reachable instructions. The existing lexical
  // flow retains that same per-site domain; dead decoded tails still require
  // PC correspondence and must not acquire SSA reads/writes. Do not invent
  // definitions merely to satisfy a check over physical bytecode positions.
  if (bound->before.size() != body.instructions.size())
    return Fail(SemanticProofError::kSsaMismatch);
  const auto read_count = method.ssa.ReadCount();
  const auto writes = method.ssa.AllWrites();
  std::size_t read_cursor = 0, write_cursor = 0;
  std::size_t module_loads = 0, reachable_module_loads = 0;
  bool local_reads = false;
  for (std::size_t i = 0; i < body.instructions.size(); ++i) {
    const InstructionId site{static_cast<std::uint32_t>(i)};
    const bool reachable = bound->before[i].has_value();
    const bool writes_here = write_cursor < writes.size() && writes[write_cursor].instruction == site;
    if (writes_here) ++write_cursor;
    if (method.instructions[i].pc != body.instructions[i].offset ||
        writes_here != (reachable && method.instructions[i].effects.normal_registers.write.has_value()))
      return Fail(SemanticProofError::kSsaMismatch, body.instructions[i].offset);
    if (const auto* load = std::get_if<ModuleLoad>(&method.instructions[i].operation)) {
      ++module_loads;
      reachable_module_loads += reachable;
      local_reads |= load->space == ModuleSpace::kLocal;
    }
    while (read_cursor < read_count) {
      const auto run = method.ssa.ReadRun(read_cursor);
      if (run.first.instruction > site) break;
      if (!reachable || run.first.instruction != site)
        return Fail(SemanticProofError::kSsaMismatch, body.instructions[i].offset);
      read_cursor += run.count;
    }
  }
  if (write_cursor != writes.size() || read_cursor != read_count) return Fail(SemanticProofError::kSsaMismatch);
  const auto argument_check = VerifyArgumentInputs(body, method, frame_size,
      first_abi_register, arguments, bound->before);
  if (const auto* failure = std::get_if<SemanticProofFailure>(&argument_check)) return *failure;
  const auto& argument_inputs = std::get<ArgumentInputCheck>(argument_check);

  SemanticMethodAnalysis analysis(method);
  auto local_result = analysis.Locals(*bound, closure_writes, preserved);
  auto* locals = std::get_if<LocalAccessPlan>(&local_result);
  if (!locals) return std::get<SemanticProofFailure>(local_result);
  const auto captured_load = [&](const auto& site) -> const CapturedDepth* {
    return std::holds_alternative<LexicalLoad>(method.instructions[site.instruction].operation)
        ? std::get_if<CapturedDepth>(&site.binding.environment) : nullptr;
  };
  const std::size_t captured_count = captures == CapturedValues::kLanguage
      ? std::count_if(bound->bindings.begin(), bound->bindings.end(), captured_load) : 0;
  // The two returned ledgers scale with the verified read sites. Reusing the
  // instruction and lexical censuses avoids carrying unused entries per method.
  // Only the module and captured-read evidence escapes in SemanticProof.
  // The dense marks stay alive through mixed-input diagnostics.
  PhaseArena scratch;
  std::pmr::vector<std::uint8_t> language_loads(&scratch);
  std::vector<ModuleReadFact> modules;
  std::pmr::vector<LanguageLoadFact> loads(&scratch);
  std::vector<CapturedReadFact> captured_reads;
  const auto count = method.instructions.size();
  const auto language_count = std::min(count, locals->accesses.size() + captured_count + module_loads);
  modules.reserve(reachable_module_loads);
  loads.reserve(language_count);
  captured_reads.reserve(captured_count);
  // A valid initialized-module premise necessarily names a counted load.
  if (language_count) language_loads.resize(count);
  for (const auto& access : locals->accesses)
    if (access.kind == LocalAccessKind::kLoad)
      language_loads[access.instruction.value] = 1;
  if (captures == CapturedValues::kLanguage) {
    for (const auto& site : bound->bindings) {
      const auto* depth = captured_load(site);
      if (!depth) continue;
      language_loads[site.instruction] = 1;
      captured_reads.push_back({InstructionId{site.instruction},
                                {*depth, site.binding.slot}});
    }
  }
  std::optional<InstructionId> previous_module;
  for (const auto& premise : initialized_modules) {
    const auto i = premise.instruction.value;
    if (i >= method.instructions.size() ||
        (previous_module && *previous_module >= premise.instruction))
      return Fail(SemanticProofError::kModulePremise);
    const auto* load = std::get_if<ModuleLoad>(&method.instructions[i].operation);
    if (!load || load->space != ModuleSpace::kLocal)
      return Fail(SemanticProofError::kModulePremise, method.instructions[i].pc);
    previous_module = premise.instruction;
    language_loads[i] = 1;
  }
  if (module_loads) {
    struct EntryStore { ModuleSlot slot; InstructionId instruction; };
    if (method.flow.blocks.empty()) return Fail(SemanticProofError::kSsaMismatch);
    const auto& entry = method.flow.blocks.front();
    if (entry.first_instruction != 0 || entry.instruction_count > method.instructions.size())
      return Fail(SemanticProofError::kSsaMismatch);
    std::size_t count = 0;
    for (std::size_t i = 0; i < entry.instruction_count; ++i)
      count += std::holds_alternative<ModuleStore>(method.instructions[i].operation);
    std::pmr::vector<EntryStore> stores(&scratch);
    stores.reserve(count);
    for (std::size_t i = 0; i < entry.instruction_count; ++i)
      if (const auto* store = std::get_if<ModuleStore>(&method.instructions[i].operation))
        stores.push_back({store->slot, {static_cast<std::uint32_t>(i)}});
    std::sort(stores.begin(), stores.end(), [](const auto& a, const auto& b) {
      return a.slot < b.slot || (a.slot == b.slot && a.instruction < b.instruction);
    });
    stores.erase(std::unique(stores.begin(), stores.end(), [](const auto& a, const auto& b) {
      return a.slot == b.slot;
    }), stores.end());
    // Structural candidates use all normal paths. Full value verification
    // below checks EVERY store input before any candidate becomes permission;
    // entry-false joins prevent a read/store cycle bootstrapping itself.
    std::optional<ModuleInitialization> candidates;
    if (local_reads) {
      auto built = analysis.Modules({});
      if (const auto* error = std::get_if<ModuleInitializationError>(&built))
        return Fail(*error == ModuleInitializationError::kInput ?
            SemanticProofError::kSsaMismatch : SemanticProofError::kResourceLimit);
      candidates = std::get<ModuleInitialization>(std::move(built));
    }
    std::size_t block = 0;
    for (std::size_t i = 0; i < method.instructions.size(); ++i) {
      while (block + 1 < method.flow.blocks.size() &&
             method.flow.blocks[block + 1].first_instruction <= i) ++block;
      const auto* load = std::get_if<ModuleLoad>(&method.instructions[i].operation);
      if (!load || !bound->before[i]) continue;
      const InstructionId site{static_cast<std::uint32_t>(i)};
      if (load->request_namespace) {
        if (language_loads[i]) return Fail(SemanticProofError::kModulePremise, method.instructions[i].pc);
        language_loads[i] = 1;
        modules.push_back({site, ModuleReadProof::kNamespace});
        continue;
      }
      if (language_loads[i]) {
        modules.push_back({site, ModuleReadProof::kInitialized});
        continue;
      }
      const auto& region = method.flow.blocks[block];
      const std::size_t region_end = std::size_t(region.first_instruction) + region.instruction_count;
      // Skip pure acc->register copies; each is visited once by this scan
      // before the outer loop passes it, so the total remains linear.
      std::size_t at = i + 1;
      while (at < region_end) {
        const auto* copy = std::get_if<ScalarAssignment>(&method.instructions[at].operation);
        const auto* from = copy ? std::get_if<ScalarValue>(&copy->expression) : nullptr;
        if (!copy || copy->completion != CompletionEffect::kNormal ||
            !std::holds_alternative<abc::RegisterId>(copy->destination) || !from ||
            !std::holds_alternative<Accumulator>(*from)) break;
        ++at;
      }
      const auto* guard = at < region_end
          ? std::get_if<HoleGuard>(&method.instructions[at].operation) : nullptr;
      if (guard && std::holds_alternative<Accumulator>(guard->value) &&
          std::holds_alternative<HoleNameSlot>(guard->name)) {
        // Preserve the existing whole load/guard pair; an initialization
        // witness does not authorize orphaning or deleting an encoded guard.
        language_loads[i] = 1;
        modules.push_back({site, ModuleReadProof::kGuarded, std::nullopt,
                           InstructionId{static_cast<std::uint32_t>(at)}});
        continue;
      }
      if (!guard && module_reads == ModuleReadPolicy::kApproximateExternal && IsEagerExternalValue(*load)) {
        language_loads[i] = 1;
        modules.push_back({site, ModuleReadProof::kApproximate});
        continue;
      }
      if (load->space != ModuleSpace::kLocal) continue;
      if (!candidates) continue;
      const auto state = std::lower_bound(candidates->states.begin(), candidates->states.end(), site,
          [](const auto& state, auto id) { return state.instruction < id; });
      if (state == candidates->states.end() || state->instruction != site ||
          !state->slots.Contains(load->slot)) continue;
      const auto found = std::lower_bound(stores.begin(), stores.end(), load->slot,
          [](const auto& store, auto slot) { return store.slot < slot; });
      const auto witness = found != stores.end() && found->slot == load->slot && found->instruction < site
          ? std::optional{found->instruction} : std::nullopt;
      language_loads[i] = 1;
      modules.push_back({site, ModuleReadProof::kStored, witness});
    }
    // Candidate roots and the optional backlink index are gone before the solver
    // allocate scratch. Witness IDs remain in the existing read ledger.
  }
  for (std::size_t i = 0; i < language_loads.size(); ++i)
    if (language_loads[i])
      loads.push_back({InstructionId{static_cast<std::uint32_t>(i)}});
    std::pmr::vector<EntryValueFact> entries(&scratch);
    const auto value_count = method.ssa.ValueCount();
    // Renaming publishes the contiguous method-entry prefix before any phi
    // or instruction definitions. Write slots cannot require entry facts.
    entries.reserve(value_count - writes.size());
    for (std::size_t i = 0; i < value_count; ++i) {
      const auto value = method.ssa.ValueAt(i);
      if (!std::holds_alternative<MethodEntry>(value.origin)) break;
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (reg &&
          (reg->value >= first_abi_register || frame_locals == FrameLocalInitialization::kUndefined))
        entries.push_back({SsaValueId{static_cast<std::uint32_t>(i)},
                           ValueKinds::Language()});
    }
    auto values = RegisterValueFlow::BuildWithLanguageLoads(
        body, method.ssa, frame_size, entries, loads,
        method.instructions, calls, receiver, arithmetic, globals);
    auto* analyzed = std::get_if<RegisterValueFlow>(&values);
    if (!analyzed) {
      const auto& failure = std::get<ValueFlowFailure>(values);
      const auto pc = failure.instruction &&
                              failure.instruction->value < body.instructions.size()
                          ? body.instructions[failure.instruction->value].offset
                          : abc::CodeOffset{};
      return Fail(failure.kind == ValueFlowError::kResourceLimit ||
                          failure.kind == ValueFlowError::kWorkLimit
                      ? SemanticProofError::kResourceLimit
                      : SemanticProofError::kRegisterValue,
                  pc);
    }
    detail::EntryAccumulatorOrigin entry_accumulator;
    const auto copy_input = [&](InstructionId site) -> std::optional<SsaValueId> {
      if (!detail::RegisterTransport(method.instructions[site.value].operation)) return {};
      const auto reads = method.ssa.Reads(site);
      if (reads.size() != 1) return {};
      return reads.front().value;
    };
    // Reachability and instruction order were checked above. Walk reads
    // directly instead of searching the entire ledger once per instruction.
    for (std::size_t offset = 0; offset < read_count;) {
      const auto run = method.ssa.ReadRun(offset);
      offset += run.count;
      const auto i = run.first.instruction.value;
      auto read = run.first;
      for (std::uint32_t j = 0; j < run.count; ++j, ++read.ordinal, ++read.value.value) {
        const auto kinds = analyzed->At(read.value);
        // Hole is not JS undefined. Permit only exact marker transport and
        // DEFINECLASS's absent-heritage operand or the explicit super guard.
        // Observable uses remain rejected; source lowering must consume each
        // protocol with its own proof, not turn Hole into a JS literal.
        if (kinds && *kinds == ValueKinds::Hole() &&
            AcceptsProtocolHole(method.instructions[i].operation,
                                method.ssa.ValueAt(read.value.value))) continue;
        const auto& operation = method.instructions[i].operation;
        if (kinds && *kinds == ValueKinds::PropertyEnumerator() &&
            AcceptsPropertyEnumerator(operation)) continue;
        if (kinds && *kinds == ValueKinds::PatternRecord() && AcceptsPatternRecord(operation)) continue;
        // An exact copy only changes the frame location. Leave its domain
        // Unknown so the first observable consumer still needs a value proof.
        if (kinds && *kinds == ValueKinds::Unknown() && detail::RegisterTransport(operation) &&
            entry_accumulator.Prove(read.value, method.ssa, copy_input)) continue;
        if (!kinds || !kinds->IsLanguage() ||
            std::holds_alternative<NextPropertyName>(operation)) {
          const auto reason = InternalReason(kinds);
          InternalValueEvidence evidence{reason, read.value, read.instruction, read.ordinal,
              method.ssa.ValueAt(read.value.value).origin, kinds};
          if (reason == InternalValueReason::kMixed) {
            evidence.input = detail::DiagnoseMixedRegisterInput(method.ssa, method.instructions, read.value,
                [](InstructionId site) { return std::optional{site}; }, copy_input,
                [&](InstructionId site, SsaValueId) {
                  return !language_loads.empty() && language_loads[site.value] != 0;
                });
          }
          return SemanticProofFailure{SemanticProofError::kInternalValue, body.instructions[i].offset,
              {}, {},
              evidence,
              kinds == ValueKinds::Hole() && AccumulatorGuard(std::get_if<HoleGuard>(&operation))};
        }
      }
    }
    return SemanticProof{std::move(*bound),
                         std::move(*analyzed),
                         {}, std::move(modules), std::move(captured_reads),
                         std::move(*locals), closure_writes, {}, receiver, argument_inputs.fact, arithmetic, frame_locals};
  } catch (const std::bad_alloc&) {
    return Fail(SemanticProofError::kResourceLimit);
  } catch (const std::length_error&) {
    return Fail(SemanticProofError::kResourceLimit);
  }
}
}  // namespace abcd::analysis

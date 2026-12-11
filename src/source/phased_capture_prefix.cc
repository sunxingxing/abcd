// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_capture_prefix.h"
#include "method_timing.h"
#include "module_binding_name.h"
#include "phased_function_file.h"
#include "class_initializers.h"
#include "tree_checks.h"
#include "abcd/corpus/abc_file.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <tuple>

namespace abcd::source {
std::variant<PhasedCapturePrefixes, ModulePrefixError> BuildPhasedCapturePrefixes(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const abc::MethodInfo& method,
    const RecordModuleContext* modules, const FilePhasedFunction& input,
    analysis::SemanticBudget budget) {
  using Error = ModulePrefixError;
  using namespace analysis;
  try {
    PhasedCapturePrefixes result;
    const auto& locals = input.Locals();
    if (locals.writes != ClosureWrites::kLanguage ||
        (locals.deferred_initializations.empty() && (!modules || locals.sendable_stores.empty())) ||
        input.Children().empty() || method.offset != input.Phases().Target() || method.owner_offset != input.Record()) return result;
    const auto attributes = abc::DecodeMethodAttributes(method.access_flags, header.profile);
    const auto* attr = std::get_if<abc::MethodAttributes>(&attributes);
    if (!attr || attr->sendable || attr->kind == abc::FunctionKind::kConcurrent) return result;
    const auto initial_work = budget.work;
    const auto step = [&](std::uint64_t work = 1) {
      MethodTiming::Poll();
      if (work > budget.work) throw Error::kWorkLimit;
      budget.work -= work;
    };
    const auto arena = [&]<class T>(std::vector<T>& values, std::size_t count) {
      if (count > budget.bytes / sizeof(T)) throw Error::kResourceLimit;
      values.resize(count);
      if (values.capacity() > budget.bytes / sizeof(T)) throw Error::kResourceLimit;
      budget.bytes -= values.capacity() * sizeof(T);
      step(count);
    };
    if (file.CheckReadConsistency()) return Error::kChanged;
    std::size_t module_slots = 0;
    if (modules && input.IsModuleEntry() &&
        (attr->kind == abc::FunctionKind::kNone || attr->kind == abc::FunctionKind::kBaseConstructor) &&
        modules->OrdinarySynchronous(file, input.Record())) {
      if (const auto module = modules->ForOwner(file, input.Record())) {
        auto named = ResolveModuleBindingNames(file, header, *module, {budget.bytes, budget.work});
        if (const auto* slots = std::get_if<ModuleBindingNames>(&named)) {
          if (slots->allocated_bytes > budget.bytes) return Error::kResourceLimit;
          step(slots->work); module_slots = slots->locals.size();
          result.module_publications = true;
        } else {
          const auto& failure = std::get<ModuleBindingNameFailure>(named);
          if (const auto* error = std::get_if<abc::MetadataError>(&failure))
            return *error == abc::MetadataError::kFileChanged ? Error::kChanged :
                *error == abc::MetadataError::kResourceLimit ? Error::kResourceLimit : Error::kRead;
          const auto error = std::get<ModuleBindingNameError>(failure);
          if (error != ModuleBindingNameError::kName)
            return error == ModuleBindingNameError::kWorkLimit ? Error::kWorkLimit :
                error == ModuleBindingNameError::kResourceLimit ? Error::kResourceLimit : Error::kRead;
        }
      }
    }
    const auto source = input.Phases().TreeInput(input.Body());
    const auto& flow = source.input.flow;
    const auto& graph = input.Phases().Graph();
    const auto* sendable = input.Phases().SendableEnvironments().get();
    if (locals.capture_entries.size() != flow.nodes.size()) return Error::kRead;
    std::vector<std::uint8_t> private_effect;
    std::vector<std::uint32_t> commits;
    std::vector<std::uint8_t> allocated;
    std::vector<ExceptionNodeId> pending;
    arena(private_effect, flow.instructions.size());
    arena(commits, flow.instructions.size());
    arena(allocated, flow.nodes.size());
    arena(pending, flow.nodes.size());
    std::size_t next = 0, count = 0;
    const auto mark = [&](std::size_t node) {
      if (node >= flow.nodes.size()) throw Error::kRead;
      if (!allocated[node]) {
        allocated[node] = 1;
        pending[count++] = ExceptionNodeId{static_cast<std::uint32_t>(node)};
      }
    };
    // Before any local allocation, no callback can observe these new cells.
    // A single multi-source reachability pass includes loop returns and all
    // exceptional edges; physical ordering cannot safely answer this query.
    for (const auto& allocation : source.input.environments.allocations) {
      step(); mark(allocation.instruction);
    }
    while (next < count) {
      step(); const auto& node = flow.nodes[pending[next++].value];
      for (std::size_t edge = 0; edge < node.successor_count; ++edge) {
        step(); mark(node.successors[edge].target.value);
      }
    }
    // A local lexical store writes VM-owned storage, not a property setter.
    // Captured/foreign cells are deliberately absent from this local index.
    for (const auto& access : locals.plan.accesses) {
      step();
      if (access.instruction.value >= private_effect.size()) return Error::kRead;
      if (access.kind == LocalAccessKind::kStore) private_effect[access.instruction.value] = 1;
    }
    for (std::size_t i = 0; i < flow.instructions.size(); ++i) {
      step(); const auto& instruction = flow.instructions[i];
      const auto& operation = instruction.operation;
      // Pinned PushEnvironment allocates private VM storage. The same resource
      // exclusion as normal module capture applies, never language exceptions.
      if (std::holds_alternative<PushEnvironment>(operation)) private_effect[i] = 1;
      // A successful frame-argument copy creates a private snapshot. Neither
      // its normal allocation nor its failure can expose the current cells.
      // Any catch path is still included in the original observation census.
      constexpr auto argument_copy = LanguageEffect::kArgumentsRead | LanguageEffect::kAllocation;
      if (instruction.effects.normal == argument_copy && instruction.effects.before_throw == argument_copy)
        private_effect[i] = 1;
      // RuntimeNewSendableEnv installs a Hole-filled module head with its own
      // parent chain. It neither captures the ordinary frame under proof nor
      // runs user code. Its module write remains ordered in the source graph.
      if (input.IsModuleEntry() && std::holds_alternative<PushSendableEnvironment>(operation))
        private_effect[i] = 1;
      if (const auto* store = std::get_if<SendableStore>(&operation);
          store && result.module_publications && sendable && i < graph.input.sites.size()) {
        const auto site = graph.input.sites[i];
        const auto* working = site && site->value < graph.ops.size()
            ? std::get_if<SendableStore>(&graph.ops[site->value].operation) : nullptr;
        step(std::numeric_limits<std::uint32_t>::digits);
        if (working && *working == *store && WritesLocalSendableSlot(sendable->flow, site->value, store->address))
          private_effect[i] = 1;
      }
      if (const auto* store = std::get_if<ModuleStore>(&operation))
        private_effect[i] = store->slot.value < module_slots;
      if (const auto* creation = std::get_if<FunctionCreation>(&operation);
          creation && creation->kind == CreationKind::kFunction) {
        step(std::bit_width(index.regions.size()) + std::bit_width(index.methods.size()) + 1);
        const auto target = abc::ResolveMethodTarget(file, header, index, lookup, method.offset, creation->method);
        if (const auto* error = std::get_if<abc::MetadataError>(&target))
          return *error == abc::MetadataError::kFileChanged ? Error::kChanged :
              *error == abc::MetadataError::kResourceLimit ? Error::kResourceLimit : Error::kRead;
        const auto* resolved = std::get_if<abc::MethodTarget>(&target);
        private_effect[i] = PrivateCaptureCreation(index, resolved, input.Record(), result.module_publications);
      }
    }
    struct Observations {
      std::uint32_t low = std::numeric_limits<std::uint32_t>::max(), high = 0;
      void Add(std::uint32_t entry) {
        low = std::min(low, entry);
        high = std::max(high, entry);
      }
      bool Within(std::uint32_t begin, std::uint32_t end) const {
        return !high || (begin <= low && high < end);
      }
    } local_observations, module_observations;
    // Ordinary cells cannot be observed before their allocation. A module
    // slot must cover every possible observation, including a callback that
    // reaches an exported closure through a module cycle.
    for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
      step(); const auto& node = flow.nodes[i];
      if (node.instruction.value >= flow.instructions.size()) return Error::kRead;
      const auto entry = locals.capture_entries[i];
      if (node.phase == ExceptionPhase::kCommit) commits[node.instruction.value] = entry;
      if (!entry || node.phase != ExceptionPhase::kBefore) continue;
      const auto& instruction = flow.instructions[node.instruction.value];
      if (private_effect[node.instruction.value]) continue;
      const auto& effects = instruction.effects;
      if (effects.normal == LanguageEffect::kNone && effects.before_throw == LanguageEffect::kNone &&
          effects.exceptional == ExceptionalCompletion::kImpossible &&
          !std::holds_alternative<ReturnOperation>(instruction.operation) &&
          !std::holds_alternative<ThrowOperation>(instruction.operation)) continue;
      if (allocated[i]) local_observations.Add(entry);
      module_observations.Add(entry);
    }
    for (const auto& candidate : locals.deferred_initializations) {
      step(std::bit_width(locals.capture_scopes.size()) + 1);
      if (candidate.cell.value >= locals.plan.cells.size() || candidate.store.value >= commits.size()) return Error::kRead;
      const auto committed = commits[candidate.store.value];
      if (!committed) continue;
      const auto key = std::tuple(candidate.cell.value, committed);
      const auto scope = std::lower_bound(locals.capture_scopes.begin(), locals.capture_scopes.end(), key,
          [](const auto& item, auto key) { return std::tuple(item.cell.value, item.begin) < key; });
      if (scope == locals.capture_scopes.end() || std::tuple(scope->cell.value, scope->begin) != key ||
          !local_observations.Within(scope->begin, scope->end)) continue;
      const auto owner = locals.plan.cells[candidate.cell.value].environment.value;
      if (owner >= locals.plan.allocations.size() || !locals.plan.allocations[owner]) return Error::kRead;
      if (result.initializations.empty()) arena(result.initializations, locals.plan.cells.size());
      result.initializations[candidate.cell.value] = LocalAccessPlan::UnexposedInitialization{
          *locals.plan.allocations[owner], candidate.store};
    }
    if (result.module_publications && sendable && sendable->flow.allocations.size() == 1 &&
        module_observations.high && !locals.sendable_stores.empty()) {
      const auto& allocation = sendable->flow.allocations.front();
      if (allocation.instruction >= graph.ops.size()) return Error::kRead;
      const auto& head = graph.ops[allocation.instruction];
      const auto* push = std::get_if<PushSendableEnvironment>(&head.operation);
      if (!push || head.life != ValueLife::kLive) return Error::kRead;
      struct Slot { std::optional<OpId> store; bool duplicate = false; };
      std::vector<Slot> stores;
      arena(stores, push->slots);
      // The topology owns its slot bindings. Use the phase scopes to qualify
      // the stores at their successful Commit, never at their Before node.
      for (const auto& binding : sendable->flow.bindings) {
        step();
        if (binding.instruction >= graph.ops.size()) return Error::kRead;
        const auto& op = graph.ops[binding.instruction];
        const auto* store = std::get_if<SendableStore>(&op.operation);
        if (!store || op.life != ValueLife::kLive || binding.binding.environment != EnvironmentRef{allocation.environment})
          continue;
        if (binding.binding.slot.value >= stores.size() || op.origin.value >= graph.origins.size()) return Error::kRead;
        auto& slot = stores[binding.binding.slot.value];
        const InstructionId instruction{graph.origins[op.origin.value].site.value};
        if (instruction.value >= graph.input.sites.size() ||
            graph.input.sites[instruction.value] != OpId{binding.instruction}) return Error::kRead;
        step(std::bit_width(locals.sendable_stores.size()) + 1);
        const auto scope = std::ranges::lower_bound(locals.sendable_stores, instruction,
            {}, &ExceptionSendableStoreScope::store);
        if (slot.store || scope == locals.sendable_stores.end() || scope->store != instruction ||
            !private_effect[instruction.value] || !module_observations.Within(scope->begin, scope->end)) {
          slot.duplicate = true;
          continue;
        }
        slot.store = OpId{binding.instruction};
      }
      step(stores.size());
      const auto count = std::ranges::count_if(stores, [](const auto& slot) { return slot.store && !slot.duplicate; });
      if (count) {
        TreeCheckBudget checked(budget);
        const bool reentered = CanReenterModuleHead(graph, head.block, head.block, checked);
        step(checked.Work());
        if (!reentered) {
          auto& initialized = result.sendable.emplace();
          initialized.head = OpId{allocation.instruction};
          arena(initialized.stores, count);
          std::size_t next = 0;
          for (std::size_t i = 0; i < stores.size(); ++i) {
            step();
            if (stores[i].store && !stores[i].duplicate)
              initialized.stores[next++] = {LexicalSlot{static_cast<std::uint16_t>(i)}, *stores[i].store};
          }
        }
      }
    }
    if (file.CheckReadConsistency()) return Error::kChanged;
    result.bytes = result.initializations.capacity() * sizeof(decltype(result.initializations)::value_type);
    if (result.sendable)
      result.bytes += result.sendable->stores.capacity() * sizeof(SendableModuleInitialization::Store);
    result.work = initial_work - budget.work;
    return result;
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

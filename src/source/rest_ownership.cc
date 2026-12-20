// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "rest_ownership.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

#include "cell_plan.h"
#include "evaluation_plan.h"
#include "module_aliases.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi.h"
#include "abcd/abc/register_access.h"
#include "abcd/analysis/argument_window.h"
#include "abcd/analysis/value_environment.h"
namespace abcd::source {
std::variant<RestOwnership, RestOwnershipError> ProveRestOwnership(
    const analysis::ValueProgram& graph, const abc::MethodBody& body,
    const abc::FrameLayout& frame, std::uint16_t first, RestOwnershipFailure* failure,
    const analysis::ValueEnvironments* environments,
    const analysis::GuardedReads* guarded_reads, RestFrameEvidence frame_evidence) {
  using namespace analysis; using Error = RestOwnershipError;
  if (failure) *failure = {};
  try {
    const auto window_result = ArgumentWindow::Build(frame);
    const auto* window = std::get_if<ArgumentWindow>(&window_result);
    if (!window || window->Count() != std::uint32_t{first} + 1) return Error::kFrame;
    const auto refuse = [&](Error kind, std::optional<OpId> operation = {}) {
      if (failure) {
        failure->kind = kind;
        failure->operation = operation;
        if (operation && operation->value < graph.ops.size()) {
          const auto origin = graph.ops[operation->value].origin;
          if (origin.value < graph.origins.size()) {
            const auto& site = graph.origins[origin.value];
            failure->pc = site.original.value_or(site.pc);
          }
        }
      }
      throw kind;
    };
    std::optional<OpId> allocation;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i]; if (op.life != ValueLife::kLive) continue;
      if (std::holds_alternative<ValueArgumentSnapshot>(op.operation) &&
          (CheckArgumentSnapshot(graph, op) || graph.arguments->frame != frame))
        refuse(Error::kArgumentUse, OpId{static_cast<std::uint32_t>(i)});
      if (const auto* rest = std::get_if<ValueRestArguments>(&op.operation)) {
        if (allocation || rest->first_argument != first) return Error::kAllocation;
        allocation = OpId{static_cast<std::uint32_t>(i)};
      }
    }
    if (!allocation) return Error::kAllocation;
    const auto& rest = graph.ops[allocation->value];
    // Reverse reachability indexes all possible work before the allocation.
    // Phased IR uses the same graph, with the allocation in its Before block.
    // Commit/handler edges therefore participate without flattening completion.
    // The same traversal exposes a cycle through its block; native rest cannot
    // replace distinct arrays allocated on repeated loop iterations.
    std::vector<std::vector<WorkBlockId>> predecessors(graph.blocks.size());
    std::vector<std::uint32_t> counts;
    counts.resize(graph.blocks.size());
    for (const auto& edge : graph.edges) {++counts[edge.target.value];}
    for (std::size_t b = 0; b < counts.size(); ++b) {
      predecessors[b].reserve(counts[b]);
    }
    for (const auto& edge : graph.edges) {predecessors[edge.target.value].push_back(edge.source);}
    std::vector<std::uint8_t> before(graph.blocks.size());
    std::vector<WorkBlockId> pending; pending.reserve(graph.blocks.size());
    before[rest.block.value] = 1; pending.push_back(rest.block);
    for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) for (const auto prior : predecessors[pending[cursor].value]) {
      if (prior == rest.block) return Error::kAllocation;
      if (!before[prior.value]) {before[prior.value] = 1; pending.push_back(prior);}
    }
    const auto prefix = [&](const ValueOp& op) {
      return op.life == ValueLife::kLive && before[op.block.value] &&
             (op.block != rest.block || op.order < rest.order);
    };
    // The arguments object and rest array copy raw invocation slots into
    // distinct allocations. The snapshot neither executes user code nor
    // publishes the rest array. The ABI still requires a proved native
    // arguments spelling when both share the source signature.
    const auto declaration_prefix = [&](const ValueOp& op) {
      return prefix(op) && !std::holds_alternative<ValueArgumentSnapshot>(op.operation);
    };
    bool private_prefix = false;
    bool early_closure = false;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (!declaration_prefix(op)) continue;
      early_closure |= std::holds_alternative<ValueFunctionCreation>(op.operation);
      private_prefix |= op.normal != LanguageEffect::kNone ||
                        op.before_throw != LanguageEffect::kNone ||
                        op.exceptional != ExceptionalCompletion::kImpossible;
    }
    std::vector<RestDeclarationEvent> declarations;
    if (private_prefix) {
      // A new path only: preserve the legacy proof/cost for pure transports.
      // An uncaught intrinsic pattern throw cannot observe an earlier private
      // rest allocation. Do not admit handlers, returns or other side paths.
      std::vector<bool> escapes(graph.ops.size());
      for (const auto& exit : graph.exceptional_exits)
        if (!exit.handler && exit.op.value < escapes.size()) escapes[exit.op.value] = true;
      for (const auto& edge : graph.edges) {
        if (edge.source != rest.block && before[edge.source.value] &&
            !before[edge.target.value]) {
          const auto& target = graph.blocks[edge.target.value];
          if (target.op_count == 1 && !target.edge_count && target.first_op.value < escapes.size() &&
              escapes[target.first_op.value]) {
            const auto* thrown = std::get_if<ValueThrow>(&graph.ops[target.first_op.value].operation);
            if (thrown && thrown->kind == ThrowKind::kPatternNonCoercible) continue;
          }
          refuse(Error::kOrder, graph.blocks[edge.source.value].first_op);
        }
      }
      // Borrow the same immutable topology already verified by the input owner;
      // do not allocate/redecode a second environment tree per rest proof.
      if (environments && (environments->revision != graph.revision ||
                           environments->cfg_revision != graph.cfg_revision))
        refuse(Error::kOrder, allocation);
      std::vector<std::optional<OpId>> allocated;
      if (environments) {
        const auto count = environments->flow.environments.Size();
        allocated.resize(count);
        for (const auto& entry : environments->flow.allocations) {
          if (entry.environment.value >= allocated.size() ||
              entry.instruction >= graph.ops.size())
            refuse(Error::kOrder, allocation);
          if (prefix(graph.ops[entry.instruction]))
            allocated[entry.environment.value] = OpId{entry.instruction};
        }
      }
      // Indirect calls and heap operations cannot access a strict invocation's
      // unmapped slots or private frame unless a local closure can provide it.
      // The declaration cases below own every admitted environment access and
      // no other admitted instruction creates or passes a local frame handle.
      // Source call verification independently excludes direct eval.
      const bool isolated_frame = frame_evidence.strictness == Strictness::kStrict && !early_closure;
      constexpr auto callback_effects = LanguageEffect::kHeapRead |
          LanguageEffect::kHeapWrite | LanguageEffect::kGlobalAccess |
          LanguageEffect::kAllocation | LanguageEffect::kUserCode;
      declarations.reserve(graph.ops.size());
      if (guarded_reads && guarded_reads->revision == graph.revision &&
          guarded_reads->cfg_revision == graph.cfg_revision) {
        // The file input proved the raw read, guard and every value use.
        // Its uncaught failure cannot observe the newly allocated rest array.
        // Both events stay at their original sites in the recovered method.
        for (const auto& pair : guarded_reads->reads) {
          if (pair.handler || !prefix(graph.ops[pair.read.value]) ||
              !prefix(graph.ops[pair.guard.value]) ||
              !std::holds_alternative<ValueLexicalLoad>(
                  graph.ops[pair.read.value].operation)) continue;
          declarations.push_back({pair.read, RestDeclarationRole::kGuardedCellLoad});
          declarations.push_back({pair.guard, RestDeclarationRole::kCellGuard});
        }
      }
      const auto* modules = frame_evidence.modules;
      if (modules && modules->revision == graph.revision &&
          modules->cfg_revision == graph.cfg_revision) {
        // The phased module owner has proved read/guard correspondence. An
        // ordinary binding read cannot expose this invocation's rest array.
        // Keep the actual read and any TDZ guard in the body in original order.
        // Lazy reads may execute dependency code and need a different proof.
        for (const auto& evaluation : modules->evaluations) {
          const auto& pair = evaluation.pair;
          if (pair.approximate || evaluation.read.loading != ModuleLoading::kOrdinary)
            continue;
          if (pair.read.value >= graph.ops.size() ||
              (pair.guard && pair.guard->value >= graph.ops.size()))
            refuse(Error::kOrder, pair.read);
          const auto& read = graph.ops[pair.read.value];
          if (!prefix(read)) continue;
          const auto* operation = std::get_if<ValueModuleRead>(&read.operation);
          if (!operation || *operation != evaluation.read ||
              read.normal != LanguageEffect::kModuleRead ||
              read.before_throw != read.normal ||
              read.exceptional != ExceptionalCompletion::kMayThrow)
            refuse(Error::kOrder, pair.read);
          if (pair.guard) {
            if (!prefix(graph.ops[pair.guard->value])) continue;
            declarations.push_back({*pair.guard, RestDeclarationRole::kModuleGuard});
          }
          declarations.push_back({pair.read, RestDeclarationRole::kModuleRead});
        }
      }
      std::sort(declarations.begin(), declarations.end(), [](const auto& a, const auto& b) {
        return a.operation < b.operation;
      });
      const auto checked_prefix_count = declarations.size();
      std::size_t next_checked = 0;
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i];
        if (!declaration_prefix(op)) continue;
        const OpId id{static_cast<std::uint32_t>(i)};
        if (next_checked < checked_prefix_count && declarations[next_checked].operation == id) {
          ++next_checked;
          continue;
        }
        if (op.normal == LanguageEffect::kNone &&
            op.before_throw == LanguageEffect::kNone &&
            op.exceptional == ExceptionalCompletion::kImpossible)
          continue;
        if (std::holds_alternative<ValueEnvironmentPush>(op.operation)) {
          // RuntimeNewLexicalEnv installs private Hole-filled storage; only
          // resource failure is crossed (already excluded by the source owner).
          if (op.exception_cause != ExceptionCause::kResourceExhaustion ||
              op.use_count != 0)
            refuse(Error::kOrder, id);
          declarations.push_back({id, RestDeclarationRole::kEnvironment});
          continue;
        }
        if (const auto* function =
                std::get_if<ValueFunctionCreation>(&op.operation)) {
          // interpreter-inl.cpp DEFINEFUNC / RuntimeDefinefunc: immutable pool
          // lookup, allocation and env/module/home attachment, no invocation.
          // Target-kind/capture admission remains the real family owner's job.
          constexpr auto effects =
              LanguageEffect::kEnvironmentRead | LanguageEffect::kModuleRead |
              LanguageEffect::kHeapRead | LanguageEffect::kAllocation;
          if (function->kind != CreationKind::kFunction ||
              function->home_object != HomeObjectInput::kCurrentFunction ||
              op.normal != effects || op.before_throw != effects ||
              op.exceptional != ExceptionalCompletion::kMayThrow)
            refuse(Error::kOrder, id);
          declarations.push_back({id, RestDeclarationRole::kFunction});
          continue;
        }
        const auto* store = std::get_if<ValueLexicalStore>(&op.operation);
        const auto* load = std::get_if<ValueLexicalLoad>(&op.operation);
        if (store || load) {
          const auto effects = LanguageEffect::kEnvironmentRead |
              (store ? LanguageEffect::kLexicalWrite : LanguageEffect::kLexicalRead);
          if (!environments || op.normal != effects ||
              op.before_throw != LanguageEffect::kNone ||
              op.exceptional != ExceptionalCompletion::kImpossible ||
              op.use_count != (store ? 1 : 0) || i >= environments->flow.before.size() ||
              !environments->flow.before[i])
            refuse(Error::kOrder, id);
          const auto resolved = environments->flow.environments.Resolve(
              *environments->flow.before[i], store ? store->address : load->address);
          const auto* binding = std::get_if<LexicalBinding>(&resolved);
          const auto* local =
              binding ? std::get_if<EnvironmentId>(&binding->environment)
                      : nullptr;
          const bool private_cell = local && local->value < allocated.size() &&
              allocated[local->value];
          if (load) {
            // A Language-valued load of a real enclosing binding can stay
            // in place too. Its slot belongs to an earlier activation, so
            // this method's rest allocation does not change the binding.
            const bool enclosing_cell = isolated_frame && binding &&
                std::holds_alternative<CapturedDepth>(binding->environment);
            if ((!private_cell && !enclosing_cell) || !op.result ||
                !graph.values[op.result->value].domain.IsLanguage())
              refuse(Error::kOrder, id);
            declarations.push_back({id, RestDeclarationRole::kCellLoad});
            continue;
          }
          if (!private_cell) refuse(Error::kOrder, id);
          const auto& use = graph.uses[op.first_use.value];
          const auto* value = std::get_if<ValueId>(&use.operand);
          if (use.role != OperandRole::kStoredValue ||
              (value && !graph.values[value->value].domain.IsLanguage()))
            refuse(Error::kOrder, id);
          declarations.push_back({id, RestDeclarationRole::kCellStore});
          continue;
        }
        const auto observed = static_cast<std::uint16_t>(op.normal | op.before_throw);
        const bool literal_allocation = observed == static_cast<std::uint16_t>(LanguageEffect::kAllocation) &&
            (std::holds_alternative<ValueArrayAllocation>(op.operation) ||
             std::holds_alternative<ValueObjectAllocation>(op.operation));
        if (isolated_frame && (literal_allocation || (observed & static_cast<std::uint16_t>(LanguageEffect::kUserCode))) &&
            (observed & ~static_cast<std::uint16_t>(callback_effects)) == 0) {
          declarations.push_back({id, RestDeclarationRole::kIsolatedEvaluation});
          continue;
        }
        // Moving the private allocation cannot affect a language-valued
        // Hole check. Guard elimination still requires cell initialization
        // evidence in the evaluation plan.
        if (isolated_frame && std::holds_alternative<ValueGuard>(op.operation) &&
            op.use_count == 1 && op.first_use.value < graph.uses.size()) {
          const auto& use = graph.uses[op.first_use.value];
          const auto* value = std::get_if<ValueId>(&use.operand);
          if (use.owner == decltype(use.owner){id} && use.life == ValueLife::kLive &&
              use.role == OperandRole::kGuardValue && use.purpose == ReadPurpose::kOperand && value &&
              value->value < graph.values.size() &&
              graph.values[value->value].life == ValueLife::kLive &&
              graph.values[value->value].domain.IsLanguage()) {
            declarations.push_back({id, RestDeclarationRole::kCellGuard});
            continue;
          }
        }
        // Unproved guards, class creation and frame-observing evaluations
        // can expose or interrupt initialization of these private cells.
        refuse(Error::kOrder, id);
      }
    }
    // COPYRESTARGS reads the original physical slot implicitly. Find writes
    // in the decoded body and join them to the working CFG by provenance:
    // async and other normalizers may remove or rebase instruction sites.
    const auto physical = *window->At(first);
    struct ArgumentWrite { abc::CodeOffset pc; bool mapped = false; };
    std::vector<ArgumentWrite> writes;
    for (const auto& instruction : body.instructions) {
      const auto accesses = abc::GetRegisterAccesses(instruction.decoded, frame.registers);
      const auto* known = std::get_if<abc::RegisterAccesses>(&accesses);
      if (!known) return Error::kFrame;
      for (std::size_t i = 0; i < known->count; ++i) {
        const auto& range = known->windows[i];
        if (range.access == abc::OperandAccess::kRead ||
            physical.value < range.first.value ||
            physical.value - range.first.value >= range.count) continue;
        if (writes.size() == writes.capacity()) {
          const auto growth = std::min(body.instructions.size() - writes.size(),
                                       std::max(std::size_t{1}, writes.size()));
          const auto capacity = writes.size() + growth;
          writes.reserve(capacity);
        }
        writes.push_back({instruction.offset});
        break;
      }
    }
    if (!writes.empty()) {
      for (const auto mapped : graph.input.sites) {
        if (!mapped) continue;
        if (mapped->value >= graph.ops.size()) return Error::kFrame;
        const auto& op = graph.ops[mapped->value];
        if (op.origin.value >= graph.origins.size()) return Error::kFrame;
        const auto& origin = graph.origins[op.origin.value];
        const auto pc = origin.original.value_or(origin.pc);
        const auto write = std::lower_bound(writes.begin(), writes.end(), pc,
            [&](const ArgumentWrite& candidate, abc::CodeOffset site) {
              return candidate.pc < site;
            });
        if (write == writes.end() || write->pc != pc) continue;
        if (before[op.block.value] && (op.block != rest.block || op.order < rest.order))
          refuse(Error::kArgumentUse, *mapped);
        write->mapped = true;
      }
      for (const auto& write : writes) {
        // Once a write is absent from the working CFG, that graph cannot
        // prove it was outside the prefix of this implicit frame read.
        if (write.mapped) continue;
        if (failure) *failure = {Error::kArgumentUse, {}, write.pc};
        return Error::kArgumentUse;
      }
    }
    // Follow the last declared scalar's transparent def-use transports once.
    // It may be copied and overwritten, but cannot become an observable array
    // value merely because the source signature now binds ...rest.
    std::vector<std::uint8_t> tainted(graph.values.size());
    std::vector<ValueId> values; values.reserve(graph.values.size());
    const auto mark = [&](ValueId id) {if (!tainted[id.value]) {tainted[id.value] = 1; values.push_back(id);}};
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      const auto* entry = std::get_if<EntryDefinition>(&graph.values[i].origin);
      const auto* parameter = entry ? std::get_if<ParameterEntry>(entry) : nullptr;
      if (parameter && parameter->index == first) mark({static_cast<std::uint32_t>(i)});
    }
    std::optional<std::vector<std::uint8_t>> overwritten;
    const auto private_overwrites = [&]() -> const std::vector<std::uint8_t>& {
      if (overwritten) return *overwritten;
      overwritten.emplace(graph.ops.size());
      if (!environments || !rest.result) return *overwritten;
      // Actual cells and immutable value identities, not lexical depth/slot or
      // instruction adjacency. Every scalar store admitted below is already in
      // the closed, private declaration prefix proved above.
      std::optional<CellPlan> owned_cells;
      if (!frame_evidence.cells) {
        auto cells_result = graph.phases.empty()
            ? BuildCellPlan(graph, *environments)
            : BuildPhasedCellPlan(graph, *environments);
        if (const auto* error = std::get_if<CellError>(&cells_result)) {
          if (*error == CellError::kResourceLimit) throw Error::kResourceLimit;
          if (*error == CellError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kOrder;
        }
        owned_cells = std::get<CellPlan>(std::move(cells_result));
      }
      const auto& cells = frame_evidence.cells ? *frame_evidence.cells : *owned_cells;
      if (cells.revision != graph.revision || cells.cfg_revision != graph.cfg_revision ||
          cells.operations.size() != graph.ops.size())
        throw Error::kOrder;
      DominatorTree dominators;
      const auto flow = [&](auto checked) {
        if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
          if (*error == ValueAvailabilityError::kResourceLimit) throw Error::kResourceLimit;
          if (*error == ValueAvailabilityError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kOrder;
        }
        auto& proof = std::get<0>(checked);

        dominators = std::move(proof.dominators);
      };
      if (graph.phases.empty()) flow(VerifyValueFlow(graph));
      else flow(VerifyPhasedValueFlow(graph));
      auto identities_result = AnalyzeValueIdentities(graph);
      if (const auto* error = std::get_if<ValueSimplifyError>(&identities_result)) {
        if (*error == ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kOrder;
      }
      const auto& identities = std::get<ValueIdentities>(identities_result);

      // Conservative observation frontier: all effects, possible throws and
      // publication exits after the private prefix. We do not yet distinguish
      // disjoint heap effects. Euler extrema index the whole frontier once;
      // no per-cell graph walk or quadratic dominance scan.
      constexpr auto absent = std::numeric_limits<std::uint32_t>::max();
      std::vector<std::uint32_t> earliest(graph.blocks.size(), absent);
      std::uint32_t low = absent, high = 0;
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i];
        if (op.life != ValueLife::kLive || prefix(op) || i == allocation->value)
          continue;
        if (op.normal == LanguageEffect::kNone &&
            op.before_throw == LanguageEffect::kNone &&
            op.exceptional == ExceptionalCompletion::kImpossible &&
            !std::holds_alternative<ValueReturn>(op.operation) &&
            !std::holds_alternative<ValueThrow>(op.operation)) continue;
        const auto& node = dominators.nodes[op.block.value];
        if (!node.begin) continue;
        low = std::min(low, node.begin); high = std::max(high, node.begin);
        earliest[op.block.value] = std::min(earliest[op.block.value], op.order);
      }
      enum class Overwrite : std::uint8_t { kUnproved, kBeforeObservation, kPrefixRead };
      std::vector<Overwrite> replaced(cells.cells.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i];
        if (op.life != ValueLife::kLive || !cells.operations[i]) continue;
        const auto cell = *cells.operations[i];
        if (prefix(op)) {
          // Replacing the rest scalar after allocation cannot erase a
          // read that may already have observed it in the same cell.
          if (std::holds_alternative<ValueLexicalLoad>(op.operation))
            replaced[cell.value] = Overwrite::kPrefixRead;
          continue;
        }
        if (!std::holds_alternative<ValueLexicalStore>(op.operation) ||
            op.use_count != 1 || replaced[cell.value] == Overwrite::kPrefixRead ||
            op.exceptional != ExceptionalCompletion::kImpossible) continue;
        const auto* local = std::get_if<AllocatedCell>(&cells.cells[cell.value].storage);
        if (!local || !prefix(graph.ops[local->allocation.value])) continue;
        const auto& use = graph.uses[op.first_use.value];
        const auto* value = std::get_if<ValueId>(&use.operand);
        if (!value || use.role != OperandRole::kStoredValue ||
            identities.canonical[value->value] != identities.canonical[rest.result->value])
          continue;
        const auto& node = dominators.nodes[op.block.value];
        if (node.begin && node.begin <= low && high < node.end &&
            op.order <= earliest[op.block.value])
          replaced[cell.value] = Overwrite::kBeforeObservation;
      }
      for (const auto& event : declarations) {
        if (event.role == RestDeclarationRole::kCellStore &&
            cells.operations[event.operation.value] &&
            replaced[cells.operations[event.operation.value]->value] ==
                Overwrite::kBeforeObservation)
          (*overwritten)[event.operation.value] = 1;
      }
      return *overwritten;
    };
    for (std::size_t cursor = 0; cursor < values.size(); ++cursor) {
      for (auto use = graph.values[values[cursor].value].first_use; use; use = graph.uses[use->value].next) {
        const auto& occurrence = graph.uses[use->value]; if (occurrence.life != ValueLife::kLive) continue;
        if (const auto* phi = std::get_if<ValueId>(&occurrence.owner)) {mark(*phi); continue;}
        const auto* owner = std::get_if<OpId>(&occurrence.owner); if (!owner) return Error::kArgumentUse;
        const auto& op = graph.ops[owner->value]; if (op.life != ValueLife::kLive) continue;
        if (prefix(op) && std::holds_alternative<ValueLexicalStore>(op.operation) &&
            private_overwrites()[owner->value]) continue;
        if (std::holds_alternative<ValueArgumentSnapshot>(op.operation) &&
            use->value == op.first_use.value + first &&
            occurrence.role == OperandRole::kArgument &&
            occurrence.purpose == ReadPurpose::kProtocol) continue;
        if (!std::holds_alternative<ValueCopy>(op.operation) || !op.result)
          refuse(Error::kArgumentUse, *owner);
        mark(*op.result);
      }
    }
    return RestOwnership{{}, {}, std::move(declarations)};
  } catch (const RestOwnershipError error) {
    if (failure) failure->kind = error;
    return error;
  } catch (const std::bad_alloc&) {
    return RestOwnershipError::kResourceLimit;
  } catch (const std::length_error&) {
    return RestOwnershipError::kResourceLimit;
  }
}
std::variant<RestOwnership, RestOwnershipError> VerifyRestOwnership(
    const analysis::ValueProgram& graph, const abc::MethodBody& body,
    const abc::FrameLayout& frame, std::uint16_t first,
    const RestOwnership& candidate,
    const analysis::ValueEnvironments* environments,
    const analysis::GuardedReads* guarded_reads, RestFrameEvidence frame_evidence) {
  auto actual = ProveRestOwnership(graph, body, frame, first, nullptr,
                                   environments, guarded_reads, frame_evidence);
  if (auto* proof = std::get_if<RestOwnership>(&actual)) {
    if (proof->declarations.size() != candidate.declarations.size())
      return RestOwnershipError::kOrder;
    const auto count = proof->declarations.size();
    for (std::size_t i = 0; i < count; ++i)
      if (proof->declarations[i] != candidate.declarations[i])
        return RestOwnershipError::kOrder;
  }
  return actual;
}
}

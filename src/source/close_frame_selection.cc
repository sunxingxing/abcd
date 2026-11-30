#include "close_frame_selection.h"

#include <algorithm>
#include <bit>

#include "close_frame_receivers.h"
#include "recovery_scratch.h"
#include "abcd/analysis/environment_slot_writes.h"
#include "abcd/analysis/exception_binding_view.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_phi.h"
#include "family_tree.h"
#include "phased_function_file.h"

namespace abcd::source {
namespace {
using namespace analysis;

template<class T>
void Reserve(std::vector<T>& values, std::size_t count, TreeCheckBudget& budget) {
  budget.Admit(count, sizeof(T));
  values.reserve(count);
  budget.Admit(values.capacity() - count, sizeof(T));
}

struct SourceRead {
  ExprId expression;
  CapturedSlot selected;
};

// A source return activates its marker only after evaluating the full payload.
// The native close and the physical loss of a frame need not be adjacent.
// Compare the two bits at each actual read across normal and exceptional arcs.
constexpr unsigned kTransition = 1, kMarker = 2;
constexpr unsigned kBefore = 1U << 0, kAfter = 1U << (kTransition | kMarker);
bool TraceMarkers(const ExceptionFlow& flow, std::span<CloseFramePhase> routes,
                  const OriginalIterations& iteration, const FunctionTree& tree,
                  std::vector<StmtId>& returns, TreeCheckBudget& budget) {
  if (iteration.closes.size() != iteration.view.closes.size()) return false;
  const auto exit_count = std::ranges::count_if(iteration.view.closes, [&](const auto& close) {
    budget.Step();
    return close && close->pending.kind == PendingCompletionKind::kReturn;
  });
  Reserve(returns, exit_count, budget);
  for (std::size_t i = 0; i < iteration.closes.size(); ++i) {
    budget.Step();
    const auto& close = iteration.view.closes[i];
    if (!close || close->pending.kind != PendingCompletionKind::kReturn) continue;
    // BindCloseActions independently verifies the return's abrupt edge enters
    // this chain of native closes, with no intervening source finally.
    if (!iteration.loops[close->protocol.value].advance_callee) return false;
    const auto stmt = iteration.closes[i];
    if (!stmt || stmt->value >= tree.statements.size() ||
        !std::holds_alternative<ReturnStmt>(tree.statements[stmt->value].statement)) return false;
    const auto edge = close->entry;
    if (edge.source.value >= flow.nodes.size() ||
        edge.successor >= flow.nodes[edge.source.value].successor_count) return false;
    routes[edge.source.value].marker_edges |= 1U << edge.successor;
    returns.push_back(*stmt);
  }
  if (returns.empty()) return false;
  std::sort(returns.begin(), returns.end(), [&](auto a, auto b) { budget.Step(); return a < b; });
  returns.erase(std::unique(returns.begin(), returns.end()), returns.end());
  struct Visit { ExceptionNodeId phase; unsigned state; };
  RecoveryScratch scratch(budget);
  std::pmr::vector<Visit> pending(&scratch);
  constexpr auto state_count = 1 + (kTransition | kMarker);
  pending.reserve(flow.nodes.size() * state_count);
  const auto visit = [&](ExceptionNodeId phase, unsigned state) {
    auto& seen = routes[phase.value].reached;
    if (seen & (1U << state)) return;
    seen |= 1U << state;
    pending.push_back({phase, state});
  };
  visit({}, 0);
  for (std::size_t i = 0; i < pending.size(); ++i) {
    budget.Step();
    const auto [phase, state] = pending[i];
    const auto& node = flow.nodes[phase.value];
    const auto& route = routes[phase.value];
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      if (route.Inactive(e)) continue;
      const auto dest = node.successors[e].target;
      if ((state & kTransition) && routes[dest.value].blocked_commit) continue;
      unsigned next = state;
      if (route.transition_edges & (1U << e)) next |= kTransition;
      if (route.marker_edges & (1U << e)) next |= kMarker;
      visit(dest, next);
    }
  }
  return true;
}

std::optional<ExceptionNodeId> Commit(const ValueProgram& graph, const ValueOp& op) {
  if (!op.result) return {};
  const auto* def = std::get_if<OpResult>(&graph.values[op.result->value].origin);
  if (!def || !def->commit) return {};
  return graph.phases[def->commit->value].input;
}

std::optional<std::uint32_t> ModuleCreatorFrames(const ExternalFamilyCapture& parent) {
  const auto creator = parent.creator;
  if (!parent.source.tree.module_entry || parent.source.tree.tree.method != creator.Method()) return {};
  const auto creation = parent.source.creation;
  const auto& graph = creator.Graph();
  if (creation.value >= graph.ops.size()) return {};
  const auto* operation = std::get_if<ValueClassCreation>(&graph.ops[creation.value].operation);
  if (!operation || operation->kind != abc::ClassKind::kOrdinary) return {};
  // The pinned GenerateProgram passes GlobalEnv to the module function.
  // Ordinary ClassCreation captures its current chain unchanged. Its final
  // parent is therefore outside the LexicalEnv chain used by LD/STLEXVAR.
  const auto chain = creator.CaptureChainAt(creation);
  if (!chain || chain->outer.value) return {};
  return chain->locals;
}

std::optional<abc::CodeOffset> FindModuleEntryAccess(const ExceptionFlow& flow,
    std::span<const EnvironmentCaptureTransitionSite> sites,
    const ExternalFamilyCapture& parent, TreeCheckBudget& budget) {
  const auto creator_frames = ModuleCreatorFrames(parent);
  if (!creator_frames) return {};
  std::optional<abc::CodeOffset> entry_access;
  std::uint32_t closest = UINT32_MAX;
  for (const auto& site : sites) {
    budget.Step();
    const auto* chain = site.after_transition.Witness();
    if (!chain || site.after_transition.hops >= closest) continue;
    const auto& insn = flow.instructions[flow.nodes[site.phase.value].instruction.value];
    const auto* load = std::get_if<LexicalLoad>(&insn.operation);
    const auto* store = std::get_if<LexicalStore>(&insn.operation);
    if (!load && !store) continue;
    const auto depth = load ? load->address.depth.value : store->address.depth.value;
    if (depth >= chain->locals &&
        std::uint64_t{chain->outer.value} + depth - chain->locals >= *creator_frames) {
      // Every retained witness extends earlier witnesses. Prefer the first
      // invalid access along a retained path, even across a loop backedge.
      entry_access = insn.origin.value_or(insn.pc);
      closest = site.after_transition.hops;
    }
  }
  return entry_access;
}

bool ReadSelection(const FilePhasedFunction& method, const FunctionTree& tree,
                   const OriginalFlow& original, std::vector<SourceRead>& reads,
                   std::vector<StmtId>& returns, const ExternalFamilyCapture& parent,
                   std::optional<abc::CodeOffset>& entry_access, TreeCheckBudget& budget) {
  const auto& graph = method.Phases().Graph();
  const auto& flow = method.Phases().TreeInput(method.Body()).input.flow;
  const auto& canonical = original.canonical_values;
  if (!original.cells || !original.iterations || canonical.size() != graph.values.size()) return false;
  RecoveryScratch scratch(budget);
  std::pmr::vector<std::optional<OpId>> loads(graph.values.size(), {}, &scratch);
  std::pmr::vector<std::optional<OpId>> phases(flow.nodes.size(), {}, &scratch);
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step();
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive) continue;
    phases[graph.phases[op.block.value].input.value] = OpId{i};
    if (!op.result || !std::holds_alternative<ValueLexicalLoad>(op.operation)) continue;
    const auto& ref = original.cells->references[i];
    if (ref && ref->kind == CellAccessKind::kLoad &&
        std::holds_alternative<CapturedDepth>(original.cells->bindings[ref->cell.value].storage.environment)) {
      const auto value = canonical[op.result->value];
      if (loads[value.value]) return false;
      loads[value.value] = OpId{i};
    }
  }
  std::pmr::vector<CloseFramePhase> routes(flow.nodes.size(), {}, &scratch);
  std::pmr::vector<EnvironmentFrameEdge> transitions(&scratch), inactive(&scratch);
  transitions.reserve(tree.conditional_binding_join->arrivals.size());
  for (const auto& arrival : tree.conditional_binding_join->arrivals) {
    budget.Step();
    if (arrival.source.value >= flow.nodes.size()) return false;
    const auto& node = flow.nodes[arrival.source.value];
    if (arrival.successor >= node.successor_count || arrival.successor >= node.successors.size()) return false;
    const auto& arc = node.successors[arrival.successor];
    if (arc.kind != ExceptionArcKind::kException || arc.target.value >= routes.size()) return false;
    const EnvironmentFrameEdge edge{arrival.source, arrival.successor, arc.kind};
    auto& route = routes[arrival.source.value];
    switch (arrival.kind) {
      case FrameCloseArrivalKind::kNonThrowingComparison:
        inactive.push_back(edge);
        route.inactive_edges |= 1U << arrival.successor;
        break;
      case FrameCloseArrivalKind::kCloseFailure:
        transitions.push_back(edge);
        route.transition_edges |= 1U << arrival.successor;
        routes[arc.target.value].transition_target = true;
        break;
    }
  }
  if (transitions.empty()) return false;
  std::pmr::vector<ExceptionNodeId> observations(&scratch), blocked(&scratch);
  std::pmr::vector<CloseReceiverUse> cuts(&scratch);
  const auto receiver = [&](const ValueOp& op) {
    if (const auto* named = std::get_if<ValueNamedRead>(&op.operation)) return named->lookup == PropertyLookup::kObject;
    if (const auto* keyed = std::get_if<ValuePropertyRead>(&op.operation)) return keyed->lookup == PropertyLookup::kObject;
    return false;
  };
  for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
    budget.Step();
    const auto& node = flow.nodes[n];
    if (node.phase != ExceptionPhase::kBefore) continue;
    if (EnvironmentFrames::Observe(flow.instructions[node.instruction.value].operation)) observations.push_back({n});
    if (!phases[n]) continue;
    const auto& op = graph.ops[phases[n]->value];
    if (!receiver(op)) continue;
    for (const auto& use : std::span(graph.uses).subspan(op.first_use.value, op.use_count)) {
      budget.Step();
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (use.role != OperandRole::kBase || !value) continue;
      const auto base = loads[canonical[value->value].value];
      if (!base) continue;
      const auto commit = Commit(graph, op);
      if (!commit) return false;
      cuts.push_back({{n}, *value});
      routes[commit->value].blocked_commit = true;
      blocked.push_back(*commit);
    }
  }
  auto traced = AnalyzeEnvironmentCaptureTransitions(flow, transitions, blocked, observations, budget.Remaining(), inactive);
  const auto* trace = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!trace) return false;
  budget.Admit(trace->sites.capacity(), sizeof(EnvironmentCaptureTransitionSite));
  budget.Step(trace->work);
  // A fixed after-transition chain can also run out of lexical frames. Keep
  // the original access site even if marker placement has no source proof.
  entry_access = FindModuleEntryAccess(flow, trace->sites, parent, budget);
  if (!trace->exact) return false;
  if (!TraceMarkers(flow, routes, *original.iterations, tree, returns, budget)) return false;
  Reserve(reads, trace->sites.size(), budget);
  for (const auto& site : trace->sites) {
    budget.Step();
    const auto* after = site.after_transition.Fixed();
    if (!after) continue;
    const auto* before = site.before_transition.Fixed();
    const auto n = site.phase.value;
    if (!phases[n] || !before) return false;
    const auto id = *phases[n];
    const auto* load = std::get_if<ValueLexicalLoad>(&graph.ops[id.value].operation);
    const auto& ref = original.cells->references[id.value];
    if (!load || !ref || ref->kind != CellAccessKind::kLoad) return false;
    const auto& addr = load->address;
    const auto& binding = original.cells->bindings[ref->cell.value];
    const auto* captured = std::get_if<CapturedDepth>(&binding.storage.environment);
    const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[ref->expression.value].expression);
    if (!captured || !symbol || symbol->symbol != binding.binding || addr.slot.value != binding.storage.slot.value ||
        addr.depth.value < before->locals || addr.depth.value < after->locals) return false;
    const auto depth = [&](const CaptureChain& chain) {
      return std::uint64_t{chain.outer.value} + addr.depth.value - chain.locals;
    };
    const auto shifted = depth(*after);
    if (depth(*before) != captured->value || shifted > UINT32_MAX ||
        (routes[n].reached & ~(kBefore | kAfter))) return false;
    routes[n].selected_read = true;
    reads.push_back({ref->expression, {{static_cast<std::uint32_t>(shifted)}, addr.slot}});
  }
  // Every reachable blocked property consumes one of the post-transition
  // reads above. The creator must now prove each selected value is nullish.
  return !reads.empty() && VerifyCloseReceivers(flow, graph, routes, transitions, cuts, budget);
}

using FrameSlot = std::pair<EnvironmentFrameId, std::uint16_t>;
using AllocatedSlot = std::pair<EnvironmentId, std::uint16_t>;
struct ParentRead {
  FrameSlot slot;
  AllocatedSlot local;
  ExprId expression;
};
std::optional<SpecialValue> StoreValue(const ValueProgram& graph, const ValueOp& store,
                                      std::span<const ValueId> canonical, bool module) {
  if (!std::holds_alternative<ValueLexicalStore>(store.operation) || store.use_count != 1) return {};
  const auto& operand = graph.uses[store.first_use.value].operand;
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value) {
    const auto* literal = std::get_if<SpecialValue>(&operand);
    if (literal && (*literal == SpecialValue::kUndefined || *literal == SpecialValue::kNull)) return *literal;
    return {};
  }
  const auto& origin = graph.values[canonical[value->value].value].origin;
  if (const auto* entry = std::get_if<EntryDefinition>(&origin);
      entry && module && std::holds_alternative<NewTargetEntry>(*entry)) return SpecialValue::kUndefined;
  const auto* source = std::get_if<OpResult>(&origin);
  const auto literal = source ? ImmediateCopyOperand(graph, source->op) : std::nullopt;
  if (!literal) return {};
  const auto* scalar = std::get_if<SpecialValue>(&*literal);
  if (scalar && (*scalar == SpecialValue::kUndefined || *scalar == SpecialValue::kNull)) return *scalar;
  return {};
}

bool ProveCreatorCells(const ExternalFamilyCapture& parent, std::span<const SourceRead> reads,
                       CloseFrameSelection& selection, TreeCheckBudget& budget) {
  const auto creator = parent.creator;
  if (!creator.Phase()) return false;
  const auto creation = parent.source.creation;
  const auto point = creator.Point(creation);
  const auto& source = parent.source.tree;
  if (!source.flow.original || !source.flow.original->cells) return false;
  const auto* layout = source.flow.original->environments.get();
  if (!point || !layout ||
      creation.value >= layout->flow.before.size() || !layout->flow.before[creation.value]) return false;
  const auto& graph = creator.Graph();
  const auto& input = creator.Phase()->Phases().TreeInput(creator.Body()).input.flow;
  auto built = EnvironmentFrames::Build(input, budget.Remaining());
  const auto* frames = std::get_if<EnvironmentFrames>(&built);
  if (!frames) return false;
  budget.Admit(frames->AllocatedBytes(), 1); budget.Step(frames->Work());
  const auto current = frames->Before(point->before);
  if (!current) return false;
  std::vector<ParentRead> requested;
  std::vector<EnvironmentCaptureSlot> captures;
  Reserve(requested, reads.size(), budget); Reserve(captures, reads.size(), budget);
  // Local EnvironmentIds belong to the exact verified tree. Join them to
  // physical frame definitions by the allocation's raw instruction identity.
  std::vector<std::optional<ExceptionNodeId>> allocations;
  budget.Array(allocations, layout->flow.allocations.size());
  for (const auto& allocation : layout->flow.allocations) {
    budget.Step();
    if (allocation.environment.value >= allocations.size() || allocation.instruction >= graph.ops.size())
      return false;
    allocations[allocation.environment.value] = graph.phases[graph.ops[allocation.instruction].block.value].input;
  }
  for (const auto& read : reads) {
    budget.Step();
    const auto selected = frames->ResolveCell({*current, {}}, read.selected.depth, read.selected.slot);
    const auto* physical = std::get_if<EnvironmentFrameAncestor>(&selected);
    if (!physical || physical->depth.value || !std::holds_alternative<EnvironmentFramePush>(
            frames->Definition(physical->frame))) return false;
    const auto local = layout->flow.environments.ResolveCapture(*layout->flow.before[creation.value],
        read.selected.depth, read.selected.slot);
    const auto* binding = std::get_if<LexicalBinding>(&local);
    const auto* id = binding ? std::get_if<EnvironmentId>(&binding->environment) : nullptr;
    const auto& push = std::get<EnvironmentFramePush>(frames->Definition(physical->frame));
    if (!id || id->value >= allocations.size() || !allocations[id->value] ||
        input.nodes[push.phase.value].instruction != input.nodes[allocations[id->value]->value].instruction)
      return false;
    requested.push_back({{physical->frame, read.selected.slot.value}, {*id, binding->slot.value}, read.expression});
    captures.push_back({point->before, read.selected.depth, read.selected.slot});
  }
  auto overwritten = AnalyzeEnvironmentSlotWrites(input, *frames, captures, budget.Remaining());
  const auto* facts = std::get_if<EnvironmentSlotWrites>(&overwritten);
  if (!facts) return false;
  budget.Admit(facts->AllocatedBytes(), 1); budget.Step(facts->work);
  struct Cell {
    FrameSlot key;
    std::optional<SpecialValue> value;
    bool initialized = false;
  };
  std::vector<Cell> cells;
  Reserve(cells, requested.size(), budget);
  for (const auto& read : requested) cells.push_back({read.slot});
  std::sort(cells.begin(), cells.end(), [&](const auto& a, const auto& b) { budget.Step(); return a.key < b.key; });
  cells.erase(std::unique(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.key == b.key; }), cells.end());
  const auto lookup = [&](FrameSlot key) -> Cell* {
    budget.Step(std::bit_width(cells.size()) + 1);
    const auto it = std::ranges::lower_bound(cells, key, {}, &Cell::key);
    return it != cells.end() && it->key == key ? &*it : nullptr;
  };
  for (const auto& use : facts->uses) {
    budget.Step();
    if (use.use == EnvironmentSlotUse::kCapture && use.phase == point->before && use.overwritten)
      if (auto* cell = lookup({use.frame, use.slot.value})) cell->initialized = true;
  }
  std::span<const ValueId> canonical = source.flow.original->canonical_values;
  ValueIdentities identities;
  if (canonical.empty()) {
    auto built_ids = AnalyzeValueIdentities(graph, budget.Remaining());
    if (!std::holds_alternative<ValueIdentities>(built_ids)) return false;
    identities = std::get<ValueIdentities>(std::move(built_ids));
    budget.Admit(identities.allocated_bytes, 1);
    budget.Step(identities.work);
    canonical = identities.canonical;
  }
  if (canonical.size() != graph.values.size()) return false;
  std::vector<std::optional<OpId>> operations;
  budget.Array(operations, input.nodes.size());
  for (const auto& site : graph.phases) {
    budget.Step(); if (site.phase == ExceptionPhase::kBefore && site.operation) operations[site.input.value] = site.operation;
  }
  for (const auto& obs : frames->Observations()) {
    budget.Step();
    const auto* access = std::get_if<EnvironmentFrameCellAccess>(&obs.operation);
    if (!access || access->kind != EnvironmentFrameAccessKind::kWrite) continue;
    const auto& def = frames->Definition(obs.ancestor.frame);
    if (std::holds_alternative<EnvironmentFrameEntry>(def)) continue; // predates every creator allocation
    if (!std::holds_alternative<EnvironmentFramePush>(def) || obs.ancestor.depth.value) return false;
    auto* cell = lookup({obs.ancestor.frame, access->address.slot.value});
    if (!cell) continue;
    const auto op = operations[obs.phase.value];
    if (!op) return false;
    const auto value = StoreValue(graph, graph.ops[op->value], canonical, creator.Phase()->IsModuleEntry());
    if (!value || (cell->value && *cell->value != *value)) return false;
    cell->value = value;
  }
  struct Local { AllocatedSlot slot; SymbolId symbol; };
  std::vector<Local> locals;
  Reserve(locals, source.flow.original->cells->bindings.size(), budget);
  for (const auto& binding : source.flow.original->cells->bindings) {
    budget.Step();
    if (const auto* id = std::get_if<EnvironmentId>(&binding.storage.environment))
      locals.push_back({{*id, binding.storage.slot.value}, binding.binding});
  }
  std::sort(locals.begin(), locals.end(), [&](const auto& a, const auto& b) { budget.Step(); return a.slot < b.slot; });
  Reserve(selection.reads, requested.size(), budget);
  for (const auto& read : requested) {
    const auto* cell = lookup(read.slot);
    budget.Step(std::bit_width(locals.size()) + 1);
    const auto it = std::ranges::lower_bound(locals, read.local, {}, &Local::slot);
    if (!cell || !cell->initialized || !cell->value || it == locals.end() || it->slot != read.local) return false;
    selection.reads.push_back({read.expression, {source.tree.owner, it->symbol}, *cell->value});
  }
  std::sort(selection.reads.begin(), selection.reads.end(), [&](const auto& a, const auto& b) {
    budget.Step(); return a.expression < b.expression;
  });
  for (std::size_t i = 1; i < selection.reads.size(); ++i) {
    budget.Step();
    const auto& a = selection.reads[i - 1];
    const auto& b = selection.reads[i];
    if (a.expression == b.expression && (a.storage != b.storage || a.value != b.value)) return false;
  }
  selection.reads.erase(std::unique(selection.reads.begin(), selection.reads.end(), [](const auto& a, const auto& b) {
    return a.expression == b.expression;
  }), selection.reads.end());
  return true;
}
}  // namespace

std::shared_ptr<const CloseFrameSelection> ProveCloseFrameSelection(const FilePhasedFunction& method,
    const FunctionTree& tree, const TreeFlow& flow, const ExternalFamilyCapture& parent,
    std::optional<abc::CodeOffset>& entry_access, TreeCheckBudget& budget) {
  if (!tree.conditional_binding_join || !flow.original || !flow.original->iterations) return {};
  std::vector<SourceRead> reads;
  CloseFrameSelection selection;
  if (!ReadSelection(method, tree, *flow.original, reads, selection.returns,
          parent, entry_access, budget) ||
      !ProveCreatorCells(parent, reads, selection, budget)) return {};
  const auto before = budget.ActiveBytes();
  auto proof = std::allocate_shared<CloseFrameSelection>(RecoveryAllocator<CloseFrameSelection>{budget},
      std::move(selection));
  proof->control_block_bytes = budget.ActiveBytes() - before - sizeof(*proof);
  return proof;
}
}  // namespace abcd::source

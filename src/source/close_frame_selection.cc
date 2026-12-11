// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "close_frame_selection.h"

#include <algorithm>
#include <bit>

#include "abcd/abc/profile_capabilities.h"
#include "close_frame_receivers.h"
#include "completion_ports.h"
#include "forwarded_exclusion.h"
#include "recovery_flow.h"
#include "nullish_syntax.h"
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
  const auto exit_count = std::ranges::count_if(iteration.view.closes.Rows(), [&](const auto& close) {
    budget.Step();
    return close.pending.kind == PendingCompletionKind::kReturn;
  });
  Reserve(returns, exit_count, budget);
  for (std::size_t i = 0; i < iteration.closes.size(); ++i) {
    budget.Step();
    const auto& close = iteration.view.closes[i];
    if (!close || close->closed_return || close->pending.kind != PendingCompletionKind::kReturn) continue;
    // The final source-flow projection checks this Return against the native
    // close chain after any source rewrites.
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
  auto& scratch = *std::pmr::new_delete_resource();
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
    using enum EnvironmentCaptureStage;
    const auto stage = (state & kTransition) ? kAfterTransition : kBeforeTransition;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      const auto dest = node.successors[e].target;
      const auto next_stage = route.Arc(e, routes[dest.value].blocked_commit).Follow(stage);
      if (!next_stage) continue;
      unsigned next = state;
      if (*next_stage == kAfterTransition) next |= kTransition;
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
  const auto frames = creator.AsModuleEntry().EntryFramesAt(parent.source.creation);
  if (frames.coverage != EntryFrameCoverage::kModuleChain) return {};
  return frames.value;
}

std::optional<abc::CodeOffset> FindModuleEntryAccess(const ExceptionFlow& flow,
    std::span<const EnvironmentCaptureTransitionSite> sites,
    EntryFrameCount frames, TreeCheckBudget& budget) {
  if (frames.coverage != EntryFrameCoverage::kModuleChain) return {};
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
        std::uint64_t{chain->outer.value} + depth - chain->locals >= frames.value) {
      // Every retained witness extends earlier witnesses. Prefer the first
      // invalid access along a retained path, even across a loop backedge.
      entry_access = insn.origin.value_or(insn.pc);
      closest = site.after_transition.hops;
    }
  }
  return entry_access;
}

std::optional<CloseFrameIntrinsic> ReadGlobalFrameIntrinsic(
    abc::ProfileId profile, EntryFrameCount frames, CapturedSlot selected) {
  // Pinned release runtime: LexicalEnv::GetProperties indexes BaseEnv after
  // its three reserved slots. At the proven GlobalEnv boundary, index three
  // in GLOBAL_ENV_FIELDS is SHARED_FUNCTION_FUNCTION_INDEX (after the self
  // field and the two SharedObject fields). Other slots remain unsupported.
  constexpr LexicalSlot kSharedFunctionSlot{0};
  if (abc::HasPinnedRuntimeSemantics(profile) && frames.coverage == EntryFrameCoverage::kModuleChain &&
      selected.depth.value == frames.value && selected.slot == kSharedFunctionSlot)
    return CloseFrameIntrinsic::kSharedFunction;
  return {};
}

bool ReadSelection(const FilePhasedFunction& method, const FunctionTree& tree,
                   const OriginalFlow& original, std::vector<SourceRead>& reads,
                   CloseFrameSelection& selection, EntryFrameCount frames,
                   std::optional<abc::CodeOffset>& entry_access, TreeCheckBudget& budget) {
  const auto& graph = method.Phases().Graph();
  const auto& flow = method.Phases().TreeInput(method.Body()).input.flow;
  const auto& canonical = original.canonical_values;
  const bool can_prove_source = original.cells && original.iterations &&
      canonical.size() == graph.values.size();
  if (!can_prove_source && frames.coverage != EntryFrameCoverage::kModuleChain) return false;
  auto& scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<std::optional<OpId>> loads(can_prove_source ? graph.values.size() : 0, {}, &scratch);
  std::pmr::vector<std::optional<OpId>> phases(can_prove_source ? flow.nodes.size() : 0, {}, &scratch);
  for (std::uint32_t i = 0; can_prove_source && i < graph.ops.size(); ++i) {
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
    if (!can_prove_source || !phases[n]) continue;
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
  auto traced = AnalyzeEnvironmentCaptureTransitions(
      flow, transitions, blocked, observations, budget.Remaining(), inactive,
      &method.Phases().TreeInput(method.Body()).input.ssa);
  const auto* trace = std::get_if<EnvironmentCaptureTransitions>(&traced);
  if (!trace) return false;
  budget.Admit(trace->sites.capacity(), sizeof(EnvironmentCaptureTransitionSite));
  budget.Admit(trace->neutral.capacity(), sizeof(EnvironmentFrameEdge));
  budget.Admit(trace->after_inactive.capacity(), sizeof(EnvironmentFrameEdge));
  budget.Step(trace->work);
  // Raw frame reachability also identifies a module entry access when host
  // lowering has no native iteration or source-cell correspondence.
  entry_access = FindModuleEntryAccess(flow, trace->sites, frames, budget);
  if (!can_prove_source || !trace->exact) return false;
  // A neutral crossing keeps the first state, so its arc carries no
  // transition. Reuse the list's storage for the actual receiver roots
  // once the marker walk has established which sources can enter.
  for (const auto& edge : trace->neutral) {
    budget.Step();
    if (edge.source.value >= routes.size()) return false;
    auto& listed = routes[edge.source.value].transition_edges;
    const auto bit = static_cast<std::uint8_t>(1U << edge.ordinal);
    if (!(listed & bit)) return false;
    listed &= static_cast<std::uint8_t>(~bit);
  }
  for (const auto& edge : trace->after_inactive) {
    budget.Step();
    routes[edge.source.value].after_inactive_edges |=
        static_cast<std::uint8_t>(1U << edge.ordinal);
  }
  if (!TraceMarkers(flow, routes, *original.iterations, tree, selection.returns, budget)) return false;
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
    const CapturedSlot selected{{static_cast<std::uint32_t>(shifted)}, addr.slot};
    routes[n].selected_read = true;
    if (auto intrinsic = ReadGlobalFrameIntrinsic(method.Phases().Identity().profile, frames, selected)) {
      if (selection.reads.empty()) Reserve(selection.reads, trace->sites.size(), budget);
      selection.reads.push_back({ref->expression, *intrinsic});
    } else reads.push_back({ref->expression, selected});
  }
  if (reads.empty() && selection.reads.empty()) return false;
  if (cuts.empty()) return true;
  // Receiver cuts assume the alternate value is nullish. An intrinsic can
  // reach a successful property access, so this proof cannot cut its path.
  if (!selection.reads.empty() && std::ranges::any_of(cuts, [&](const auto& cut) {
        budget.Step();
        return (routes[cut.before.value].reached & ((1U << kTransition) | kAfter)) != 0;
      })) return false;
  transitions.erase(std::remove_if(transitions.begin(), transitions.end(), [&](const auto& edge) {
    budget.Step();
    const auto& source = routes[edge.source.value];
    const auto target = flow.nodes[edge.source.value].successors[edge.ordinal].target;
    constexpr unsigned before = kBefore | (1U << kMarker);
    using enum EnvironmentCaptureStage;
    if (!(source.reached & before) ||
        source.Arc(edge.ordinal, routes[target.value].blocked_commit).Follow(kBeforeTransition) != kAfterTransition)
      return true;
    routes[target.value].transition_target = true;
    return false;
  }), transitions.end());
  return VerifyCloseReceivers(flow, graph, routes, transitions, cuts, budget);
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

bool ProveCreatorCells(ClassCreator creator, const ClassCaptureParent& parent, std::span<const SourceRead> reads,
                       CloseFrameSelection& selection, TreeCheckBudget& budget) {
  if (reads.empty()) return true;
  if (!creator.Phase()) return false;
  const auto creation = parent.creation;
  const auto point = creator.Point(creation);
  const auto& source = parent.tree;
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
  if (selection.reads.empty()) Reserve(selection.reads, requested.size(), budget);
  for (const auto& read : requested) {
    const auto* cell = lookup(read.slot);
    budget.Step(std::bit_width(locals.size()) + 1);
    const auto it = std::ranges::lower_bound(locals, read.local, {}, &Local::slot);
    if (!cell || !cell->initialized || !cell->value || it == locals.end() || it->slot != read.local) return false;
    selection.reads.push_back({read.expression, CloseCreatorValue{{source.tree.owner, it->symbol}, *cell->value}});
  }
  return true;
}

bool IndexCloseFrameReads(CloseFrameSelection& selection, TreeCheckBudget& budget) {
  std::sort(selection.reads.begin(), selection.reads.end(), [&](const auto& a, const auto& b) {
    budget.Step(); return a.expression < b.expression;
  });
  for (std::size_t i = 1; i < selection.reads.size(); ++i) {
    budget.Step();
    const auto& a = selection.reads[i - 1];
    const auto& b = selection.reads[i];
    if (a.expression == b.expression && a.value != b.value) return false;
  }
  selection.reads.erase(std::unique(selection.reads.begin(), selection.reads.end(), [](const auto& a, const auto& b) {
    return a.expression == b.expression;
  }), selection.reads.end());
  return true;
}
bool ResolveFrameReads(const FilePhasedFunction& method, const FunctionTree& tree, const OriginalFlow& original,
    const CellPlan* cells, const FrameReadArrivals& selection, EntryFrameCount frames,
    const CaptureCells* capture, LiveFrameSelection& result,
    std::optional<abc::CodeOffset>& entry_access, TreeCheckBudget& budget) {
  const auto& graph = method.Phases().Graph();
  const auto& raw = method.Phases().TreeInput(method.Body()).input.flow;
  if (!cells || cells->revision != graph.revision || cells->cfg_revision != graph.cfg_revision ||
      !original.cells || graph.revision != original.value_revision ||
      graph.cfg_revision != original.cfg_revision || !original.environments ||
      original.environments->revision != graph.revision || original.environments->cfg_revision != graph.cfg_revision ||
      cells->cells.size() != original.cells->bindings.size()) return false;
  const auto at = [&](ExceptionNodeId phase, ExceptionPhase kind) -> std::optional<OpId> {
    budget.Step();
    if (phase.value >= raw.nodes.size()) return {};
    const auto& node = raw.nodes[phase.value];
    if (node.phase != kind || node.instruction.value >= graph.input.sites.size()) return {};
    const auto op = graph.input.sites[node.instruction.value];
    if (!op || op->value >= graph.ops.size() || graph.ops[op->value].life != ValueLife::kLive) return {};
    const auto block = graph.ops[op->value].block;
    if (block.value >= graph.phases.size()) return {};
    const auto& before = graph.phases[block.value];
    if (before.phase != ExceptionPhase::kBefore || before.input.value >= raw.nodes.size() ||
        raw.nodes[before.input.value].instruction != node.instruction) return {};
    return op;
  };
  const auto cell = [&](const FrameReadBinding& storage) -> std::optional<CellId> {
    budget.Step(1 + std::bit_width(cells->cells.size()));
    if (const auto* depth = std::get_if<CapturedDepth>(&storage.storage.environment))
      return storage.allocation ? std::nullopt : FindCell(*cells, IncomingCell{*depth, storage.storage.slot});
    if (!storage.allocation) return {};
    const auto op = at(*storage.allocation, ExceptionPhase::kCommit);
    if (!op || !std::holds_alternative<ValueEnvironmentPush>(graph.ops[op->value].operation)) return {};
    const auto id = FindCell(*cells, AllocatedCell{*op, storage.storage.slot});
    if (!id) return {};
    const auto& bound = original.cells->bindings[id->value];
    if (!bound.activation || bound.activation->operation != *op || !bound.declaration) return {};
    return id;
  };
  Reserve(result.reads, selection.reads.size(), budget);
  std::pmr::vector<std::uint8_t> initialized_captures(std::pmr::new_delete_resource());
  const auto initialized_for_invocation = [&](CellId cell, const FrameReadBinding& binding) {
    if (!std::holds_alternative<CapturedDepth>(binding.storage.environment) || !capture ||
        capture->identity != tree.identity || capture->child != tree.method ||
        capture->child_revision != graph.revision || capture->child_cfg != graph.cfg_revision)
      return false;
    if (initialized_captures.empty()) {
      initialized_captures.resize(original.cells->bindings.size());
      const auto uses = method.Captures();
      if (uses.size() > capture->input.bindings.size()) return false;
      for (std::size_t i = 0; i < uses.size(); ++i) {
        budget.Step();
        const auto& granted = capture->input.bindings[i];
        const auto& use = uses[i];
        // The sealed capture plan ran the creator's initialization and write
        // proof. Local captures without deferral are ready for every
        // invocation, including unexposed creator prefixes.
        if (granted.domain != use.domain || granted.deferred || !std::holds_alternative<LocalCell>(granted.cell))
          continue;
        budget.Step(1 + std::bit_width(cells->cells.size()));
        if (const auto id = FindCell(*cells, IncomingCell{use.cell.depth, use.cell.slot}))
          initialized_captures[id->value] = true;
      }
    }
    return initialized_captures[cell.value] != 0;
  };
  for (const auto& choice : selection.reads) {
    budget.Step();
    const auto op = at(choice.observation, ExceptionPhase::kBefore);
    if (!op || op->value >= original.cells->references.size()) return false;
    const auto& use = original.cells->references[op->value];
    const auto ordinary = cell(choice.ordinary);
    if (!use || !ordinary || use->cell != *ordinary || use->kind != CellAccessKind::kLoad ||
        use->expression.value >= tree.expressions.size()) return false;
    const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[use->expression.value].expression);
    if (!symbol || symbol->symbol != original.cells->bindings[ordinary->value].binding) return false;
    const auto* depth = std::get_if<CapturedDepth>(&choice.alternate.storage.environment);
    if (depth && !choice.alternate.allocation && frames.coverage == EntryFrameCoverage::kModuleChain &&
        depth->value == frames.value) {
      const auto& insn = raw.instructions[raw.nodes[choice.observation.value].instruction.value];
      if (!entry_access) entry_access = insn.origin.value_or(insn.pc);
      const auto intrinsic = ReadGlobalFrameIntrinsic(method.Phases().Identity().profile, frames,
          {*depth, choice.alternate.storage.slot});
      if (!intrinsic) return false;
      result.reads.push_back({*op, use->expression, *intrinsic});
    } else {
      const auto alternate = cell(choice.alternate);
      if (!alternate) return false;
      result.reads.push_back({*op, use->expression, LiveFrameCell{*alternate,
          original.cells->bindings[alternate->value].binding, initialized_for_invocation(*alternate, choice.alternate)}});
    }
  }
  std::sort(result.reads.begin(), result.reads.end(), [&](const auto& a, const auto& b) {
    budget.Step(); return a.expression < b.expression;
  });
  for (std::size_t i=1;i<result.reads.size();++i) {
    budget.Step();
    if (result.reads[i-1].expression == result.reads[i].expression) return false;
  }
  Reserve(result.exits, selection.alternatives.size(), budget);
  for (const auto& edge : selection.alternatives) {
    budget.Step();
    const auto op = at(edge.source, ExceptionPhase::kBefore);
    if (!op) return false;
    const auto& exits = original.exceptional_exits;
    budget.Step(1 + std::bit_width(exits.size()));
    const auto exit = std::ranges::lower_bound(exits, *op, {}, &ValueExceptionalExit::op);
    if (exit == exits.end() || exit->op != *op) return false;
    const auto& source = raw.nodes[edge.source.value];
    if (edge.ordinal >= source.successor_count || source.successors[edge.ordinal].kind != ExceptionArcKind::kException)
      return false;
    const auto index = static_cast<std::uint32_t>(exit - exits.begin());
    const auto& handler = exit->handler;
    if (!handler || handler->entry.value >= graph.phases.size() ||
        graph.phases[handler->entry.value].input != source.successors[edge.ordinal].target) return false;
    result.exits.push_back(index);
  }
  std::sort(result.exits.begin(), result.exits.end(), [&](auto a, auto b) {
    budget.Step(); return a < b;
  });
  return !result.exits.empty() && !result.reads.empty();
}

std::optional<FlowOriginalException> FrameThrowPort(const FlowOriginalFailure& route, std::uint32_t exit) {
  if (const auto* direct = std::get_if<FlowOriginalException>(&route)) return *direct;
  if (const auto* forwarded = std::get_if<FlowForwardedException>(&route);
      forwarded && forwarded->exit.value == exit) return FlowOriginalException{forwarded->before, forwarded->thrown};
  if (const auto* iteration = std::get_if<FlowIterationException>(&route);
      iteration && iteration->original_exit == exit && iteration->before)
    return FlowOriginalException{*iteration->before, iteration->thrown};
  return {};
}

enum class CloseFrameReplay { kOriginal, kRefined };
// A preserved exception can use its ingress. A new close failure must use
// its own verified native event, after the source action has entered close.
std::optional<CloseFrameReplay> ReplayPrivateCloseArrivals(const RecoveryFlow& flow, const FunctionTree& tree,
    std::span<const std::uint32_t> original, std::vector<std::uint32_t>& selected,
    std::span<std::optional<FlowPoint>> throws, FrameMarkerPlacement& placement, TreeCheckBudget& budget) {
  const auto& raw = *flow.original;
  const auto private_rethrow = [&](std::uint32_t id) {
    const auto& route = flow.original_exceptions[id];
    const auto* step = route ? std::get_if<FlowIterationException>(&*route) : nullptr;
    return step && step->original_exit == id && step->kind == FlowIterationFailureKind::kPrivate && !step->before;
  };
  const auto pending = std::ranges::count_if(original, [&](auto id) {
    budget.Step();
    return id < flow.original_exceptions.size() && private_rethrow(id);
  });
  if (!pending) return CloseFrameReplay::kOriginal;
  if (!raw.iterations || !raw.iterations->view.completion_ports) return {};
  struct Origin { CompletionEdge edge; std::uint32_t exit; };
  std::vector<Origin> edges;
  Reserve(edges, raw.exceptional_exits.size(), budget);
  for (std::uint32_t id = 0; id < raw.exceptional_exits.size(); ++id) {
    budget.Step();
    const auto& exit = raw.exceptional_exits[id];
    if (!exit.handler) continue;
    const auto block = raw.operations[exit.op.value].block;
    const auto& from = raw.blocks[block.value];
    std::optional<CompletionEdge> exceptional;
    for (std::uint32_t i = 0; i < from.edge_count; ++i) {
      budget.Step();
      const auto& arc = raw.edges[from.first_edge.value + i];
      if (arc.kind != FlowEdgeKind::kException || arc.target != exit.handler->entry) continue;
      if (exceptional) return {};
      exceptional = CompletionEdge{raw.phases[block.value].input, arc.successor};
    }
    if (exceptional) edges.push_back({*exceptional, id});
  }
  std::ranges::sort(edges, [&](const auto& a, const auto& b) { budget.Step(); return a.edge < b.edge; });
  for (std::size_t i = 1; i < edges.size(); ++i) {
    budget.Step();
    if (edges[i-1].edge == edges[i].edge) return {};
  }
  const auto exit_at = [&](CompletionEdge edge) -> std::optional<std::uint32_t> {
    budget.Step(1 + std::bit_width(edges.size()));
    const auto found = std::ranges::lower_bound(edges, edge, {}, &Origin::edge);
    return found != edges.end() && found->edge == edge ? std::optional{found->exit} : std::nullopt;
  };
  struct Outcome { CompletionEdge entry; IteratorProtocolId protocol; std::optional<std::uint32_t> rethrow; };
  std::vector<Outcome> outcomes;
  const auto& ports = raw.iterations->events.ports;
  Reserve(outcomes, ports.size(), budget);
  for (const auto& port : ports) {
    budget.Step();
    std::optional<std::uint32_t> lift;
    if (const auto* exit = std::get_if<CompletionEdge>(&port.outcome.exit)) {
      const auto id = exit_at(*exit);
      if (id && private_rethrow(*id)) {
        budget.Step(1 + std::bit_width(original.size()));
        if (std::ranges::binary_search(original, *id) && port.pending.kind == PendingCompletionKind::kThrow) {
          const auto& route = std::get<FlowIterationException>(*flow.original_exceptions[*id]);
          if (route.protocol != port.protocol || port.outcome.pending != port.pending) return {};
          lift = id;
        }
      }
    }
    outcomes.push_back({port.entry, port.protocol, lift});
  }
  std::ranges::sort(outcomes, [&](const auto& a, const auto& b) { budget.Step(); return a.entry < b.entry; });
  std::vector<std::uint8_t> covered;
  budget.Array(covered, flow.original_exceptions.size());
  Reserve(selected, original.size() + outcomes.size(), budget);
  for (const auto id : original) {
    budget.Step();
    if (id >= covered.size()) return {};
    if (!private_rethrow(id)) selected.push_back(id);
  }
  for (std::size_t begin = 0; begin < outcomes.size();) {
    const auto& head = outcomes[begin];
    auto end = begin;
    std::size_t marked = 0;
    while (end < outcomes.size() && outcomes[end].entry == head.entry) {
      budget.Step();
      const auto& outcome = outcomes[end++];
      if (!outcome.rethrow) continue;
      if (outcome.protocol != head.protocol) return {};
      covered[*outcome.rethrow] = 1;
      ++marked;
    }
    if (marked) {
      const auto ingress = exit_at(head.entry);
      if (marked != end-begin || !ingress || private_rethrow(*ingress)) return {};
      selected.push_back(*ingress);
    }
    begin = end;
  }
  std::ranges::sort(selected, [&](auto a, auto b) { budget.Step(); return a < b; });
  selected.erase(std::unique(selected.begin(), selected.end()), selected.end());
  // Explicit break/return closes can introduce a new Throw. The exception
  // can then reach the selected frame through the already-closed branch of
  // an enclosing activation. Follow the certificate's ordered transitions,
  // keeping success/missing outcomes independent of getter/call/check failures.
  const auto& certificate = *raw.iterations->view.completion_ports;
  enum : std::uint8_t { kOrdinary=1, kAlternate=2, kWitnessed=4, kModes=kOrdinary | kAlternate };
  std::vector<std::uint8_t> frames;
  budget.Array(frames, certificate.qualified.size());
  const auto selected_exit = [&](const CompletionQualifiedTransition& route) -> std::optional<std::uint32_t> {
    const auto* edge = std::get_if<CompletionEdge>(&route.origin);
    if (const auto exit = route.CloseExit()) edge = std::get_if<CompletionEdge>(&certificate.exits[*exit].original.exit);
    if (edge) {
      const auto id = exit_at(*edge);
      budget.Step(1 + std::bit_width(original.size()));
      if (id && std::ranges::binary_search(original,*id)) return id;
    }
    return {};
  };
  const auto transition_frame = [&](const CompletionQualifiedTransition& route,
                                    std::optional<std::uint32_t> selected_id) -> std::uint8_t {
    if (selected_id) return kAlternate;
    return route.next ? frames[*route.next] & kModes : std::uint8_t{kOrdinary};
  };
  bool witnessed_suffix = false;
  const auto witness = [&](const CompletionQualifiedTransition& route, std::optional<std::uint32_t> selected_id) {
    if (selected_id) covered[*selected_id] = true;
    else if (route.next) {
      frames[*route.next] |= kWitnessed;
      witnessed_suffix = true;
    }
  };
  for (auto it=certificate.order.rbegin(); it!=certificate.order.rend(); ++it) {
    budget.Step();
    const auto& state=certificate.qualified[*it];
    for (std::uint32_t i=state.first;i<state.first+state.count;++i) {
      budget.Step();
      const auto& route = certificate.transitions[i];
      const auto mode=transition_frame(route, selected_exit(route));
      if (!mode) return {};
      frames[*it]|=mode;
    }
  }
  struct Transfer { std::uint32_t entry, close; StmtId statement; };
  std::vector<Transfer> transfers;
  Reserve(transfers, tree.statements.size(), budget);
  if (!std::ranges::is_sorted(flow.iteration_closes, {}, &FlowIterationClose::entry)) return {};
  for (std::uint32_t i=0;i<tree.statements.size();++i) {
    budget.Step();
    if (!flow.statement_semantics[i] || !flow.statement_semantics[i]->abrupt) continue;
    const auto& stmt=tree.statements[i];
    const auto* origin=std::get_if<EdgeOrigin>(&tree.origins[stmt.origin.value]);
    if (!origin || origin->edge.value>=raw.edges.size()) continue;
    const auto& edge=raw.edges[origin->edge.value];
    const CompletionEdge key{raw.phases[edge.source.value].input,edge.successor};
    budget.Step(1 + std::bit_width(certificate.entries.size()));
    const auto entry=std::ranges::lower_bound(certificate.entries,key,{},[](const auto& e){return e.original.edge;});
    if (entry==certificate.entries.end() || entry->original.edge!=key || entry->original.pending.kind==PendingCompletionKind::kThrow)
      continue;
    const auto action=*flow.statement_semantics[i]->abrupt;
    std::optional<std::uint32_t> binding;
    for (auto e=flow.events[action.value].outgoing;e;e=flow.edges[*e].outgoing) {
      budget.Step(1 + std::bit_width(flow.iteration_closes.size()));
      const auto& next=flow.edges[*e];
      const auto close=std::ranges::lower_bound(flow.iteration_closes,next.to,{},&FlowIterationClose::entry);
      if (!next.active || close==flow.iteration_closes.end() || close->entry!=next.to ||
          close->pending!=entry->original.pending.kind ||
          close->loop!=raw.iterations->statements[entry->protocol.value]) continue;
      if (binding) return {};
      binding=static_cast<std::uint32_t>(close-flow.iteration_closes.begin());
    }
    if (binding) transfers.push_back({static_cast<std::uint32_t>(entry-certificate.entries.begin()),*binding,{i}});
  }
  std::ranges::sort(transfers,[&](const auto& a,const auto& b){budget.Step();return a.entry<b.entry;});
  struct CloseEvidence { std::uint8_t read=0, call=0, check=0; std::uint32_t actions=0; };
  std::vector<CloseEvidence> close_modes;
  budget.Array(close_modes,flow.iteration_closes.size());
  for (std::uint32_t id=0;id<certificate.entries.size();++id) {
    budget.Step();
    const auto& entry=certificate.entries[id];
    if (entry.original.pending.kind==PendingCompletionKind::kThrow || !certificate.roots[id]) continue;
    const auto root=*certificate.roots[id];
    if (!frames[root]) continue;
    budget.Step(1 + std::bit_width(transfers.size()));
    const auto placed=std::ranges::lower_bound(transfers,id,{},&Transfer::entry);
    if (placed==transfers.end() || placed->entry!=id) {
      if (frames[root]&kAlternate) return {};
      continue;
    }
    const auto end=std::ranges::upper_bound(placed,transfers.end(),id,{},&Transfer::entry);
    const auto& state=certificate.qualified[root];
    for (auto action=placed; action!=end; ++action) {
      budget.Step();
      if (frames[root] & kAlternate) {
        const auto& syntax = tree.statements[action->statement.value].statement;
        if (std::holds_alternative<ReturnStmt>(syntax)) placement.transfer_return.push_back(action->statement);
        else if (std::holds_alternative<BreakStmt>(syntax) || std::holds_alternative<ContinueStmt>(syntax))
          placement.transfer_before.push_back(action->statement);
        else return {};
      }
      auto& evidence=close_modes[action->close];
      ++evidence.actions;
      for (std::uint32_t n=state.first;n<state.first+state.count;++n) {
        budget.Step();
        const auto& route=certificate.transitions[n];
        const auto selected_id=selected_exit(route);
        const auto mode=transition_frame(route, selected_id);
        const auto exit=route.CloseExit();
        if (!exit) { if (mode&kAlternate) return {}; continue; }
        const auto kind=certificate.exits[*exit].original.outcome.kind;
        switch (kind) {
          case CloseOutcomeKind::kGetterThrow: evidence.read|=mode; break;
          case CloseOutcomeKind::kCallThrow: evidence.call|=mode; break;
          case CloseOutcomeKind::kPrimitiveResult: evidence.check|=mode; break;
          default: if (mode&kAlternate) return {}; break;
        }
        if (mode == kAlternate) witness(route, selected_id);
      }
    }
  }
  for (std::size_t i=0;i<close_modes.size();++i) {
    budget.Step();
    const auto& mode=close_modes[i];
    if (!((mode.read|mode.call|mode.check)&kAlternate)) continue;
    const auto& close=flow.iteration_closes[i];
    // Any other ingress could pair the same native event with another
    // original frame. Count only the active incoming source actions.
    std::uint32_t incoming=0;
    for (auto e=flow.events[close.entry.value].incoming;e;e=flow.edges[*e].incoming) {
      budget.Step();
      incoming+=flow.edges[*e].active;
    }
    if (incoming!=mode.actions) return {};
    const auto mark = [&](std::uint8_t frame, FlowPoint before, FlowPoint failure) {
      if (!(frame&kAlternate)) return true;
      if (frame!=kAlternate || (throws[before.value] && throws[before.value]!=failure)) return false;
      throws[before.value]=failure;
      return true;
    };
    // The object test reaches its primitive-result port by a normal decision.
    // The failure port, like a getter/call failure port, forwards the Throw.
    if (!mark(mode.read,close.getter_error,close.thrown) || !mark(mode.call,close.call_error,close.thrown) ||
        !mark(mode.check,close.primitive,close.thrown)) return {};
  }
  // The reverse pass already proved uniform frame outcomes for each
  // witnessed suffix. Follow the same retained transitions to check that
  // every selected private exit obtained an actual native failure event.
  if (witnessed_suffix) {
    for (const auto id : certificate.order) {
      budget.Step();
      if (!(frames[id] & kWitnessed)) continue;
      const auto& state = certificate.qualified[id];
      for (std::uint32_t i = state.first; i < state.first + state.count; ++i) {
        budget.Step();
        const auto& route = certificate.transitions[i];
        witness(route, selected_exit(route));
      }
    }
  }
  for (const auto id : original) {
    budget.Step();
    if (!private_rethrow(id) || covered[id]) continue;
    // Imported raw flow may still list the nominal exceptional arc of a
    // comparison. The verified close certificate has covered every entry
    // and leaving outcome and checked this Before in each owning region.
    const auto& op = raw.operations[raw.exceptional_exits[id].op.value];
    const auto point = raw.phases[op.block.value].input;
    budget.Step(1 + std::bit_width(certificate.members.size()));
    const auto first = std::ranges::lower_bound(certificate.members, point, {}, &CompletionPortMember::node);
    if (first == certificate.members.end() || first->node != point) return {};
    for (auto member = first; member != certificate.members.end() && member->node == point; ++member) {
      budget.Step();
      if (member->role != CloseMemberRole::kComparison) return {};
    }
  }
  // An original exit can be the native failure already placed above. Its
  // Before names the read, call, or result check, while the selected throw
  // itself leaves from that operation's checked failure port.
  std::erase_if(selected, [&](std::uint32_t id) {
    budget.Step();
    if (!covered[id] || !flow.original_exceptions[id]) return false;
    const auto* event = std::get_if<FlowIterationException>(&*flow.original_exceptions[id]);
    return event && (event->kind == FlowIterationFailureKind::kCloseRead ||
        event->kind == FlowIterationFailureKind::kCloseCall ||
        event->kind == FlowIterationFailureKind::kCloseCheck);
  });
  budget.Release(edges.capacity() * sizeof(Origin) + outcomes.capacity() * sizeof(Outcome) + covered.capacity() +
      frames.capacity() + transfers.capacity()*sizeof(Transfer) + close_modes.capacity()*sizeof(CloseEvidence));
  return CloseFrameReplay::kRefined;
}

bool Throws(FlowCompletion completion) {
  return completion == FlowCompletion::kThrow || completion == FlowCompletion::kResumeThrow;
}
}  // namespace

std::optional<FrameMarkerPlacement> PlaceFrameMarkers(const FunctionTree& tree, const RecoveryFlow& flow,
    const LiveFrameSelection& selection, const NullishSyntax& nullish, TreeCheckBudget& budget) {
  if (!flow.original || flow.original->method != tree.method || tree.identity != flow.identity ||
      tree.value_revision != flow.value_revision || tree.cfg_revision != flow.cfg_revision ||
      flow.original_exceptions.size() != flow.original->exceptional_exits.size() || !flow.linked_edges)
    return {};
  auto& scratch = *std::pmr::new_delete_resource();
  struct Event { bool enter=false, leave=false, read=false; std::uint8_t visited=0; };
  std::pmr::vector<Event> events(flow.events.size(), {}, &scratch);
  std::pmr::vector<std::optional<FlowPoint>> throws(flow.events.size(), {}, &scratch);
  struct Region { bool original=false, printed=false; };
  std::pmr::vector<Region> regions(tree.statements.size(), {}, &scratch);
  std::vector<std::uint32_t> lifted;
  FrameMarkerPlacement result;
  const auto replay = ReplayPrivateCloseArrivals(flow, tree, selection.exits, lifted, throws, result, budget);
  if (!replay) return {};
  const bool refined = *replay == CloseFrameReplay::kRefined;
  const auto selected_exits = refined ? std::span<const std::uint32_t>(lifted) : std::span<const std::uint32_t>(selection.exits);
  for (const auto index : selected_exits) {
    budget.Step();
    if (index >= flow.original_exceptions.size() || !flow.original_exceptions[index]) return {};
    const auto op = flow.original->exceptional_exits[index].op;
    const auto& route = *flow.original_exceptions[index];
    if (IsUnconditionalExceptionExclusion(route)) continue;
    if (const auto* number = std::get_if<FlowExcludedNumberFailure>(&route)) {
      // A checked Number identity has no conversion throw to mark. If its
      // operand still executes, preserve the finalized value proof at the
      // same evaluation occurrence. That operand's own throws are separate.
      const auto input = FindFlowOriginalNumberIdentity(flow, op);
      if (!input || input->expression != number->value || input->input != number->input ||
          number->target.value >= events.size() ||
          (input->input && (input->input->value >= events.size() ||
              input->expression.value >= flow.normal_kinds.size() ||
              !flow.normal_kinds[input->expression.value].IsNumber()))) return {};
      continue;
    }
    auto port = FrameThrowPort(route, index);
    const auto action = op.value < flow.original_actions.size() ? flow.original_actions[op.value] : std::nullopt;
    FlowPoint before;
    if (const auto* guard = std::get_if<FlowExcludedGuardFailure>(&route)) {
      const auto read = FindFlowOriginalGuard(flow, op);
      if (!read || read->expression != guard->value || read->entry != guard->input ||
          read->entry.value >= events.size()) return {};
      // A guard outside the selected reads still uses its checked GetValue.
      // Neither arm can borrow an initialization proof from the other cell.
      budget.Step(1 + std::bit_width(selection.reads.size()));
      if (std::ranges::binary_search(selection.reads, read->expression, {}, &LiveFrameRead::expression)) return {};
      const auto& source = flow.events[read->entry.value];
      if (source.kind != FlowEventKind::kRead || source.expression != read->expression) return {};
      bool active_throw = false;
      for (auto e=source.outgoing;e;e=flow.edges[*e].outgoing) {
        budget.Step();
        const auto& edge=flow.edges[*e];
        if (!edge.active || !Throws(edge.completion)) continue;
        if (edge.to != guard->target || active_throw) return {};
        active_throw = true;
      }
      if (source.read_completion == FlowReadCompletion::kInitialized && !active_throw) continue;
      if (!active_throw) return {};
      before = read->entry;
      port = FlowOriginalException{before, guard->target};
    } else if (action) {
      before = action->before;
      if (!port || port->before != before || port->thrown != action->exceptions.thrown) return {};
    } else {
      // The region/forwarding verifier has already tied this original exit to
      // a physical action shared by multiple VM operations. Consume the checked
      // evaluation occurrence together with the edge's own Before and target.
      if (!port || index >= flow.original_exception_evaluations.size() ||
          flow.original_exception_evaluations[index] != port->before) return {};
      before = port->before;
    }
    if (before.value >= events.size()) return {};
    const auto& source = flow.events[before.value];
    if (!source.owner || source.owner->value >= regions.size()) return {};
    regions[source.owner->value].original = true;
    auto printed = *source.owner;
    if (auto omission = nullish.Omission(printed)) {
      const auto* root = std::get_if<StmtId>(&*omission);
      if (!root || root->value >= regions.size()) return {};
      printed = *root;
    }
    regions[printed.value].printed = true;
    const auto claim = [&](FlowPoint point) {
      if (point.value >= throws.size() || flow.events[point.value].owner != source.owner ||
          (throws[point.value] && throws[point.value] != port->thrown)) return false;
      throws[point.value] = port->thrown;
      return true;
    };
    if (!claim(before)) return {};
    if (source.property) {
      if (source.property->reference.value >= flow.properties.size()) return {};
      const auto& property = flow.properties[source.property->reference.value];
      if (property.owner != source.owner || property.exceptions.thrown != port->thrown ||
          (action ? property.exceptions != action->exceptions : bool(property.exceptions.finalizer)) ||
          property.site != source.expression)
        return {};
      // A property access has separately placed receiver, key and Get/Set
      // phases. Operand evaluation keeps its own operation and exception port.
      for (auto point : {property.acquisition, property.receiver, property.key_conversion, property.access})
        if (!claim(point)) return {};
    }
  }
  // A direct raw action and an absorbed operation can share a source port.
  // Compare every published original arrival at a claimed port with its frame.
  auto selected = selected_exits.begin();
  for (std::uint32_t index = 0; index < flow.original_exceptions.size(); ++index) {
    budget.Step();
    if (selected != selected_exits.end() && *selected == index) { ++selected; continue; }
    const auto& route = flow.original_exceptions[index];
    if (!route) continue;
    auto port = FrameThrowPort(*route, index);
    if (const auto* guard = std::get_if<FlowExcludedGuardFailure>(&*route))
      port = FlowOriginalException{guard->input, guard->target};
    if (port && port->before.value < throws.size() && throws[port->before.value] == port->thrown) return {};
  }
  if (selected != selected_exits.end()) return {};
  for (auto* sites : {&result.transfer_before, &result.transfer_return}) {
    std::ranges::sort(*sites, [&](auto a, auto b) { budget.Step(); return a < b; });
    sites->erase(std::unique(sites->begin(), sites->end()), sites->end());
    budget.Admit(sites->capacity(), sizeof(StmtId));
  }
  for (const auto id : result.transfer_before) {
    budget.Step();
    if (id.value >= flow.statements.size() || flow.statements[id.value].value >= events.size()) return {};
    events[flow.statements[id.value].value].enter = true;
  }
  for (const auto id : result.transfer_return) {
    budget.Step();
    if (flow.statement_semantics[id.value]->abrupt->value >= events.size()) return {};
    events[flow.statement_semantics[id.value]->abrupt->value].enter = true;
  }
  if (refined) {
    // A nested lexical marker under a marked statement needs no second
    // normal-exit reset. Compute ancestry once, and validate the resulting
    // longer lifetime through the same flow below.
    enum class Mark : std::uint8_t { kUnknown, kPending, kOrdinary, kEnclosed };
    std::pmr::vector<Mark> ancestry(regions.size(), Mark::kUnknown, &scratch);
    std::pmr::vector<StmtId> path(&scratch);
    for (std::uint32_t i=0; i<regions.size(); ++i) {
      std::optional<StmtId> current = StmtId{i};
      while (current && ancestry[current->value]==Mark::kUnknown) {
        budget.Step();
        const auto at = *current;
        ancestry[at.value] = Mark::kPending;
        path.push_back(at);
        if (at.value >= flow.statement_semantics.size() || !flow.statement_semantics[at.value]) { current.reset(); break; }
        current = flow.statement_semantics[at.value]->parent;
        if (current && current->value >= regions.size()) return {};
      }
      if (current && ancestry[current->value]==Mark::kPending) return {};
      bool marked = current && ancestry[current->value]==Mark::kEnclosed;
      while (!path.empty()) {
        budget.Step();
        const auto at=path.back(); path.pop_back();
        auto& printed=regions[at.value].printed;
        marked = marked || printed;
        ancestry[at.value]=marked ? Mark::kEnclosed : Mark::kOrdinary;
        if (current && ancestry[current->value]==Mark::kEnclosed) printed=false;
        current=at;
      }
    }
    auto& before = result.reset_before;
    auto& returned = result.reset_return;
    for (const auto& entry : flow.iterations) {
      budget.Step();
      if (!entry) continue;
      const auto& loop = *entry;
      const auto steps = std::span(loop.events).subspan(static_cast<std::size_t>(ForOfEventKind::kNextCall));
      const bool ordinary = std::ranges::none_of(steps, [&](const auto& step) {
        return throws[step.before.value].has_value();
      });
      if (!ordinary) continue;
      before.push_back(loop.statement);
      const auto next = steps.front().before;
      // An unlabelled or labelled continue with a direct edge to this step
      // has no intervening iterator close. Its own syntax can clear the flag.
      for (auto e = flow.events[next.value].incoming; e; e = flow.edges[*e].incoming) {
        budget.Step();
        const auto& edge = flow.edges[*e];
        const auto owner = flow.events[edge.from.value].owner;
        if (!edge.active || edge.completion != FlowCompletion::kJump || !owner) continue;
        const auto* transfer = std::get_if<ContinueStmt>(&tree.statements[owner->value].statement);
        if (transfer && transfer->target == loop.statement) before.push_back(*owner);
      }
    }
    const auto starts_close = [&](FlowPoint point, PendingCompletionKind kind) {
      for (auto e=flow.events[point.value].outgoing; e; e=flow.edges[*e].outgoing) {
        budget.Step(1 + std::bit_width(flow.iteration_closes.size()));
        const auto target=flow.edges[*e].to;
        const auto found=std::ranges::lower_bound(flow.iteration_closes,target,{},&FlowIterationClose::entry);
        if (flow.edges[*e].active && found!=flow.iteration_closes.end() && found->entry==target &&
            found->pending==kind && !throws[found->getter_error.value] && !throws[found->call_error.value] &&
            !throws[found->primitive.value]) return true;
      }
      return false;
    };
    for (std::uint32_t i=0; i<tree.statements.size(); ++i) {
      budget.Step();
      if (!flow.statement_semantics[i] || !flow.statement_semantics[i]->abrupt) continue;
      const auto point=*flow.statement_semantics[i]->abrupt;
      const auto& node=tree.statements[i].statement;
      if (std::holds_alternative<BreakStmt>(node) && starts_close(point, PendingCompletionKind::kBreak)) before.push_back({i});
      if (std::holds_alternative<ReturnStmt>(node) && starts_close(point, PendingCompletionKind::kReturn)) returned.push_back({i});
    }
    std::ranges::sort(before, [&](auto a, auto b){budget.Step();return a<b;});
    before.erase(std::unique(before.begin(),before.end()),before.end());
    budget.Admit(before.capacity()+returned.capacity(),sizeof(StmtId));
    for (const auto id : before) { budget.Step(); events[flow.statements[id.value].value].leave=true; }
    for (const auto id : returned) { budget.Step(); events[flow.statement_semantics[id.value]->abrupt->value].leave=true; }
  }
  const auto size = std::ranges::count(regions, true, &Region::printed);
  budget.Step(regions.size());
  Reserve(result.statements, size, budget);
  for (std::uint32_t i=0; i<regions.size(); ++i) {
    budget.Step();
    if (!regions[i].printed) continue;
    if (i >= flow.statements.size() || i >= flow.statement_semantics.size() || !flow.statement_semantics[i]) return {};
    const auto& stmt = *flow.statement_semantics[i];
    if (!stmt.normal_exit || stmt.completion != FlowStatementCompletion::kNormal ||
        flow.statements[i].value >= events.size() || stmt.normal_exit->value >= events.size()) return {};
    events[flow.statements[i].value].enter=true;
    events[stmt.normal_exit->value].leave=true;
    result.statements.push_back(StmtId{i});
  }
  for (const auto& read : selection.reads) {
    budget.Step();
    const auto* reference = FindFlowOriginalCellReference(flow, read.load);
    if (!reference || reference->site != FlowReferenceSite{read.expression}) return {};
    const auto* alternate = std::get_if<LiveFrameCell>(&read.alternate);
    if (alternate) {
      if (!HasOriginalCellAt(flow, alternate->cell, reference->point) ||
          !flow.BindingInScope(alternate->symbol, reference->owner) ||
          !flow.bindings[alternate->symbol.value].unique_spelling)
        return {};
      const auto& unit = flow.bindings[alternate->symbol.value].lifetime;
      if (const auto* local = std::get_if<ScopeBindingLifetime>(&unit)) {
        // An inner, repeatable scope needs a separate instance proof.
        if (local->scope != tree.body_scope) return {};
      } else if (!std::holds_alternative<EnclosingBindingLifetime>(unit)) return {};
    }
    // A read may keep a removed TDZ edge only if the alternate cell is also
    // initialized. That fact belongs to its creator, not the representative
    // cell selected by the working graph.
    const bool may_throw = flow.events[reference->point.value].read_completion == FlowReadCompletion::kUnproved;
    if (read.expression.value >= flow.normal_kinds.size() || read.expression.value >= flow.normal_truths.size() ||
        flow.normal_kinds[read.expression.value] != analysis::ValueKinds::Language() ||
        flow.normal_truths[read.expression.value] != TruthDomains::All() ||
        (alternate && !may_throw && !alternate->initialized_for_invocation))
      return {};
    bool abrupt=false, normal=false;
    for (auto e=flow.events[reference->point.value].outgoing;e;e=flow.edges[*e].outgoing) {
      budget.Step();
      const auto& edge=flow.edges[*e];
      if (!edge.active) continue;
      abrupt |= edge.completion == FlowCompletion::kThrow;
      normal |= edge.completion == FlowCompletion::kNormal;
    }
    if (!normal || (alternate && may_throw && !abrupt)) return {};
    events[reference->point.value].read=true;
  }
  // Each state is visited once. Reuse the finalized edge activity and
  // adjacency, comparing source marker writes with the original throw route.
  enum State : std::uint8_t { kNested=1, kMarker=2 };
  struct Visit { FlowPoint point; std::uint8_t state; };
  std::pmr::vector<Visit> pending(&scratch);
  const auto enqueue = [&](FlowPoint point, std::uint8_t state) {
    auto& event = events[point.value];
    if (event.leave) state &= ~kMarker;
    if (event.enter) state |= kMarker;
    const auto bit = std::uint8_t{1} << state;
    if (event.visited & bit) return;
    event.visited |= bit;
    pending.push_back({point,state});
  };
  enqueue(flow.entry,0);
  for (std::size_t i=0;i<pending.size();++i) {
    budget.Step();
    const auto [point,state] = pending[i];
    const auto& event = flow.events[point.value];
    if (events[point.value].read && bool(state & kNested) != bool(state & kMarker)) return {};
    for (auto e=event.outgoing;e;e=flow.edges[*e].outgoing) {
      budget.Step();
      const auto& edge=flow.edges[*e];
      if (!edge.active) continue;
      auto next=state;
      if (Throws(edge.completion)) {
        const bool owned=event.owner && regions[event.owner->value].original;
        const bool matched=throws[point.value] == edge.to;
        if (matched && !(state & kMarker)) return {};
        if (!refined && (owned != matched || ((state & kMarker) && !(state & kNested) && !matched))) return {};
        if (matched) next |= kNested;
      }
      enqueue(edge.to,next);
    }
  }
  return result;
}

void PublishOrdinaryFrameApproximation(FunctionTree& tree) {
  const auto& binding = tree.conditional_binding_join;
  if (!binding || binding->ordinary_frame_approximation || tree.close_frame_selection) return;
  const auto access = binding->frame_slot_range
      ? std::optional{binding->frame_slot_range->pc} : tree.close_frame_entry_access;
  // The validated tree already binds ordinary lexical cells. Its conditional
  // receipt identifies the remaining physical-frame obligation, including
  // varying states without a single read witness. Keep that distinction in
  // the annotation; do not turn the assumption into an exact proof.
  auto assumed = std::make_shared<ConditionalFrameBinding>();
  assumed->method = binding->method;
  assumed->join = binding->join;
  assumed->bindings = binding->bindings;
  assumed->arrivals = binding->arrivals;
  assumed->terminal_scope_exit = binding->terminal_scope_exit;
  assumed->frame_slot_range = binding->frame_slot_range;
  assumed->ordinary_frame_approximation = access.value_or(binding->join);
  assumed->approximation_at_join = !access;
  assumed->preserve_ancestry = false;
  tree.conditional_binding_join = std::move(assumed);
}

std::shared_ptr<const CloseFrameSelection> ProveCloseFrameSelection(const FilePhasedFunction& method,
    const FunctionTree& tree, const TreeFlow& flow, const CellPlan* cells,
    ClassCreator creator, const ClassCaptureParent& parent, EntryFrameCount frames, const CaptureCells* capture,
    std::optional<abc::CodeOffset>& entry_access, TreeCheckBudget& budget) {
  if (!tree.conditional_binding_join || tree.conditional_binding_join->ordinary_frame_approximation ||
      !flow.original) return {};
  std::vector<SourceRead> reads;
  CloseFrameSelection selection;
  if (const auto& live = tree.conditional_binding_join->frame_reads) {
    if (!ResolveFrameReads(method, tree, *flow.original, cells, *live, frames, capture, selection.live.emplace(),
            entry_access, budget)) return {};
  } else if (!ReadSelection(method, tree, *flow.original, reads, selection,
          frames, entry_access, budget) || !ProveCreatorCells(creator, parent, reads, selection, budget) ||
      !IndexCloseFrameReads(selection, budget)) return {};
  const auto before = budget.ActiveBytes();
  auto proof = std::allocate_shared<CloseFrameSelection>(RecoveryAllocator<CloseFrameSelection>{budget},
      std::move(selection));
  proof->control_block_bytes = budget.ActiveBytes() - before - sizeof(*proof);
  return proof;
}
bool VerifyTerminalCloseFrame(const ConditionalFrameBinding& binding, const TreeFlow& flow,
    const ExternalFamilyCapture& creator) {
  if (!binding.terminal_scope_exit || !flow.original || !flow.original->iterations) return false;
  // GenerateProgram installs GlobalEnv for this entry. The release
  // POPLEXENV implementations read its BaseEnv slot at PARENT_ENV_INDEX
  // in bounds, even though the result is no longer an environment. The
  // terminal proof excludes every use of that result, including another pop.
  return ModuleCreatorFrames(creator) == 0;
}
}  // namespace abcd::source

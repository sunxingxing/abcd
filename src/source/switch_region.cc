// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "switch_region.h"
#include "control_region_interval.h"
#include "predicate_facts.h"

#include <algorithm>
#include <limits>
#include <numeric>

#include "../analysis/method_analysis_context.h"
#include "abcd/analysis/dominators.h"
#include "cell_evaluation.h"
#include "call_plan.h"
namespace abcd::source {
namespace {
using namespace analysis;
using Error = ControlError;
void Require(bool b) {
  if (!b) throw Error::kCrossEntry;
}
struct Test {
  OpId branch, comparison;
  std::array<ValueOperand, 2> operands;
  EdgeId match, miss;
  bool Observes(ValueId value) const {
    for (const auto& operand : operands)
      if (const auto* id = std::get_if<ValueId>(&operand); id && *id == value) return true;
    return false;
  }
  // Non-owning block id, valid only for this original miss edge. A link
  // initially proves a common operand. Partitioning retains only links
  // that preserve the discriminant of this run.
  std::optional<std::uint32_t> successor{};
  // Bit i denotes a canonical operand of this test also read by
  // its immediate miss successor. At a dispatch root narrow that mask
  // to operands shared by the entire selected run.
  std::uint8_t shared_operands = 0;
  bool separate_prelude = false;
};
enum class JoinUse : std::uint8_t { kNone, kValue, kPredicate };
struct DispatchCorridor {
  // After test linking, this column is available for the forward
  // convergence proof in methods containing natural loops.
  std::optional<std::uint32_t> endpoint;
  // First block across an inert corridor. Absent for an inert cycle.
  std::optional<std::uint32_t> destination;
  // The first boundary after a private straight-line arm. Phi transports
  // still belong to that arm, even when they make its last block non-inert.
  std::optional<std::uint32_t> private_end;
  std::uint32_t incoming = 0;
  JoinUse join_use = JoinUse::kNone;
  // Set at a dispatch root only after every private terminal arm closes.
  bool terminal_scope = false;
  std::optional<OpId> pending_read;
};
struct View {
  SwitchRegions proof;
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  ControlLoopLayout loops;
};
// Only strict comparisons have a payload. Keep a compact block-to-test
// map for corridor queries, and iterate the sparse tests for root discovery.
class DispatchPredicates {
 public:
  void Add(std::uint32_t block, Test test) {
    blocks_.push_back(block);
    tests_.push_back(std::move(test));
  }
  void Index(std::size_t count) {
    // A dispatch root must have another distinct test on its miss edge.
    // A self edge cannot dominate entry to its own source.
    Require(tests_.size() >= 2);
    by_block_.resize(count);
    for (std::uint32_t i = 0; i < blocks_.size(); ++i) by_block_[blocks_[i]] = i + 1;
  }
  Test* operator[](std::uint32_t block) {
    const auto link = by_block_[block];
    return link ? &tests_[link - 1] : nullptr;
  }
  std::span<const std::uint32_t> Blocks() const { return blocks_; }

 private:
  std::vector<std::uint32_t> by_block_, blocks_;
  std::vector<Test> tests_;
};

template<class T>
T CheckedDominance(std::variant<T, DominatorError> result) {
  if (const auto* e = std::get_if<DominatorError>(&result)) {
    if (*e == DominatorError::kWorkLimit) throw Error::kWorkLimit;
    if (*e == DominatorError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kInvalidGraph;
  }
  return std::get<T>(std::move(result));
}
bool Inert(const ValueProgram& g, std::uint32_t b) {
  const auto& block = g.blocks[b];
  if (block.edge_count != 1) return false;
  for (std::uint32_t i = 0; i < block.op_count; ++i) {
    const auto& o = g.ops[block.first_op.value + i];
    if (o.life == ValueLife::kLive &&
        (o.result || o.use_count || IsEnvironmentState(o.operation) ||
         o.normal != LanguageEffect::kNone ||
         o.before_throw != LanguageEffect::kNone ||
         o.exceptional != ExceptionalCompletion::kImpossible))
      return false;
  }
  return true;
}
// Follow the original sole eager uses through copies and operands, so a
// value can retain its role as a predicate or as a pending member argument.
// This guides control layout. Expression placement, effects and receiver
// identity are still checked by the selection and Reference planners.
void IndexJoinUses(const ValueProgram& graph, const DominatorTree& dom,
                   std::span<DispatchCorridor> corridors) {
  enum class Visit : std::uint8_t { kNew, kActive, kDone };
  struct UseRoute {
    Visit visit{};
    bool predicate = false;
    std::optional<OpId> read;
  };
  std::vector<UseRoute> uses;
  std::vector<ValueId> path;
  uses.resize(graph.values.size());
  path.resize(graph.values.size());
  const auto earlier = [&](std::optional<OpId> a, std::optional<OpId> b) {
    if (!a || !b) return a ? a : b;
    const auto& first = graph.ops[a->value];
    const auto& second = graph.ops[b->value];
    const auto rank = [&](const ValueOp& op) {
      return std::pair{dom.nodes[op.block.value].begin, op.order};
    };
    return rank(first) <= rank(second) ? a : b;
  };
  const auto sole = [&](ValueId value) -> const OperandUse* {
    const OperandUse* found = nullptr;
    for (auto at = graph.values[value.value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      if (found) return nullptr;
      found = &use;
    }
    return found;
  };
  for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
    const auto& value = graph.values[i];
    const auto* phi = std::get_if<PhiDefinition>(&value.origin);
    if (value.life != ValueLife::kLive || !phi) continue;
    auto at = ValueId{i};
    std::size_t count = 0;
    std::optional<OpId> read;
    bool predicate = false;
    while (true) {
      auto& state = uses[at.value];
      if (state.visit == Visit::kDone) {
        read = state.read;
        predicate = state.predicate;
        break;
      }
      if (state.visit == Visit::kActive) {
        // A cyclic value chain cannot place a Reference inside one interval.
        while (count) uses[path[--count].value] = {Visit::kDone, false, {}};
        break;
      }
      state.visit = Visit::kActive;
      path[count++] = at;
      const auto* use = sole(at);
      const auto* owner = use ? std::get_if<OpId>(&use->owner) : nullptr;
      if (!owner || use->purpose != ReadPurpose::kOperand || use->role == OperandRole::kReceiver) break;
      if (use->role == OperandRole::kArgument) state.read = MemberProperty(graph, *owner);
      const auto& consumer = graph.ops[owner->value];
      if (use->role == OperandRole::kCondition && std::holds_alternative<ValueBranch>(consumer.operation)) {
        predicate = true;
        break;
      }
      const auto shape = DescribeEvaluation(consumer.operation);
      if (!consumer.result || !shape || shape->NeedsSnapshot(use->role, false)) break;
      at = *consumer.result;
    }
    while (count) {
      auto& state = uses[path[--count].value];
      read = earlier(state.read, read);
      state = {Visit::kDone, predicate, read};
    }
    auto& corridor = corridors[phi->block.value];
    if (predicate) corridor.join_use = JoinUse::kPredicate;
    corridor.pending_read = earlier(corridor.pending_read, uses[i].read);
  }
}
DispatchPredicates FindDispatchPredicates(const ValueProgram& g, std::uint32_t n) {
  DispatchPredicates tests;
  ValueIdentities local;
  auto ids = MethodAnalysisContext::Components(g, local);
  if (const auto* e = std::get_if<ValueSimplifyError>(&ids)) {
    if (*e == ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
    if (*e == ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kInvalidGraph;
  }
  const auto& identity = *std::get<const ValueIdentities*>(ids);
  const auto canonical = [&](ValueOperand v) {
    if (auto* p = std::get_if<ValueId>(&v)) *p = identity.canonical[p->value];
    return v;
  };
  for (std::uint32_t b = 0; b < n; ++b) {
    const auto& block = g.blocks[b];
    if (block.edge_count != 2 || !block.op_count) continue;
    const OpId branch{block.first_op.value + block.op_count - 1};
    const auto& o = g.ops[branch.value];
    const auto* br = std::get_if<ValueBranch>(&o.operation);
    if (!br || o.use_count != 1) continue;
    if (br->predicate != UnaryOperator::kFalseOrZero &&
        br->predicate != UnaryOperator::kTrueOrNonzeroNumber)
      continue;
    const auto operand = canonical(g.uses[o.first_use.value].operand);
    const auto* v = std::get_if<ValueId>(&operand);
    const auto* def =
        v ? std::get_if<OpResult>(&g.values[v->value].origin) : nullptr;
    if (!def) continue;
    const auto& cmp = g.ops[def->op.value];
    const auto polarity = TruthOnEquality(cmp);
    if (!polarity) continue;
    const bool match_taken = *polarity == (br->predicate == UnaryOperator::kTrueOrNonzeroNumber);
    // Only the first test can own statements before its comparison.
    // When neither comparison input originates here, an earlier live
    // binary operation cannot be part of the case key. Keep its effects
    // on the original miss path, even if its result is discarded.
    bool separate = false;
    if (cmp.block.value == b) {
      const auto local = [&](ValueOperand operand) {
        const auto value = canonical(operand);
        const auto* id = std::get_if<ValueId>(&value);
        const auto* source = id ? std::get_if<OpResult>(&g.values[id->value].origin) : nullptr;
        return source && g.ops[source->op.value].block.value == b;
      };
      if (!local(g.uses[cmp.first_use.value].operand) && !local(g.uses[cmp.first_use.value + 1].operand)) {
        for (auto i = block.first_op.value; i < def->op.value; ++i)
          if (g.ops[i].life == ValueLife::kLive && std::holds_alternative<ValueBinary>(g.ops[i].operation))
            separate = true;
      }
    }
    tests.Add(b, Test{branch,
                    def->op,
                    {canonical(g.uses[cmp.first_use.value].operand),
                     canonical(g.uses[cmp.first_use.value + 1].operand)},
                    {block.first_edge.value + (match_taken ? 0U : 1U)},
                    {block.first_edge.value + (match_taken ? 1U : 0U)}, {}, 0, separate});
  }
  tests.Index(n);
  return tests;
}

// A match jumps to its original body, even when several tests share it.
// In source order an empty label instead enters the first following body.
// Prove both that implicit transfer and explicit case fall-through against
// the same successor. Only default can move without reordering evaluations.
// Return the only required permutation (the default insertion point).
// A refusal is local to this region; no proof has been published yet.
constexpr auto kRejected = std::numeric_limits<std::uint32_t>::max();
std::optional<std::uint32_t> ClauseLayout(
    const ValueProgram& graph, const SwitchRegions& proof, const SwitchRegion& region,
    std::span<const std::optional<std::uint32_t>> falls) {
  const auto& clauses = proof.clauses;
  const auto first = region.first_clause, end = first + region.clause_count;
  const auto last = end - 1;
  auto insertion = last;
  if (!clauses[last].test) {
    const auto body = clauses[last].body;
    Require(body.has_value());
    std::optional<std::uint32_t> alias, predecessor;
    for (auto c = first; c < last; ++c) {
      if (graph.edges[clauses[c].test->match.value].target == *body) alias = c;
      if (falls[c] == last) predecessor = c;
    }
    if (alias) insertion = *alias + 1;
    else if (predecessor) insertion = *predecessor + 1;
    else if (falls[last]) {
      if (falls[last] == kRejected) return {};
      // Never divert matches through a default inside an empty group.
      insertion = *falls[last];
      while (insertion > first && !clauses[insertion-1].body &&
             !clauses[insertion-1].entry_break) --insertion;
    }
  }

  auto next = end;
  for (auto pos = end; pos-- > first;) {
    const auto c = pos == insertion ? last : pos > insertion ? pos - 1 : pos;
    const auto& clause = clauses[c];
    if (falls[c] && (next == end || *falls[c] != next)) return {};
    if (clause.body || clause.entry_break) {
      next = c;
    } else {
      Require(clause.test.has_value());
      if (next == end || clauses[next].body != graph.edges[clause.test->match.value].target)
        return {};
    }
  }
  return insertion;
}

// The same reverse references survive both rejected region removal
// and the later coalescing of silent loop destinations.
void BindPort(SwitchRegions& proof, const SwitchPortEvidence& port, std::uint32_t slot) {
  if (port.kind == SwitchPortKind::kMatchBreak || port.kind == SwitchPortKind::kGroupBreak)
    proof.clauses[port.clause].entry_break = SwitchPort{slot};
  if (port.kind == SwitchPortKind::kMissBreak)
    proof.regions[port.region].miss_break = SwitchPort{slot};
}

// Keep disjoint, proven layouts even when another dispatch has no valid
// source order. Dropped vertices and edges remain in the original CFG for
// ordinary structural recovery. The projection is built only once.
void SelectLayouts(const ValueProgram& graph, SwitchRegions& proof,
                   std::span<const std::optional<std::uint32_t>> falls,
                   std::span<std::uint32_t> positions, std::span<std::uint32_t> regions) {
  auto& clauses = proof.clauses;
  std::uint32_t kept = 0, written = 0;
  bool changed = false;
  for (std::uint32_t r = 0; r < proof.regions.size(); ++r) {
    auto& region = proof.regions[r];
    const auto insertion = ClauseLayout(graph, proof, region, falls);
    const auto first = region.first_clause, end = first + region.clause_count;
    const auto last = end - 1;
    if (!changed) {
      if (insertion == last) {
        ++kept;
        written = end;
        continue;
      }
      // Materialize maps only on the first non-identity layout. Both
      // scratch columns are block-sized and all test entries are disjoint.
      std::iota(positions.begin(), positions.begin() + first, 0U);
      std::iota(regions.begin(), regions.begin() + r, 0U);
      changed = true;
    }
    if (!insertion) {
      regions[r] = kRejected;
      continue;
    }
    regions[r] = kept;
    for (auto c = first; c < last; ++c)
      positions[c] = written + (c - first) + (c >= *insertion);
    positions[last] = written + (*insertion - first);
    if (*insertion != last)
      std::rotate(clauses.begin() + *insertion, clauses.begin() + last, clauses.begin() + end);
    if (written != first) {
      std::move(clauses.begin() + first, clauses.begin() + end, clauses.begin() + written);
      region.first_clause = written;
      proof.regions[kept] = std::move(region);
    }
    written += end - first;
    ++kept;
  }
  Require(kept != 0);
  if (!changed) return;
  proof.regions.resize(kept);
  clauses.resize(written);
  for (auto& owner : proof.blocks) {
    if (!owner) continue;
    const auto region = regions[owner->region];
    if (region == kRejected) {
      owner.reset();
      continue;
    }
    owner->region = region;
    if (owner->clause) owner->clause = positions[*owner->clause];
  }
  std::uint32_t ports = 0;
  for (auto port : proof.ports) {
    port.region = regions[port.region];
    if (port.region == kRejected) continue;
    if (port.clause != SwitchPortEvidence::kNoClause) port.clause = positions[port.clause];
    BindPort(proof,port,ports);
    proof.ports[ports++] = port;
  }
  proof.ports.resize(ports);
}

// A continue to an enclosing loop remains an original loop transfer.
// It supplies neither a switch landing nor a case-order dependency.
bool EnclosingContinue(const LoopForest& forest, const DominatorTree& dom,
                       std::uint32_t root, std::uint32_t edge) {
  const auto loop = forest.backedges[edge];
  return loop && dom.Dominates({forest.loops[loop->value].header.value},{root});
}

// A return or throw may leave every enclosing natural loop. Do not
// import blocks from a sibling loop or a child with its own activation.
bool TerminalScope(const LoopForest& forest, std::optional<LoopId> dispatch,
                   std::optional<LoopId> block) {
  return dispatch && (!block || block == forest.loops[dispatch->value].parent);
}

// A sibling loop starts in the dispatch scope even though its physical
// header belongs to the new loop. Both ends of a transfer must use this
// same boundary, including an exit directly into the next case's loop.
bool NormalLanding(std::span<const NaturalLoop> loops, std::optional<LoopId> scope,
                   std::optional<LoopId> owner, std::uint32_t target) {
  return owner == scope || (owner && loops[owner->value].header.value == target &&
                            loops[owner->value].parent == scope);
}

// An internal loop is opaque to the ordering of switch bodies. Its
// header and local backedges stay in one ownership run. Ordinary exits
// can also land at a verified body boundary in the dispatch scope.
// Check only immediate parents: their headers are checked in the
// same pass, including arbitrarily deep nesting.
bool ClosedBodyLoops(const ValueProgram& graph, const LoopForest& forest,
                     const DominatorTree& dom, const SwitchRegions& proof, std::uint32_t root,
                     std::optional<WorkBlockId> follow, std::optional<WorkBlockId> enclosing_exit,
                     std::span<const WorkBlockId> tails, std::span<const std::uint32_t> claimed) {
  if (forest.loops.empty()) return true;
  const auto scope = forest.owners[root];
  for (const auto id : claimed) {
    const auto inner = forest.owners[id];
    if (inner == scope) continue;
    const auto& owner = proof.blocks[id];
    if (TerminalScope(forest,scope,inner)) {
      // Natural membership ends at the last path to a backedge. A
      // private return/throw DAG has no such path. Prove closure by
      // checking every owned edge once, including both sides of joins.
      if (inner && forest.loops[inner->value].header.value == id) return false;
      if (owner->Dispatch()) continue;
      const auto vertex = ControlGraphView{graph}.Node({id});
      if (!vertex.arc_count && !vertex.IsSourceTerminal()) return false;
      for (std::uint32_t k = 0; k < vertex.arc_count; ++k) {
        const auto edge = vertex.first_arc.value+k;
        const auto target = graph.edges[edge].target.value;
        if (forest.backedges[edge] || forest.owners[target] != inner) return false;
        const auto& next = proof.blocks[target];
        if (next == owner) continue;
        // Private prefixes may share an abrupt suffix. The suffix
        // itself must close under this same check, in forward order.
        if (!next || next->region != owner->region) return false;
        if (next->clause) {
          // A keyed landing has not yet been assigned its tail slot.
          // Lifting or ordered fall-through must prove the final order.
          const auto& clause = proof.clauses[*next->clause];
          if (clause.body != WorkBlockId{target}) return false;
        } else if (!next->tail || (owner->tail && *owner->tail >= *next->tail) ||
                   tails[*next->tail].value != target) return false;
      }
      continue;
    }
    if (!inner || owner->Dispatch()) return false;
    const auto& loop = forest.loops[inner->value];
    if (proof.blocks[loop.header.value] != owner) return false;
    if (loop.header.value == id) {
      const bool entry = owner->clause ? proof.clauses[*owner->clause].body == WorkBlockId{id}
                                       : owner->tail && tails[*owner->tail] == WorkBlockId{id};
      if (entry && loop.parent != scope) return false;
      if (loop.parent != scope &&
          (!loop.parent || proof.blocks[forest.loops[loop.parent->value].header.value] != owner))
        return false;
    }
    const auto& block = graph.blocks[id];
    for (std::uint32_t k = 0; k < block.edge_count; ++k) {
      const auto edge = block.first_edge.value+k;
      const auto target = graph.edges[edge].target;
      const auto& next = proof.blocks[target.value];
      if (next == owner || target == enclosing_exit ||
          EnclosingContinue(forest,dom,root,edge)) continue;
      if (!NormalLanding(forest.loops,scope,forest.owners[target.value],target.value)) return false;
      if (target == follow) continue;
      // The port pass checks the exact landing after keyed lifting.
      if (!next || next->region != owner->region || next->Dispatch()) return false;
    }
  }
  return true;
}

// A switch break is abrupt even inside a child loop. Natural loop
// membership omits prefixes which cannot return to a backedge. Do not
// mistake each of these prefixes for another normal loop continuation.
//
// First prove all paths end in explicit breaks of the same switch body.
// Then propagate the incoming activation over that DAG. A foreign edge,
// a second activation or a silent fallthrough prevents adoption. Neither
// pass changes the original edge programs or the targets of the breaks.
void PlaceBreakRegions(const ValueProgram& g, const LoopForest& forest, View& v,
                       std::span<const DispatchCorridor> corridors,
                       std::span<std::uint8_t> closed, std::span<std::uint32_t> arrival,
                       std::span<std::uint32_t> retained) {
  std::fill_n(retained.begin(),forest.loops.size(),kRejected);
  std::fill(closed.begin(),closed.end(),0);
  const auto& bodies = v.proof.blocks;
  auto& owners = v.loops.owners;
  // A critical exit edge may have a private Phi transfer block while a
  // sibling edge already falls directly into the same switch landing.
  // Reuse the arrival column until the forward propagation below.
  std::fill(arrival.begin(),arrival.end(),kRejected);
  for (const auto& port : v.proof.ports) {
    const auto& edge = g.edges[port.edge.value];
    if (port.kind == SwitchPortKind::kBreak) ++closed[edge.source.value];
    if (port.kind != SwitchPortKind::kFallThrough) continue;
    const auto loop = owners[edge.source.value];
    const auto scope = owners[v.proof.regions[port.region].entry.value];
    if (loop && loop != scope)
      arrival[forest.loops[loop->value].header.value] = edge.target.value;
    else if (g.blocks[edge.source.value].edge_count == 1 &&
             corridors[edge.source.value].incoming == 1)
      arrival[edge.source.value] = edge.target.value;
  }
  for (auto it = forest.forward_order.rbegin(); it != forest.forward_order.rend(); ++it) {
    const auto b = it->value;
    const auto& body = bodies[b];
    const auto& block = g.blocks[b];
    if (!body || body->Dispatch() || !block.edge_count) {
      closed[b] = 0;
      continue;
    }
    const auto scope = owners[v.proof.regions[body->region].entry.value];
    if (owners[b] != scope) {
      closed[b] = 0;
      // Leave a natural continuation outside the child. Prefer a
      // landing that cannot move, preserving single-exit loop layouts.
      if (!owners[b]) continue;
      auto& keep = retained[owners[b]->value];
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        const auto e = block.first_edge.value+i;
        const auto to = g.edges[e].target.value;
        if (forest.backedges[e] || owners[to] == owners[b] || bodies[to] != body) continue;
        // A child header starts a nested activation. A landing in an
        // intermediate parent already supplies a real loop successor.
        if (owners[to] && forest.loops[owners[to]->value].header.value == to) continue;
        // A sole predecessor proves that this action runs only on
        // the exiting branch. Preserve both edges and the copy program.
        const auto landing = arrival[forest.loops[owners[b]->value].header.value];
        if (landing != kRejected && arrival[to] == landing && owners[to] == scope) {
          owners[to] = owners[b];
          continue;
        }
        if (keep == kRejected || !closed[to]) keep = to;
      }
      continue;
    }
    auto exits = closed[b];
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      const auto e = block.first_edge.value+i;
      const auto to = g.edges[e].target.value;
      if (!forest.backedges[e] && closed[to] && bodies[to] == body) ++exits;
    }
    closed[b] = exits == block.edge_count;
  }
  std::fill(arrival.begin(),arrival.end(),kRejected);
  for (const auto id : forest.forward_order) {
    const auto b = id.value;
    if (closed[b] && arrival[b] != kRejected) owners[b] = owners[arrival[b]];
    const auto& block = g.blocks[b];
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      const auto to = g.edges[block.first_edge.value+i].target.value;
      if (!closed[to]) continue;
      // Backedges target a loop header, which cannot be in the closed
      // DAG. Every other predecessor arrives before the target is read.
      if (bodies[b] != bodies[to] || !owners[b] || retained[owners[b]->value] == to ||
          bodies[forest.loops[owners[b]->value].header.value] != bodies[to] ||
          (arrival[to] != kRejected && owners[arrival[to]] != owners[b])) {
        closed[to] = 0;
      } else arrival[to] = b;
    }
  }
}

// The order of the comparisons does not constrain the order of shared
// bodies. Traverse their actual edges in the grouped ownership log.
// Every unfinished body resumes at its next physical edge.
struct KeyedBody {
  std::uint32_t cursor = kRejected;
  std::uint32_t finish = kRejected;
  std::uint8_t edge = 0;
  bool active = false;
};
bool LiftKeyedContinuations(const ValueProgram& graph, const LoopForest& forest,
                            const DominatorTree& dom, SwitchRegions& proof, SwitchRegion& region,
                            std::span<const std::uint32_t> claimed,
                            std::span<const WorkBlockId> conflicts, bool mixed,
                            std::vector<std::uint32_t>& stack,
                            std::vector<KeyedBody>& bodies) {
  const auto first = region.first_clause;
  const auto end = first + region.clause_count;
  const auto root = region.entry.value;
  const auto index = proof.blocks[root]->region;
  // Existing tails need scheduling only if one enters a keyed body.
  // Give them the slots immediately after the clause range.
  const auto existing = mixed ? static_cast<std::uint32_t>(region.tails.size()) : 0U;
  bodies.assign(region.clause_count+existing,{});
  const auto entry_of = [&](std::uint32_t c) -> std::optional<WorkBlockId> {
    if (c >= end) return region.tails[c-end];
    return proof.clauses[c].body;
  };
  const auto body = [&](std::uint32_t c) -> KeyedBody& { return bodies[c-first]; };
  for (std::uint32_t i = 0; i < claimed.size(); ++i) {
    const auto id = claimed[i];
    const auto& owner = *proof.blocks[id];
    if (owner.clause && proof.clauses[*owner.clause].body == WorkBlockId{id})
      body(*owner.clause).cursor = i;
    if (mixed && owner.tail && region.tails[*owner.tail] == WorkBlockId{id})
      body(end+*owner.tail).cursor = i;
  }
  // Reuse the drained frontier heap. Only the dependency closure of
  // conflicting landings needs a traversal. No second CFG is allocated.
  stack.clear();
  std::uint32_t count = 0;
  for (auto seed = conflicts.size()+existing; seed-- > 0;) {
    std::uint32_t start;
    if (seed >= conflicts.size()) {
      start = end + static_cast<std::uint32_t>(seed-conflicts.size());
    } else {
      const auto entry = conflicts[seed];
      const auto& owner = proof.blocks[entry.value];
      // A contracted default may have reclaimed a formerly keyed suffix.
      if (!owner || owner->region != index || !owner->clause) continue;
      start = *owner->clause;
      if (entry_of(start) != entry) continue;
    }
    if (body(start).finish != kRejected) continue;
    stack.push_back(start);
    body(start).active = true;
    while (!stack.empty()) {
      const auto c = stack.back();
      auto& row = body(c);
      if (row.cursor == kRejected) return false;
      const auto in_body = [&](std::uint32_t id) {
        const auto& owner = *proof.blocks[id];
        return c < end ? owner.clause == c : owner.tail == c-end;
      };
      if (row.cursor == claimed.size() || !in_body(claimed[row.cursor])) {
        row.finish = count++;
        row.active = false;
        stack.pop_back();
        continue;
      }
      const auto& site = graph.blocks[claimed[row.cursor]];
      if (row.edge == site.edge_count) {
        ++row.cursor;
        row.edge = 0;
        continue;
      }
      const auto edge = site.first_edge.value + row.edge++;
      const auto target = graph.edges[edge].target;
      if (forest.backedges[edge]) {
        if (proof.blocks[target.value] != proof.blocks[claimed[row.cursor]] &&
            !EnclosingContinue(forest,dom,root,edge)) return false;
        continue;
      }
      if (target == region.follow || target == region.enclosing_exit) continue;
      const auto& next = proof.blocks[target.value];
      if (!next || next->region != index) return false;
      if (next->tail && !mixed) continue;
      if (next->Dispatch()) return false;
      const auto child = next->tail ? end+*next->tail : *next->clause;
      if (child == c) continue;
      if (entry_of(child) != target || body(child).active) return false;
      if (body(child).finish != kRejected) continue;
      body(child).active = true;
      stack.push_back(child);
    }
  }
  // Reverse finishing order places every lifted predecessor before its
  // successors. Leave comparisons and their edge programs in place.
  bool retained = false;
  for (auto c = first; c < end; ++c)
    retained |= body(c).finish == kRejected && proof.clauses[c].test && proof.clauses[c].body;
  // A switch reduced to nothing but transfers loses the source grouping.
  if (count == existing || !retained) return false;
  // Save old entries only for an interleaved layout. The ordinary
  // keyed-only path still writes its lifted prefix in place.
  if (mixed) {
    stack.resize(existing);
    for (std::uint32_t i = 0; i < existing; ++i) stack[i] = region.tails[i].value;
    region.tails.resize(count);
  } else region.tails.insert(region.tails.begin(),count,WorkBlockId{});
  for (auto c = first; c < end+existing; ++c) {
    auto& slot = body(c).finish;
    if (slot == kRejected) continue;
    slot = count-1-slot;
    if (c < end) {
      region.tails[slot] = *proof.clauses[c].body;
      proof.clauses[c].body.reset();
    } else region.tails[slot] = {stack[c-end]};
  }
  for (const auto id : claimed) {
    auto& owner = *proof.blocks[id];
    if (owner.tail) {
      owner.tail = mixed ? body(end+*owner.tail).finish : *owner.tail+count;
    } else if (owner.clause && body(*owner.clause).finish != kRejected) {
      owner.tail = body(*owner.clause).finish;
      owner.clause.reset();
    }
  }
  // A lifted default is no longer a positional clause. The original
  // final miss now enters its exact tail, with its own edge program.
  if (!proof.clauses[end-1].test && body(end-1).finish != kRejected) {
    Require(proof.clauses.size() == end);
    proof.clauses.pop_back();
    --region.clause_count;
  }
  return true;
}

// Contract adjacent fall-throughs into runs before choosing the native
// break destination. A whole run can move in front of the preceding
// runs iff no edge enters it from one of them. Never detach the follow.
void PreferNativeBreak(const ValueProgram& graph, SwitchRegions& proof,
                       SwitchRegion& region, std::span<const std::uint32_t> claimed,
                       std::vector<std::uint32_t>& scratch, bool lifted,
                       std::optional<WorkBlockId> lifted_miss,
                       std::span<const DispatchCorridor> corridors) {
  auto& tails = region.tails;
  if (tails.size() < 2) return;
  const auto index = proof.blocks[region.entry.value]->region;
  const auto last = region.first_clause + region.clause_count - 1;
  const bool explicit_default = !proof.clauses[last].test;
  // Reuse the drained frontier. No per-edge list or second CFG.
  const auto n = tails.size();
  scratch.assign(3*n,0);
  auto arrivals = std::span(scratch).first(n);
  auto adjacent = std::span(scratch).subspan(n,n);
  auto earliest = std::span(scratch).last(n);
  std::fill(earliest.begin(),earliest.end(),kRejected);
  auto pinned = kRejected;
  if (lifted) {
    // Lifted actions also receive direct dispatch edges. Charge a
    // contiguous group once, just as the later port coalescing does.
    // Physical match edges and their copies still remain distinct.
    std::optional<WorkBlockId> previous;
    for (auto c = region.first_clause; c <= last; ++c) {
      const auto& test = proof.clauses[c].test;
      if (!test) break;
      const auto target = graph.edges[test->match.value].target;
      if (previous == target) continue;
      previous = target;
      const auto& to = proof.blocks[target.value];
      if (to && to->region == index && to->tail) ++arrivals[*to->tail];
    }
    if (lifted_miss) {
      const auto& owner = proof.blocks[lifted_miss->value];
      Require(owner && owner->region == index && owner->tail);
      // Moving an implicit miss away from slot zero would synthesize
      // a default transfer. Keep the original layout in that case.
      if (*owner->tail == 0) return;
      // A live phi may need copies on the miss. Do not make the
      // predicate carry them just to remove a labelled transfer.
      if (corridors[lifted_miss->value].join_use != JoinUse::kNone)
        pinned = *owner->tail;
      else ++arrivals[*owner->tail];
    }
  }
  for (const auto id : claimed) {
    const auto& from = *proof.blocks[id];
    if (from.Dispatch()) continue;
    const auto& site = graph.blocks[id];
    for (std::uint32_t k = 0; k < site.edge_count; ++k) {
      const auto target = graph.edges[site.first_edge.value+k].target;
      const auto& to = proof.blocks[target.value];
      if (target == region.follow) {
        if (from.tail && *from.tail+1 == tails.size()) adjacent[*from.tail] = 1;
        continue;
      }
      if (!to || to->region != index || !to->tail || from.tail == to->tail) continue;
      auto& score = arrivals[*to->tail];
      if (from.tail) {
        if (*from.tail >= *to->tail) return;
        earliest[*to->tail] = std::min(earliest[*to->tail],*from.tail);
        if (*from.tail+1 == *to->tail) adjacent[*from.tail] = 1;
      } else {
        // ClauseLayout may move default before the last key. Both
        // possible final clauses must retain their implicit landing.
        if (explicit_default && *from.clause >= last-1 && *to->tail == 0) return;
        ++score;
      }
    }
  }
  // The original order is topological. A predecessor before the
  // run's first slot is therefore the only possible crossing input.
  // Include interior targets: checking just the head misses side entries.
  std::size_t best = 0, length = 0;
  for (std::size_t first = 0; first < n;) {
    auto limit = first;
    bool independent = true;
    do {
      independent &= earliest[limit] >= first;
      ++limit;
    } while (limit < n && adjacent[limit-1]);
    if (independent && first != pinned && !adjacent[limit-1] &&
        arrivals[first] > arrivals[best]) {
      best = first;
      length = limit-first;
    }
    first = limit;
  }
  if (!best) return;
  std::rotate(tails.begin(),tails.begin()+best,tails.begin()+best+length);
  for (const auto id : claimed) {
    auto& tail = proof.blocks[id]->tail;
    if (tail && *tail < best+length)
      *tail = static_cast<std::uint32_t>(*tail < best ? *tail+length : *tail-best);
  }
}

View Derive(const ValueProgram& g, const ControlFailure& seed) {
  Require(g.phases.empty() && !g.blocks.empty());
  const auto n = static_cast<std::uint32_t>(g.blocks.size());
  auto tests = FindDispatchPredicates(g, n);
  // Only the immutable entry-zero normal graph qualifies. A standalone
  // caller gets the exact tree computed over the loop predecessor index.
  constexpr ControlNodeId entry{0};
  DominatorTree standalone;
  auto loop_result = DiscoverControlLoops(ControlGraphView{g},{&entry,1},&standalone);
  if (const auto* e = std::get_if<LoopError>(&loop_result)) {
    if (*e == LoopError::kWorkLimit) throw Error::kWorkLimit;
    if (*e == LoopError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kCrossEntry;
  }
  auto& discovery = std::get<LoopDiscovery>(loop_result);
  const auto& forest = discovery.Forest();
  const auto& dom = discovery.shared_dominance ? *discovery.shared_dominance : standalone;
  EdgeDominance standalone_ingress;
  const auto& edge_dom = *CheckedDominance(
      MethodAnalysisContext::ExecutionIngress(g, dom, standalone_ingress));
  const auto edge_dominates = [&](EdgeId id, BlockId descendant) {
    const auto& edge = g.edges[id.value];
    const auto& source = g.blocks[edge.source.value];
    return edge_dom.Dominates(dom, {{edge.source.value}, id.value - source.first_edge.value},
                              {edge.target.value}, descendant);
  };
  // Empty dispatch corridors may carry neither SSA transfers nor lexical
  // activation boundaries. This census is shared by all candidate switches.
  std::vector<std::uint8_t> inert;
  std::vector<DispatchCorridor> corridors;
  inert.resize(n);
  corridors.resize(n);
  for (std::uint32_t b = 0; b < n; ++b) {
    inert[b] = Inert(g, b);
  }
  for (const auto& value : g.values) {
    if (value.life != ValueLife::kLive) continue;
    if (const auto* p = std::get_if<PhiDefinition>(&value.origin)) {
      inert[p->block.value] = 0;
      corridors[p->block.value].join_use = JoinUse::kValue;
    }
    if (const auto* c = std::get_if<CatchDefinition>(&value.origin))
      inert[c->block.value] = 0;
  }
  for (const auto& use : g.uses) {
    if (use.life == ValueLife::kLive && use.incoming)
      if (const auto* e = std::get_if<EdgeId>(&*use.incoming))
        inert[g.edges[e->value].source.value] = 0;
  }
  for (const auto& edge : g.edges) ++corridors[edge.target.value].incoming;
  for (const auto& loop : forest.loops) {
    inert[loop.header.value] = 0;
  }
  std::vector<std::uint8_t> state;
  // Evaluation corridors, case ownership, default remapping and
  // coverage are sequential phases sharing one block worklist.
  std::vector<std::uint32_t> work, roots, dispatch_clause, case_stamp;
  state.resize(n);
  work.resize(n);
  roots.reserve(tests.Blocks().size());
  // Test blocks and body entries have disjoint ownership. Only
  // entries carry the current region stamp, including shared labels.
  dispatch_clause.resize(n);
  case_stamp.resize(n);
  // Memoized linear evaluation corridors. Branching case expressions remain
  // ordinary until their expression-region proof can supply a complete view.
  for (std::uint32_t b = 0; b < n; ++b) {
    if (state[b]) continue;
    std::size_t size = 0;
    auto at = b;
    while (!state[at]) {
      state[at] = 1;
      work[size++] = at;
      if (tests[at] || g.blocks[at].edge_count != 1) break;
      const auto next = g.edges[g.blocks[at].first_edge.value].target.value;
      if (state[next] == 1) break;
      at = next;
    }
    const auto end = tests[at] ? std::optional{at} :
        state[at] == 2 ? corridors[at].endpoint : std::nullopt;
    while (size) {
      const auto x = work[--size];
      auto& corridor = corridors[x];
      corridor.endpoint = end;
      const auto& block = g.blocks[x];
      if (block.edge_count == 1) {
        const auto& next = corridors[g.edges[block.first_edge.value].target.value];
        corridor.destination = inert[x] ? next.destination : std::optional{x};
        corridor.private_end = corridor.incoming == 1 ? next.private_end : std::optional{x};
      } else {
        corridor.destination = x;
        corridor.private_end = x;
      }
      state[x] = 2;
    }
  }
  // Corridor traversal is finished. Reuse its byte column to mark
  // children. Keep each proven link once even when block ids are permuted.
  auto& has_parent = state;
  has_parent.assign(n, 0);
  for (const auto b : tests.Blocks()) {
    auto& test = *tests[b];
    const auto next = corridors[g.edges[test.miss.value].target.value].endpoint;
    if (!next || !edge_dominates(test.miss, {*next})) continue;
    const auto& successor = *tests[*next];
    if (successor.separate_prelude) continue;
    for (unsigned i = 0; i < test.operands.size(); ++i)
      if (const auto* v = std::get_if<ValueId>(&test.operands[i]); v && successor.Observes(*v))
        test.shared_operands |= 1U << i;
    if (!test.shared_operands) continue;
    test.successor = next;
    has_parent[*next] = 1;
    roots.push_back(b);
  }
  std::erase_if(roots, [&](auto b) { return has_parent[b] != 0; });
  Require(!roots.empty());
  // Adjacent equality tests need not share one selector transitively:
  // x === 1, x === y, y === 2, y === 3. Partition each miss chain before
  // claiming blocks. A rejected prefix must not suppress a disjoint
  // dispatch on the first unconsumed test. Retain both orientations of
  // an ambiguous pair until a later comparison distinguishes them.
  for (std::size_t i = 0; i < roots.size(); ++i) {
    auto& head = *tests[roots[i]];
    auto at = *head.successor;
    while (const auto next = tests[at]->successor) {
      const auto& child = *tests[*next];
      auto mask = head.shared_operands;
      for (unsigned k = 0; k < head.operands.size(); ++k)
        if ((mask & (1U << k)) && !child.Observes(std::get<ValueId>(head.operands[k])))
          mask &= ~(1U << k);
      if (!mask) {
        tests[at]->successor.reset();
        if (child.successor) roots.push_back(*next);
        break;
      }
      head.shared_operands = mask;
      at = *next;
    }
  }
  DominatorTree standalone_post;
  const auto& post = *CheckedDominance(
      MethodAnalysisContext::NormalPostdominators(g, standalone_post));
  std::sort(roots.begin(), roots.end(), [&](auto a, auto b) {
    return dom.nodes[a].begin < dom.nodes[b].begin;
  });
  // A real postdominator alone says nothing about paths that can
  // spin forever. On the backedge-free DAG, mark each sink, backedge
  // source and divergent fork with itself. Otherwise inherit the
  // common endpoint. A nontrivial endpoint is reached on every path
  // before any backedge. Compute once, only for a disputed suffix.
  bool endpoints_ready = false;
  const auto closes_before_backedge = [&](std::uint32_t header, BlockId join) {
    if (forest.loops.empty()) return true;
    if (!endpoints_ready) {
      for (auto it = forest.forward_order.rbegin(); it != forest.forward_order.rend(); ++it) {
        const auto id = it->value;
        const auto& block = g.blocks[id];
        auto end = id;
        for (std::uint32_t k = 0; k < block.edge_count; ++k) {
          const auto edge = block.first_edge.value + k;
          if (forest.backedges[edge]) {
            end = id;
            break;
          }
          const auto child = *corridors[g.edges[edge].target.value].endpoint;
          if (k && child != end) {
            end = id;
            break;
          }
          end = child;
        }
        corridors[id].endpoint = end;
      }
      endpoints_ready = true;
    }
    const auto end = *corridors[header].endpoint;
    return end != header && post.Dominates({end},join);
  };
  const auto corridor_at = [&](EdgeId edge) -> const DispatchCorridor& {
    return corridors[g.edges[edge.value].target.value];
  };
  // A discriminant can itself carry a pending method reference. Moving
  // its tests into case labels hides the guard from optional-call recovery,
  // even for a discarded invocation with no value join. Index each value
  // once across disjoint dispatch candidates using the call planner's origin.
  std::vector<bool> member_callees;
  const auto pending_callee = [&](ValueId value) {
    if (member_callees.empty()) {
      member_callees.resize(g.values.size());
      for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
        if (const auto read = MemberProperty(g, OpId{i}))
          member_callees[g.ops[read->value].result->value] = true;
      }
    }
    return member_callees[value.value];
  };
  bool uses_indexed = false;
  const auto has_selection_use = [&](std::uint32_t root, WorkBlockId join) {
    if (!uses_indexed) {
      IndexJoinUses(g, dom, corridors);
      uses_indexed = true;
    }
    const auto& corridor = corridors[join.value];
    if (corridor.join_use == JoinUse::kPredicate) return true;
    const auto pending = corridor.pending_read;
    if (!pending) return false;
    const auto& read = g.ops[pending->value];
    return read.block.value == root ?
        read.order < g.ops[tests[root]->branch.value].order :
        dom.Dominates({read.block.value}, {root});
  };
  View v;
  v.proof.seed = seed;
  v.proof.blocks.resize(n);
  v.proof.regions.reserve(roots.size());
  v.proof.clauses.reserve(tests.Blocks().size());
  v.proof.ports.resize(g.edges.size());
  std::size_t port_count = 0;
  // The child bitmap is dead. A retired vertex belongs to a withdrawn
  // walk, never to a published owner. Disjoint leaf dispatches can
  // reclaim such vertices without replaying every enclosing candidate.
  constexpr std::uint8_t retired = 2;
  // Only multi-frontier regions need the inverse of the forest's DAG order.
  // Reuse the queue and its membership stamps across disjoint switches.
  std::vector<std::uint32_t> rank, queued, frontier;
  std::vector<WorkBlockId> keyed_conflicts;
  std::vector<KeyedBody> keyed_bodies;
  for (std::size_t index = 0; index < roots.size(); ++index) {
    const auto root = roots[index];
    if (v.proof.blocks[root]) continue;
    const auto& head = *tests[root];
    Require(head.shared_operands && head.successor);
    const auto disc = std::get<ValueId>(head.operands[(head.shared_operands & 1U) ? 0 : 1]);
    const auto follow = post.nodes[root].parent;
    // A common loop break may postdominate the dispatch even though
    // some paths execute another iteration before reaching it. Keep
    // this completion separate from the normal switch continuation.
    const auto scope = forest.owners[root];
    const auto normal_landing = [&](std::uint32_t id) {
      return NormalLanding(forest.loops,scope,forest.owners[id],id);
    };
    const auto outside_loop = [&](std::uint32_t target) {
      return scope && forest.owners[target] == forest.loops[scope->value].parent &&
             corridors[target].incoming > 1 && !dom.Dominates({target},{root});
    };
    std::optional<WorkBlockId> enclosing_exit;
    // A branch outside the dispatch may bypass it altogether. Its
    // common postdominator belongs to enclosing control, never to an
    // individual case. Only a forward, same-activation join qualifies.
    bool outer_join = follow && follow->value < n &&
        !dom.Dominates({root}, *follow) && !dom.Dominates(*follow, {root}) &&
        forest.owners[root] == forest.owners[follow->value] &&
        closes_before_backedge(root, *follow);
    std::optional<WorkBlockId> exit =
        follow && follow->value < n && !outside_loop(follow->value) &&
        (outer_join || dom.Dominates({root}, *follow))
            ? std::optional<WorkBlockId>{{follow->value}}
            : std::nullopt;
    // A dispatch can dominate a whole sequence of later switches.
    // Its real follow is exclusive: none of D(follow) belongs to a
    // case. Check for roots on *both* sides of that subtree in preorder.
    // Only withdrawn walks need the more precise interval test.
    const auto next_root = roots.begin() + index + 1;
    const auto independent = [&] {
      if (next_root == roots.end() || !dom.Dominates({root},{*next_root})) return true;
      if (state[root] != retired || !exit || outer_join ||
          dom.nodes[exit->value].parent != BlockId{root}) return false;
      const ControlRegionInterval area(dom.nodes[root],dom.nodes[exit->value]);
      if (area.Contains(dom.nodes[*next_root].begin) ||
          !closes_before_backedge(root,BlockId{exit->value})) return false;
      if (area.resume == area.end) return true;
      const auto after = std::lower_bound(next_root,roots.end(),area.resume,
          [&](auto id, auto position) { return dom.nodes[id].begin < position; });
      return after == roots.end() || !area.Contains(dom.nodes[*after].begin);
    };
    const bool reclaim = independent();
    if (state[root] == retired && !reclaim) continue;
    const auto unavailable = [&](std::uint32_t id) {
      return v.proof.blocks[id] || (!reclaim && state[id] == retired);
    };
    const bool owns_conflict = seed.control.node.origin == ControlOriginKind::kBlock &&
        seed.control.node.source < n &&
        dom.Dominates({root}, {seed.control.node.source}) &&
        (!exit || !dom.Dominates({exit->value}, {seed.control.node.source}));
    // Keep selections that contribute to a later predicate or saved member
    // Reference in ordinary control. Conflict ownership does not
    // authorize losing a pending optional-call receiver.
    if (pending_callee(disc)) continue;
    // All disputed landings of this dispatch share the same match
    // prefix. Advance only over proved links. If two destinations differ,
    // both private corridors must end at the queried join. Remember that
    // constraint even when the next query starts beyond those matches.
    const Test* checked = &head;
    bool distinct_arms = false;
    const auto selection_join = [&](WorkBlockId join) {
      if (owns_conflict || corridors[join.value].join_use == JoinUse::kNone) return false;
      const auto& first_arm = corridor_at(head.match);
      const auto arm = first_arm.destination;
      if (!arm || *arm == join.value || !dom.Dominates({root}, {*arm})) return false;
      if (distinct_arms && first_arm.private_end != join.value) return false;
      while (checked->successor) {
        const auto* next = tests[*checked->successor];
        const auto& other = corridor_at(next->match);
        if (other.destination != arm) {
          distinct_arms = true;
          if (first_arm.private_end != join.value || other.private_end != join.value) return false;
        }
        checked = next;
      }
      // The last miss may enter a nested selection. Its postdominance
      // and the downstream use are specific to this landing.
      if (corridor_at(checked->miss).private_end != join.value) {
        const auto entry = g.edges[checked->miss.value].target;
        if (!edge_dominates(checked->miss, {entry.value}) ||
            !post.Dominates({join.value}, {entry.value})) return false;
      }
      return has_selection_use(root, join);
    };
    if (exit && selection_join(*exit)) continue;
    const auto external_boundary = [&](std::uint32_t id) {
      return forest.owners[id] == scope && !dom.Dominates({root},{id}) &&
             !dom.Dominates({id},{root});
    };
    const auto region = static_cast<std::uint32_t>(v.proof.regions.size()),
               first = static_cast<std::uint32_t>(v.proof.clauses.size());
    // Append disjoint ownership runs to the existing traversal buffer.
    // The prefix is an undo log until every continuation has an owner.
    std::size_t claimed = 0;
    const auto claim = [&](std::uint32_t id, std::optional<std::uint32_t> clause) {
      Require(claimed < work.size() && !unavailable(id));
      work[claimed++] = id;
      v.proof.blocks[id] = SwitchBlockOwner{region, clause};
    };
    auto at = root;
    while (true) {
      Require(tests[at] && !v.proof.blocks[at]);
      const auto& t = *tests[at];
      const bool left = std::get_if<ValueId>(&t.operands[0]) &&
                        std::get<ValueId>(t.operands[0]) == disc;
      Require(left || (std::get_if<ValueId>(&t.operands[1]) &&
                       std::get<ValueId>(t.operands[1]) == disc));
      Require(v.proof.clauses.size() < n);
      dispatch_clause[at] = static_cast<std::uint32_t>(v.proof.clauses.size());
      v.proof.clauses.push_back({
          SwitchTest{
              {at}, t.branch, t.comparison, disc, t.match, t.miss, left},
          g.edges[t.match.value].target});
      claim(at, {});
      auto miss = g.edges[t.miss.value].target.value;
      const auto candidate = t.successor;
      if (!candidate) {
        // Only private inert blocks belong to dispatch. A shared jump
        // can itself be a matched entry or the normal continuation.
        // Claim as we walk so a cycle fails the same ownership check.
        while ((!exit || miss != exit->value) && inert[miss] &&
               corridors[miss].incoming == 1) {
          claim(miss, {});
          miss = g.edges[g.blocks[miss].first_edge.value].target.value;
        }
        // Abrupt arms can leave only a virtual postdominator. The first
        // physical boundary of a private default outranks a lexical stop
        // reported by an unrelated collision. Unlike the inert prefix,
        // the straight-line actions up to that boundary are NOT claimed
        // here: the default retains their effects and edge programs.
        // An inferred outer cut would absorb all dominated dispatches
        // into its case roots. Prefer independently proved inner layouts
        // when the projection cannot represent nested switches.
        if (reclaim && !exit && (!follow || follow->value >= n)) {
          auto end = corridors[miss].private_end;
          // A private default may contain a sequence of diamonds. Skip
          // their private joins on the postdominator chain, never the
          // first non-private boundary. No paths or predicates are copied.
          // The subsequent body walk still checks every physical ingress.
          if (end && dom.Dominates({miss},{*end}) &&
              edge_dominates(t.miss,{miss}) && forest.owners[miss] == scope) {
            auto join = post.nodes[*end].parent;
            while (join && join->value < n && dom.Dominates({miss},*join))
              join = post.nodes[join->value].parent;
            if (join && join->value < n && external_boundary(join->value) &&
                closes_before_backedge(miss,*join))
              end = join->value;
          }
          if (end && corridors[*end].incoming > 1 && external_boundary(*end) &&
              !v.proof.blocks[*end] && !selection_join(WorkBlockId{*end})) {
            exit = WorkBlockId{*end};
            outer_join = true;
          }
        }
        // An external stop cannot occur inside a private, single-input
        // miss prefix. Consult it last and never use it to justify lifts.
        if (!exit && owns_conflict) {
          const auto stop = seed.control.current.stop;
          if (stop && stop->origin == ControlOriginKind::kBlock && stop->source < n &&
              external_boundary(stop->source))
            exit = WorkBlockId{stop->source};
        }
        if (!exit || miss != exit->value) {
          // A default owns a non-test block. No other region can own it.
          Require(v.proof.clauses.size() < n);
          v.proof.clauses.push_back({{}, WorkBlockId{miss}});
        }
        break;
      }
      while (miss != *candidate) {
        claim(miss, {});
        miss = g.edges[g.blocks[miss].first_edge.value].target.value;
      }
      at = *candidate;
    }
    auto count = static_cast<std::uint32_t>(v.proof.clauses.size() - first);
    Require(count >= 2);
    // A miss can enter the common suffix directly. Leave it as a
    // default until the other bodies establish whether it can be
    // represented by ordinary fall-through.
    std::optional<std::uint32_t> miss_body, miss_predecessor;
    keyed_conflicts.clear();
    // Validate all body entries before walking any of them. Otherwise
    // a late side entry retires independent dispatches already visited
    // in earlier arms, even though their own boundaries are closed.
    bool withdraw = false;
    bool crosses_to_key = false;
    // Empty labels share an entry. The last label alone owns that body.
    for (std::uint32_t c = first; c < first + count; ++c) {
      auto& clause = v.proof.clauses[c];
      if (clause.test && clause.body == exit) {
        clause.body.reset();
        continue;
      }
      const auto b = clause.body->value;
      // A rejected candidate releases its region number, not its root.
      if (unavailable(b) || !dom.Dominates({root},{b})) {
        withdraw = true;
        break;
      }
      if (case_stamp[b] == root + 1) {
        if (clause.test && dispatch_clause[b]+1 != c) keyed_conflicts.push_back({b});
        v.proof.clauses[dispatch_clause[b]].body.reset();
      } else if (!clause.test && !exit)
        miss_body = b;
      dispatch_clause[b] = c;
      case_stamp[b] = root + 1;
    }
    // A suffix of the comparisons may close over a private join
    // before the switch follow. A join without a case key cannot be
    // entered by two different clauses. Keep the entire SESE suffix
    // in default instead, including evaluation on the incoming miss.
    // Keep the dispatch boundary separate from the body claims. An
    // earlier case may establish the normal follow during discovery.
    const auto dispatch_end = claimed;
    const auto reduce_suffix = [&](std::uint32_t c) {
      const auto header = v.proof.clauses[c].test->block.value;
      const auto join = post.nodes[header].parent;
      if (!join || join->value >= n || join == follow ||
          (exit && join->value == exit->value) ||
          (!queued.empty() && queued[join->value] == root+1) ||
          dom.nodes[join->value].parent != BlockId{header} ||
          case_stamp[join->value] == root + 1 || v.proof.blocks[join->value] ||
          forest.owners[root] != forest.owners[header] ||
          forest.owners[header] != forest.owners[join->value] ||
          !closes_before_backedge(header, *join)) return;
      const auto miss = v.proof.clauses[c-1].test->miss;
      const auto entry = g.edges[miss.value].target;
      // Preserve all earlier claims. Compact the log at most once:
      // after this reduction the current clause is the final default.
      auto keep = dispatch_end;
      while (keep && work[keep-1] != entry.value) --keep;
      Require(keep != 0);
      --keep;
      for (auto i = keep; i < dispatch_end; ++i) v.proof.blocks[work[i]].reset();
      for (auto i = dispatch_end; i < claimed; ++i) work[keep++] = work[i];
      claimed = keep;
      for (auto k = c; k < first + count; ++k)
        if (const auto body = v.proof.clauses[k].body) case_stamp[body->value] = 0;
      v.proof.clauses.resize(c);
      v.proof.clauses.push_back({{}, entry});
      case_stamp[entry.value] = root + 1;
      dispatch_clause[entry.value] = c;
      count = c - first + 1;
      miss_body.reset();
    };
    // Cut only at a real ownership change. Each case and each shared
    // tail owns its dominated interior up to the next such frontier.
    const bool discover = !exit;
    bool terminal_scope = false, mixed = false, loop_entry = false;
    std::vector<WorkBlockId> tails;
    frontier.clear();
    // An abrupt suffix cannot supply a normal follow. Drain its DAG
    // first so it never displaces the last normal landing. Closure
    // below proves that no suffix edge returns to normal control.
    const auto later = [&](auto a, auto b) {
      if (scope) {
        const bool normal_a = normal_landing(a);
        const bool normal_b = normal_landing(b);
        if (normal_a != normal_b) return normal_a;
      }
      return rank[a] > rank[b];
    };
    const auto enqueue = [&](std::uint32_t id) {
      if (rank.empty()) {
        rank.resize(n);
        queued.resize(n);
        for (std::uint32_t i = 0; i < n; ++i) rank[forest.forward_order[i].value] = i;
      }
      if (queued[id] == root+1) return;
      queued[id] = root+1;
      frontier.push_back(id);
      std::push_heap(frontier.begin(),frontier.end(),later);
    };
    const auto claim_follow = [&](std::uint32_t target, std::optional<LoopId> source) {
      const auto destination = forest.owners[target];
      const bool terminal = TerminalScope(forest,scope,destination);
      if (!normal_landing(target) && (!terminal || source != destination ||
          enclosing_exit == WorkBlockId{target})) {
        withdraw = true;
        return;
      }
      if (!queued.empty() && queued[target] == root+1) return;
      if (!dom.Dominates({root},{target}) || v.proof.blocks[target] ||
          target == root || selection_join(WorkBlockId{target})) {
        withdraw = true;
        return;
      }
      if (terminal) {
        enqueue(target);
        return;
      }
      if (!exit && frontier.empty()) {
        exit = WorkBlockId{target};
        return;
      }
      // A proved outer join stays fixed while local tails are queued.
      // A diagnostic stop alone cannot authorize the same projection.
      if (!outer_join && exit && (!dom.Dominates({root},{exit->value}) ||
                   !normal_landing(exit->value))) {
        withdraw = true;
        return;
      }
      if (discover && exit && miss_body != exit->value) {
        enqueue(exit->value);
        exit.reset();
      }
      if (miss_body == target) {
        // The final unaliased default also has a direct miss. Keep
        // that target outside and prove all other tails precede it.
        if (exit) withdraw = true;
        else exit = WorkBlockId{target};
      } else enqueue(target);
    };
    const auto walk = [&](WorkBlockId body, SwitchBlockOwner owner) {
      auto read = claimed;
      const auto activation = forest.owners[body.value];
      if (activation != scope && !TerminalScope(forest,scope,activation)) {
        // Never start a case in a loop interior or skip an enclosing
        // activation. Reject only the current candidate.
        if (!normal_landing(body.value)) {
          withdraw = true;
          return;
        }
        loop_entry = true;
      }
      const auto take = [&](std::uint32_t id) {
        if (!dom.Dominates({root},{id}) || unavailable(id)) {
          withdraw = true;
          return;
        }
        terminal_scope |= TerminalScope(forest,scope,forest.owners[id]);
        claim(id,owner.clause);
        v.proof.blocks[id]->tail = owner.tail;
      };
      take(body.value);
      while (read < claimed && !withdraw) {
        const auto b = work[read++];
        const auto& block = g.blocks[b];
        for (std::uint8_t e = 0; e < block.edge_count && !withdraw; ++e) {
          const auto edge = block.first_edge.value + e;
          const auto target = g.edges[edge].target.value;
          if (exit && target == exit->value) continue;
          if (EnclosingContinue(forest,dom,root,edge)) continue;
          if (outside_loop(target) && forest.owners[b] != forest.owners[target] &&
              !dom.Dominates({body.value},{target})) {
            // The loop planner checks the actual exit owner. Do not
            // manufacture a switch port or cut any of the incoming arcs.
            if (case_stamp[target] != root+1) {
              if ((!queued.empty() && queued[target] == root+1) ||
                  (enclosing_exit && enclosing_exit->value != target)) withdraw = true;
              else enclosing_exit = WorkBlockId{target};
              continue;
            }
            // A case that only returns or throws is outside the natural
            // loop too. Preserve its keyed entrance and require the full
            // terminal closure and case-order proofs below.
            crosses_to_key = true;
          }
          // A lifted keyed body can itself start with a loop. Its own
          // backedge never forms a new case-order dependency.
          if (forest.backedges[edge] && v.proof.blocks[target] == owner) continue;
          if (case_stamp[target] == root + 1) {
            const auto destination = dispatch_clause[target];
            if (owner.tail) {
              if (forest.backedges[edge]) {
                withdraw = true;
                break;
              }
              mixed = true;
              keyed_conflicts.push_back({target});
              continue;
            }
            const auto c = *owner.clause;
            if (destination < c && v.proof.clauses[c].test && v.proof.clauses[destination].test) {
              // A default can move to its successor. A keyed source
              // cannot move before another test to obtain fall-through.
              keyed_conflicts.push_back({target});
            } else if (destination > c+1 && v.proof.clauses[destination].test) {
              // A run of adjacent empty labels already selects this body.
              const auto& next = v.proof.clauses[c+1];
              if (next.test && g.edges[next.test->match.value].target.value != target)
                keyed_conflicts.push_back({target});
            }
            if (!v.proof.clauses[destination].test && body.value != target) {
              // A default can follow one predecessor in source. When
              // several clauses enter it, prefer a real follow if
              // available, otherwise schedule the default as a tail.
              if (miss_predecessor && miss_predecessor != owner.clause) {
                if (miss_body == target) claim_follow(target,forest.owners[b]);
                else keyed_conflicts.push_back({target});
              }
              miss_predecessor = owner.clause;
            }
            continue;
          }
          if (corridors[target].incoming > 1 && !dom.Dominates({body.value},{target})) {
            claim_follow(target,forest.owners[b]);
            continue;
          }
          if (v.proof.blocks[target]) {
            if (*v.proof.blocks[target] != owner) withdraw = true;
            continue;
          }
          take(target);
        }
      }
    };
    for (std::uint32_t c = first; !withdraw && c < first + count; ++c) {
      // An abrupt default may hide the switch follow from the root's
      // postdominator tree. Only a frontier proved by earlier bodies
      // can substitute for it. Never use an inferred conflict stop,
      // redirect an earlier fall-through or consume a promoted default.
      // On the second distinct landing, claim_follow moves the first
      // into the queue. Its evidence survives until all cases are owned.
      const bool prior_landing = discover && !miss_predecessor &&
          (exit ? miss_body != exit->value : !frontier.empty());
      if (c >= first + 2 && c + 1 < first + count && !v.proof.clauses.back().test &&
          (prior_landing || (exit && follow && exit->value == follow->value)))
        reduce_suffix(c);
      const auto body = v.proof.clauses[c].body;
      if (!body) continue;
      // With abrupt cases there may be no common postdominator.
      // A direct miss can still name the normal continuation of
      // pending tails. A single tentative landing can also precede
      // the miss when no case has already claimed direct fall-through.
      if (discover && !v.proof.clauses[c].test && miss_body == body->value &&
          ((!exit && !frontier.empty()) || (exit && exit != body && !miss_predecessor)) &&
          corridors[body->value].incoming > 1 &&
          normal_landing(body->value) && dom.Dominates({root},{body->value}) &&
          !selection_join(*body) && !v.proof.blocks[body->value])
        claim_follow(body->value,scope);
      if (exit == body) {
        // Only an unaliased final default can be promoted after test
        // indexing. Match labels and edge programs remain untouched.
        Require(!v.proof.clauses[c].test && c + 1 == first + count &&
                miss_body == body->value);
        v.proof.clauses.pop_back();
        --count;
        break;
      }
      walk(*body,{region,c});
    }
    bool check_ingress = false;
    while (!frontier.empty() && !withdraw) {
      std::pop_heap(frontier.begin(),frontier.end(),later);
      const auto id = frontier.back();
      frontier.pop_back();
      const bool normal = normal_landing(id);
      if (normal && !exit && frontier.empty()) {
        exit = WorkBlockId{id};
        break;
      }
      // Independent terminal arms can follow the normal exit in any
      // topological order. Only a real edge back into the region matters.
      if (normal && exit && rank[id] >= rank[exit->value]) check_ingress = true;
      const auto ordinal = static_cast<std::uint32_t>(tails.size());
      tails.push_back({id});
      walk({id},{region,{},ordinal});
    }
    const auto owned = std::span(work).first(claimed);
    if (check_ingress && !withdraw) {
      // Each interior edge is a distinct member of the incoming census.
      // Equality therefore excludes every side entrance, including a
      // path from the follow. The dispatch root is the sole legal entry.
      std::uint64_t incoming = 0, internal = 0;
      for (const auto id : owned) {
        if (id != root) incoming += corridors[id].incoming;
        const auto& block = g.blocks[id];
        for (std::uint32_t i = 0; i < block.edge_count; ++i) {
          const auto target = g.edges[block.first_edge.value+i].target.value;
          const auto& owner = v.proof.blocks[target];
          if (target != root && owner && owner->region == region) ++internal;
        }
      }
      if (internal != incoming) withdraw = true;
    }
    const bool needs_closure = loop_entry || crosses_to_key || terminal_scope || enclosing_exit || !tails.empty() || !keyed_conflicts.empty();
    const bool closed = !withdraw && (!needs_closure ||
        ClosedBodyLoops(g,forest,dom,v.proof,root,exit,enclosing_exit,tails,owned));
    if ((loop_entry || crosses_to_key || !tails.empty() || enclosing_exit) && !closed) withdraw = true;
    // The continuation may be owned by surrounding control or start another
    // switch, but it cannot belong to the tests or bodies being emitted here.
    Require(withdraw || !exit || !v.proof.blocks[exit->value] ||
            v.proof.blocks[exit->value]->region != region);
    // A forward join reached outside the switch belongs to the surrounding
    // region. Expose its normal completion to the same control planner that
    // assigns the surrounding arms and their continuation.
    const bool shared_follow = exit && !dom.Dominates({root}, {exit->value}) &&
        !dom.Dominates({exit->value}, {root}) && forest.owners[root] == forest.owners[exit->value];
    SwitchRegion candidate{{root},exit,disc,first,count,shared_follow,std::move(tails)};
    candidate.enclosing_exit = enclosing_exit;
    // A diagnostic outer stop cannot prove that all lifted case
    // actions stay inside the branch. A real outer join can.
    const bool can_lift = closed && (!shared_follow || outer_join);
    if (can_lift) {
      bool lifted = false;
      std::optional<WorkBlockId> lifted_miss;
      if (!keyed_conflicts.empty()) {
        const auto original_default = v.proof.clauses.back().body;
        lifted = LiftKeyedContinuations(g,forest,dom,v.proof,candidate,
            owned,keyed_conflicts,mixed,frontier,keyed_bodies);
        if (mixed && !lifted) withdraw = true;
        if (candidate.clause_count < count) lifted_miss = original_default;
      }
      if (lifted || keyed_conflicts.empty())
        PreferNativeBreak(g,v.proof,candidate,owned,frontier,lifted,lifted_miss,corridors);
    } else if (mixed) withdraw = true;
    if (withdraw) {
      // A side entry or unproved activation boundary invalidates just
      // this region. Restore ordinary planning before port discovery.
      // No committed region or clause number changes.
      while (claimed) {
        const auto id = work[--claimed];
        v.proof.blocks[id].reset();
        state[id] = retired;
      }
      v.proof.clauses.resize(first);
      continue;
    }
    corridors[root].terminal_scope = terminal_scope && closed;
    v.proof.regions.push_back(std::move(candidate));
  }
  Require(!v.proof.regions.empty());
  const auto clause_count = v.proof.clauses.size();
  // Per-entry ownership and all cross-case ports are checked against the
  // ORIGINAL edges. No PC/body ordering or opcode-template permission.
  std::vector<std::optional<std::uint32_t>> next_clause;
  next_clause.resize(clause_count);
  for (std::uint32_t e = 0; e < g.edges.size(); ++e) {
    const auto& edge = g.edges[e];
    const auto from = v.proof.blocks[edge.source.value],
               to = v.proof.blocks[edge.target.value];
    if (!from) {
      Require(!to || (to->Dispatch() &&
                      v.proof.regions[to->region].entry == edge.target));
      continue;
    }
    if (from->Dispatch()) {
      if (to && to->region == from->region && to->Dispatch()) continue;
      bool match = false;
      auto& region = v.proof.regions[from->region];
      std::uint32_t c = region.first_clause;
      // O(1) test lookup by source branch; default is the final miss target.
      if (tests[edge.source.value] &&
          tests[edge.source.value]->match.value == e) {
        match = true;
        c = dispatch_clause[edge.source.value];
        Require(c >= region.first_clause && c - region.first_clause < region.clause_count &&
                v.proof.clauses[c].test && v.proof.clauses[c].test->match.value == e);
        if (region.follow == edge.target || (to && to->region == from->region && to->tail)) {
          Require(region.follow == edge.target || region.tails[*to->tail] == edge.target);
          auto& clause = v.proof.clauses[c];
          Require(!clause.body && !clause.entry_break);
          clause.entry_break = SwitchPort{static_cast<std::uint32_t>(port_count)};
          v.proof.ports[port_count++] = {from->region, c, {e}, SwitchPortKind::kMatchBreak};
          continue;
        }
      } else if (to && to->region == from->region && to->clause)
        c = *to->clause;
      else {
        const auto landing = v.proof.LandingOrdinal(from->region,edge.target);
        Require(landing.has_value());
        // A miss to the first tail is the natural switch successor.
        // Keep any miss-edge copies on the predicate in that case.
        if (*landing != 0) {
          Require(!region.miss_break);
          region.miss_break = SwitchPort{static_cast<std::uint32_t>(port_count)};
          v.proof.ports[port_count++] = {from->region,SwitchPortEvidence::kNoClause,{e},SwitchPortKind::kMissBreak};
          continue;
        }
      }
      v.proof.ports[port_count++] = {
          from->region,
          c,
          {e},
          match || (to && to->region == from->region && to->clause)
              ? SwitchPortKind::kMatch
              : SwitchPortKind::kMiss};
    } else {
      if (to == from) continue;
      const auto& r = v.proof.regions[from->region];
      if (r.enclosing_exit == edge.target) {
        // The enclosing continuation may start a later dispatch but
        // cannot enter its comparisons or an already claimed case.
        Require(!to || (to->Dispatch() && v.proof.regions[to->region].entry == edge.target));
        continue;
      }
      if (EnclosingContinue(forest,dom,r.entry.value,e)) continue;
      const bool tail = to && to->region == from->region && to->tail;
      if (r.follow == edge.target || tail) {
        const auto ordinal = tail ? *to->tail : r.tails.size();
        Require(!tail || r.tails[ordinal] == edge.target);
        Require(!from->tail || *from->tail < ordinal);
        // Only a tail can flow implicitly into the next tail. Case
        // fallthrough still has to satisfy the ordered clause proof.
        const bool adjacent = from->tail && *from->tail + 1 == ordinal;
        v.proof.ports[port_count++] = {
            from->region, from->clause.value_or(SwitchPortEvidence::kNoClause), {e},
            adjacent ? SwitchPortKind::kFallThrough : SwitchPortKind::kBreak};
      } else {
        Require(from->clause && to && to->region == from->region && to->clause &&
                v.proof.clauses[*to->clause].body == edge.target);
        auto& next = next_clause[*from->clause];
        // More than one physical fall-through destination cannot be
        // expressed by this case. Other regions can still be structured.
        next = next && *next != *to->clause ? kRejected : *to->clause;
        v.proof.ports[port_count++] = {
            from->region, *from->clause, {e}, SwitchPortKind::kFallThrough};
      }
    }
  }
  v.proof.ports.resize(port_count);
  SelectLayouts(g, v.proof, next_clause, work, case_stamp);
  port_count = v.proof.ports.size();
  // The default insertion and clause remapping are now final. Only
  // adjacent empty labels may share a transfer. Keep a distinct match
  // port for each key so that the edge programs are never shared.
  for (auto& region : v.proof.regions) {
    region.first_wrapper = v.proof.wrapper_count;
    v.proof.wrapper_count += static_cast<std::uint32_t>(region.tails.size());
    const auto end = region.first_clause + region.clause_count;
    for (auto c = region.first_clause+1; c < end; ++c) {
      auto& previous = v.proof.clauses[c-1];
      const auto& current = v.proof.clauses[c];
      if (!previous.entry_break || !current.entry_break) continue;
      auto& left = v.proof.ports[previous.entry_break->port];
      auto& right = v.proof.ports[current.entry_break->port];
      if (g.edges[left.edge.value].target != g.edges[right.edge.value].target) continue;
      left.kind = SwitchPortKind::kMatch;
      previous.entry_break.reset();
      right.kind = SwitchPortKind::kGroupBreak;
    }
  }
  const auto joins_outer = [&](const SwitchPortEvidence& port) {
    return v.proof.regions[port.region].shared_follow &&
        (port.kind == SwitchPortKind::kMatch || port.kind == SwitchPortKind::kMiss ||
         port.kind == SwitchPortKind::kMatchBreak || port.kind == SwitchPortKind::kGroupBreak ||
         port.kind == SwitchPortKind::kMissBreak);
  };
  std::size_t continuation_count = 0;
  // The last case may end at the first shared tail. With no tails a
  // nested loop can simply break to the end of the switch instead of
  // breaking a labelled switch. An explicit miss or a phi program on
  // the direct miss would put another executable clause in its way.
  for (auto& port : v.proof.ports) {
    continuation_count += joins_outer(port);
    if (port.kind != SwitchPortKind::kBreak) continue;
    const auto& region = v.proof.regions[port.region];
    if (region.miss_break || port.clause != region.first_clause + region.clause_count-1) continue;
    const auto& edge = g.edges[port.edge.value];
    if (!region.tails.empty()) {
      if (edge.target == region.tails.front()) port.kind = SwitchPortKind::kFallThrough;
      continue;
    }
    const auto source = forest.owners[edge.source.value];
    const auto scope = forest.owners[region.entry.value];
    if (source && source != scope && !TerminalScope(forest,scope,source) &&
        region.follow == edge.target && corridors[edge.target.value].join_use == JoinUse::kNone)
      port.kind = SwitchPortKind::kFallThrough;
  }
  Require(n <= std::numeric_limits<std::uint32_t>::max() - port_count &&
          continuation_count <= std::numeric_limits<std::uint32_t>::max() - g.edges.size());
  v.nodes.resize(n + port_count);
  v.arcs.resize(g.edges.size() + continuation_count);
  const ControlGraphView normal(g);
  bool child_loop = false;
  v.loops.owners.resize(n + port_count);
  for (std::uint32_t b = 0; b < n; ++b) {
    v.nodes[b] = normal.Node({b});
    auto scope = forest.owners[b];
    if (const auto owner = v.proof.blocks[b]) {
      const auto entry = v.proof.regions[owner->region].entry;
      const auto dispatch_scope = forest.owners[entry.value];
      const bool terminal = corridors[entry.value].terminal_scope &&
          TerminalScope(forest,dispatch_scope,scope);
      if (b != entry.value && (owner->Dispatch() || terminal)) {
        // Dispatch executes inside the switch entry's lexical loop. A miss
        // leading only to a throw or return need not reach a natural backedge.
        // Cutting its case edge must not expose the dispatch port as a loop exit.
        Require(!scope || forest.loops[scope->value].header.value != b);
        scope = dispatch_scope;
      }
      child_loop |= !owner->Dispatch() && scope && scope != dispatch_scope;
    }
    v.loops.owners[b] = scope;
  }
  for (std::uint32_t e = 0; e < g.edges.size(); ++e) {
    v.arcs[e] = normal.Arc({e});
  }
  if (child_loop) PlaceBreakRegions(g,forest,v,corridors,state,work,case_stamp);
  // Each physical edge still owns its copies and its loop transfer.
  // Only the silent destination after the outermost exited loop is
  // shared. Reuse the two dead layout columns for loop and port IDs.
  // Only lexical loop records can change in the switch projection.
  if (discovery.shared) v.loops.loops = forest.loops;
  else v.loops.loops = std::move(discovery.local.loops);
  const auto& loops = v.loops.loops;
  std::fill_n(work.begin(),loops.size(),kRejected);
  std::fill_n(case_stamp.begin(),loops.size(),kRejected);
  const auto exited_loop = [&](LoopId inner, std::optional<LoopId> outer,
                               const SwitchBlockOwner& body) {
    auto at = inner.value;
    while (work[at] == kRejected) {
      const auto& loop = loops[at];
      Require(v.proof.blocks[loop.header.value] == body);
      if (loop.parent == outer) {
        work[at] = at;
        break;
      }
      Require(loop.parent.has_value());
      at = loop.parent->value;
    }
    const auto top = work[at];
    for (at = inner.value; work[at] == kRejected; at = loops[at].parent->value)
      work[at] = top;
    return top;
  };
  auto continuation = static_cast<std::uint32_t>(g.edges.size());
  std::uint32_t written = 0;
  for (std::uint32_t p = 0; p < port_count; ++p) {
    const auto port = v.proof.ports[p];
    auto& arc = v.arcs[port.edge.value];
    auto scope = v.loops.owners[arc.source.value];
    const auto& region = v.proof.regions[port.region];
    if (port.kind == SwitchPortKind::kFallThrough) {
      // A silent landing inside a loop would repeat the loop instead
      // of continuing into the adjacent body. Put the port outside so
      // loop planning must emit a break on the original edge first.
      const auto outer = v.loops.owners[region.entry.value];
      if (scope != outer) {
        Require(scope.has_value());
        const auto& body = *v.proof.blocks[arc.source.value];
        auto& first = case_stamp[exited_loop(*scope,outer,body)];
        if (first != kRejected) {
          const auto& prior = g.edges[v.proof.ports[first].edge.value];
          Require(prior.target == g.edges[port.edge.value].target &&
                  v.proof.blocks[prior.source.value] == body);
          arc.target = {n+first};
          continue;
        }
        first = written;
        scope = outer;
      }
    }
    if (written != p) {
      v.proof.ports[written] = port;
      BindPort(v.proof,port,written);
    }
    const auto id = n + written++;
    v.loops.owners[id] = scope;
    arc.target = {id};
    if (joins_outer(port)) {
      const auto follow = *v.proof.regions[port.region].follow;
      // Only the lexical control projection follows this arc. The native
      // switch and its case ports still own the actual runtime transitions.
      v.nodes[id] = {{continuation}, 1, ControlTermination::kNormal,
                     ControlCompletion::kOrdinary, ControlPrefixPlacement::kExcluded};
      v.arcs[continuation++] = {{id}, {follow.value}, FlowEdgeKind::kFallthrough, 0};
    } else {
      // A fall-through port has no emitted statement. Its enclosing arm
      // must reach the end of the case before control can enter the next
      // case. Do not structure it like a return or explicit break.
      const auto completion = port.kind == SwitchPortKind::kFallThrough
          ? ControlTermination::kNormal : ControlTermination::kAbrupt;
      v.nodes[id] = {{continuation}, 0, completion};
    }
  }
  v.proof.ports.resize(written);
  v.nodes.resize(n+written);
  v.loops.owners.resize(n+written);
  // Forest entries are selected by reachability once. An already reachable
  // follow is never emitted a second time as an independent root.
  auto& reached = state;
  reached.assign(v.nodes.size(), 0);
  work.resize(v.nodes.size());
  v.proof.entries.reserve(std::min<std::size_t>(
      n, 1 + v.proof.clauses.size() + v.proof.regions.size()));
  const auto enter = [&](std::uint32_t b, std::optional<LoopId> scope) {
    if (reached[b]) return;
    const auto owner = v.loops.owners[b];
    // A parent-scope completion retains its original entry. Only
    // entering a child needs a wrapper in the dispatch scope.
    if (scope && (!owner || owner == loops[scope->value].parent)) scope = owner;
    Require(NormalLanding(loops,scope,owner,b));
    v.proof.entries.push_back({{b}, scope});
    std::size_t size = 1;
    work[0] = b;
    reached[b] = owner == scope ? 1 : 2;
    while (size) {
      const auto x = work[--size];
      const auto& node = v.nodes[x];
      for (std::uint8_t e = 0; e < node.arc_count; ++e) {
        const auto to = v.arcs[node.first_arc.value + e].target.value;
        if (!reached[to]) {
          reached[to] = 1;
          work[size++] = to;
        }
      }
    }
  };
  enter(0,v.loops.owners[0]);
  for (const auto& r : v.proof.regions) {
    const auto scope = v.loops.owners[r.entry.value];
    for (std::uint32_t c = r.first_clause; c < r.first_clause + r.clause_count;
         ++c)
      if (v.proof.clauses[c].body) enter(v.proof.clauses[c].body->value,scope);
    for (auto tail : r.tails) enter(tail.value,scope);
    if (r.follow) enter(r.follow->value,scope);
  }
  for (std::uint32_t b = 0; b < reached.size(); ++b) {
    Require(reached[b]);
    if (reached[b] == 2) v.proof.loop_entries.emplace_back(WorkBlockId{b},*v.loops.owners[b]);
  }
  return v;
}
ControlGraphView Graph(const ValueProgram& g, const View& v) {
  return ControlGraphView(
      ControlProjection{g.revision, g.cfg_revision, v.nodes, v.arcs});
}
}  // namespace
ControlId SwitchBodyEntry(const ControlPlan& plan, WorkBlockId body) {
  const auto& entries = plan.switches->loop_entries;
  if (entries.empty()) return {body.value};
  const auto it = std::lower_bound(entries.begin(),entries.end(),body.value,
      [](const auto& row, auto b) { return row.first.value < b; });
  if (it == entries.end() || it->first != body) return {body.value};
  return plan.loops.at(it->second.value).wrapper;
}
ControlPlan BuildSwitchControl(const ValueProgram& g,
                               const ControlFailure& failure) {
  if (failure.kind != Error::kCrossEntry) throw failure;
  try {
    auto view = Derive(g, failure);
    ControlPlan plan;
    if (view.loops.loops.empty()) {
      std::vector<ControlId> roots;
      roots.resize(view.proof.entries.size());
      for (std::size_t i = 0; i < roots.size(); ++i)
        roots[i] = {view.proof.entries[i].node.value};
      plan = BuildControlSkeleton(Graph(g, view), roots);
    } else
      plan = BuildLoopControl(Graph(g, view), view.proof.entries,
                              std::move(view.loops));
    for (std::uint32_t p = 0; p < view.proof.ports.size(); ++p) {
      auto& node = plan.nodes[g.blocks.size() + p];
      node.synthetic = SwitchPort{p};
      node.block = g.edges[view.proof.ports[p].edge.value].source;
    }
    // The lexical completion arcs belong only to the control projection.
    plan.edges.resize(g.edges.size());
    plan.view = ControlViewKind::kNormal;
    plan.switches = std::make_shared<SwitchRegions>(std::move(view.proof));
    return plan;
  } catch (Error e) {
    if (e == Error::kResourceLimit || e == Error::kWorkLimit) throw;
    throw failure;
  }
}
void VerifySwitchControl(const ValueProgram& g, const ControlPlan& p) {
  Require(p.switches && p.forwarding.empty() && p.edges.size() == g.edges.size());
  auto view = Derive(g, p.switches->seed);
  const auto& a = *p.switches;
  const auto& b = view.proof;
  Require(a.wrapper_count == b.wrapper_count && a.regions == b.regions && a.clauses == b.clauses &&
          a.ports == b.ports && a.blocks == b.blocks &&
          a.entries.size() == b.entries.size() && a.loop_entries == b.loop_entries);
  for (const auto& [header,loop] : a.loop_entries)
    Require(loop.value < p.loops.size() && p.loops[loop.value].header == header &&
            p.loops[loop.value].parent == view.loops.loops[loop.value].parent);
  for (std::size_t i = 0; i < a.entries.size(); ++i)
    Require(a.entries[i].node == b.entries[i].node &&
            a.entries[i].scope == b.entries[i].scope);
  for (const auto& region : a.regions) {
    if (!region.enclosing_exit) continue;
    const auto owner = view.loops.owners[region.entry.value];
    Require(owner && owner->value < p.loops.size() &&
            p.loops[owner->value].header.value == view.loops.loops[owner->value].header.value &&
            p.loops[owner->value].exit == region.enclosing_exit);
  }
  ControlPlan shadow;
  shadow.nodes.resize(p.nodes.size());
  shadow.edges.resize(view.arcs.size());
  shadow.loops.resize(p.loops.size());
  shadow.view = ControlViewKind::kProjection;
  shadow.revision = p.revision;
  shadow.cfg_revision = p.cfg_revision;
  shadow.entry = p.entry;
  std::copy(p.nodes.begin(), p.nodes.end(), shadow.nodes.begin());
  std::copy(p.edges.begin(), p.edges.end(), shadow.edges.begin());
  std::copy(p.loops.begin(), p.loops.end(), shadow.loops.begin());
  Require(shadow.nodes.size() >= view.nodes.size());
  // Consume each projected loop exit exactly once. The private
  // ownership column is dead after projection. Restoring its port
  // slot to the original source scope records the matching exit,
  // checked below while restoring the original vertices.
  for (const auto& loop : shadow.loops) {
    if (!loop.exit || loop.exit->value < g.blocks.size()) continue;
    const auto id = loop.exit->value;
    Require(id < view.nodes.size());
    const auto& port = a.ports[id-g.blocks.size()];
    auto& scope = view.loops.owners[id];
    const auto outer = view.loops.owners[a.regions[port.region].entry.value];
    const auto source = view.loops.owners[g.edges[port.edge.value].source.value];
    Require(port.kind == SwitchPortKind::kFallThrough && scope == outer &&
            loop.parent == outer && source != outer);
    scope = source;
  }
  for (std::uint32_t i = 0; i < a.ports.size(); ++i) {
    auto& node = shadow.nodes[g.blocks.size() + i];
    const auto* port = std::get_if<SwitchPort>(&node.synthetic);
    Require(port && port->port == i &&
            node.block == g.edges[a.ports[i].edge.value].source &&
            view.loops.owners[g.blocks.size()+i] == view.loops.owners[node.block.value]);
    node.synthetic = {};
    node.block = {static_cast<std::uint32_t>(g.blocks.size() + i)};
    const auto& vertex = view.nodes[node.block.value];
    if (vertex.arc_count != 0) {
      shadow.edges[vertex.first_arc.value] = {{vertex.first_arc.value}, {node.block.value},
          node.next ? EdgePlacement::kNext : EdgePlacement::kJoin};
    }
  }
  VerifyControlRegions(Graph(g, view), view.proof.entries, shadow);
}
}  // namespace abcd::source

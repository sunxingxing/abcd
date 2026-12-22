// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "value_operation.h"
#include "abcd/analysis/value_simplify.h"

#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "value_edits.h"
#include "value_columns.h"
#include "value_phi_literals.h"
#include "value_flow.h"
#include "method_analysis_context.h"
#include <algorithm>
#include "value_phi.h"
#include "value_rewrite.h"

namespace abcd::analysis {
namespace {
using Error = ValueSimplifyError;
void Require(bool condition, Error error) {
  if (!condition) throw error;
}
template <typename T, typename Alloc> void Reserve(std::vector<T, Alloc>& items, std::size_t count) {
  Require(count <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
  items.reserve(count);
}
void CheckFlow(const ValueProgram& graph, const ValueProgram* unchanged_cfg = nullptr) {
  const auto error = unchanged_cfg ? CheckValueOnlyRewrite(*unchanged_cfg, graph)
                                   : CheckNormalValueFlow(graph);
  if (!error) return;
  switch (*error) {
    case ValueAvailabilityError::kWorkLimit: throw Error::kWorkLimit;
    case ValueAvailabilityError::kResourceLimit: throw Error::kResourceLimit;
    case ValueAvailabilityError::kUnreachableBlock:
    case ValueAvailabilityError::kResumeFlow: throw Error::kUnsupportedFlow;
    case ValueAvailabilityError::kInvalidGraph:
    case ValueAvailabilityError::kInvalidTerminator:
    case ValueAvailabilityError::kInvalidPhi:
    case ValueAvailabilityError::kUnavailableValue: throw Error::kInvalidGraph;
  }
}

}  // namespace

// The original remains intact until publication. All speculative writes
// are in the six editable columns. The immutable correspondence and exit
// tables remain with their owner even during tail specialization.
class NormalRewrite {
 public:
  explicit NormalRewrite(ValueProgram& original)
      : original_(original), rows_(WorkerContext::Current().ValueRows()) {
    edits_.revision = original.revision;
    edits_.cfg_revision = original.cfg_revision;
    edits_.arguments = original.arguments;
    const auto copy = [](auto& spare, const auto& from, auto& to) {
      Require(from.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
      spare.Reserve(to, from.size());
      to.assign(from.begin(), from.end());
    };
    copy(rows_.blocks, original.blocks, edits_.blocks);
    copy(rows_.edges, original.edges, edits_.edges);
    copy(rows_.ops, original.ops, edits_.ops);
    copy(rows_.values, original.values, edits_.values);
    copy(rows_.uses, original.uses, edits_.uses);
    copy(rows_.origins, original.origins, edits_.origins);
  }
  NormalRewrite(const NormalRewrite&) = delete;
  NormalRewrite& operator=(const NormalRewrite&) = delete;
  ~NormalRewrite() { rows_.RetireEdits(edits_); }

  ValueProgram& Edits() { return edits_; }
  void Verify(bool changed, std::span<const ValueId> canonical) const;

  void Publish() {
    // Recheck after CFG edits. No operation that can fail may follow the
    // transfer of the original evidence.
    Require(edits_.input.sites.empty() && edits_.input.values.empty() &&
            edits_.exceptional_exits.empty(), Error::kInvalidGraph);
    static_assert(std::is_nothrow_move_assignable_v<ValueProgram>);
    edits_.input = std::move(original_.input);
    edits_.exceptional_exits = std::move(original_.exceptional_exits);
    rows_.RetireEdits(original_);
    original_ = std::move(edits_);
  }

 private:
  ValueProgram& original_;
  detail::ValueColumns& rows_;
  ValueProgram edits_;
};

namespace {
void CheckRewrite(const ValueProgram& before, ValueRewriteView after,
                  std::span<const ValueId> canonical) {
  const auto rewritten = VerifyValueRewrite(before, after, canonical);
  if (const auto* error = std::get_if<ValueRewriteError>(&rewritten)) {
    if (*error == ValueRewriteError::kWorkLimit) throw Error::kWorkLimit;
    if (*error == ValueRewriteError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kInvalidGraph;
  }
}

}  // namespace

void NormalRewrite::Verify(bool changed, std::span<const ValueId> canonical) const {
  // CheckValueOnlyRewrite already checks every use of this exact draft.
  // Consume that proof here, with no intervening mutation or publication.
  if (changed) CheckFlow(edits_, &original_);
  CheckRewrite(original_, ValueRewriteView{edits_, original_, changed}, canonical);
}

namespace {
enum class AliasVisit : std::uint8_t { kUnseen, kActive, kResolved };
struct BatchScratch {
  PhaseArena memory;
  std::span<ValueId> canonical;
  std::pmr::vector<AliasVisit> visit{&memory};
  std::pmr::vector<ValueId> pending{&memory};
  std::pmr::vector<std::uint8_t> live_ops{&memory};
  std::pmr::vector<std::uint8_t> live_values{&memory};
  std::pmr::vector<std::optional<UseId>> phi_head{&memory};
  std::pmr::vector<std::optional<UseId>> phi_next{&memory};
  BatchScratch(const ValueProgram& graph, bool has_phi, std::span<ValueId> roots)
      : canonical(roots) {
    const auto sized = [&](auto& items, std::size_t size) {
      Reserve(items, size);
      items.resize(size);
    };
    Reserve(pending, graph.values.size());
    sized(live_ops, graph.ops.size());
    sized(live_values, graph.values.size());
    if (has_phi) {
      sized(phi_head, graph.values.size());
      sized(phi_next, graph.uses.size());
    }
  }
};

void Canonicalize(ValueProgram& graph, BatchScratch& scratch, ValueSimplifyStats& stats) {
  auto& aliases = scratch.canonical;
  for (const auto& op : graph.ops) {
    if (op.life != ValueLife::kLive || !IsValueOperation<ValueCopy>(op.operation) ||
        !CanErasePureOp(op) || !op.result || op.use_count != 1) continue;
    const auto& use = graph.uses[op.first_use.value];
    const auto* source = std::get_if<ValueId>(&use.operand);
    if (!source || use.role != OperandRole::kInput ||
        use.purpose != ReadPurpose::kOperand) continue;
    Require(*source != *op.result, Error::kCopyCycle);
    // Do not broaden a refined input certificate by replacing it with a value
    // whose facts are weaker. Constants are not materialized as fake ValueIds.
    const auto domain = graph.values[source->value].domain;
    const auto admitted = graph.values[op.result->value].domain;
    if (domain.IsEmpty() || domain.Join(admitted) != admitted)
      continue;
    if (scratch.visit.empty()) scratch.visit.resize(aliases.size());
    aliases[op.result->value] = *source;
  }
  if (scratch.visit.empty()) return;
  // Functional-graph walk with path compression: each unresolved vertex is
  // entered once, including chains whose definition IDs are not topological.
  for (std::size_t i = 0; i < aliases.size(); ++i) {
    if (scratch.visit[i] == AliasVisit::kResolved) continue;
    scratch.pending.clear();
    ValueId cursor{static_cast<std::uint32_t>(i)};
    while (scratch.visit[cursor.value] == AliasVisit::kUnseen &&
           aliases[cursor.value] != cursor) {
      scratch.visit[cursor.value] = AliasVisit::kActive;
      scratch.pending.push_back(cursor);
      cursor = aliases[cursor.value];
    }
    Require(scratch.visit[cursor.value] != AliasVisit::kActive, Error::kCopyCycle);
    const auto root = aliases[cursor.value];
    scratch.visit[cursor.value] = AliasVisit::kResolved;
    for (const auto value : scratch.pending) {
      aliases[value.value] = root;
      scratch.visit[value.value] = AliasVisit::kResolved;
    }
  }
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (use.life != ValueLife::kLive || !value || aliases[value->value] == *value)
      continue;
    Require(!ReplaceUse(graph, UseId{static_cast<std::uint32_t>(i)},
                        aliases[value->value]), Error::kInvalidGraph);
    ++stats.replaced_uses;
  }
}

// Copy canonicalization already compressed all alias paths. A single use scan
// can now substitute primitive roots, without per-use walks or moving effects.
void PropagateLiterals(ValueProgram& graph, ValueSimplifyStats& stats) {
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (use.life != ValueLife::kLive || !value) continue;
    // Phi selection/default recovery and conditional argument snapshots retain
    // SSA inputs. Keep their defining copy alive; substitute only ordinary
    // operation operands, not merge inputs or protocol reads.
    if (!std::holds_alternative<OpId>(use.owner) || use.purpose != ReadPurpose::kOperand) continue;
    const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
    if (!result) continue;
    const auto& root = graph.ops[result->op.value];
    if (root.life != ValueLife::kLive || !CanErasePureOp(root) ||
        !IsValueOperation<ValueCopy>(root.operation) || root.use_count != 1) continue;
    const auto& input = graph.uses[root.first_use.value];
    if (input.role != OperandRole::kInput || input.purpose != ReadPurpose::kOperand ||
        std::holds_alternative<ValueId>(input.operand)) continue;
    Require(!ReplaceLiteralUse(graph, UseId{static_cast<std::uint32_t>(i)}, input.operand), Error::kInvalidGraph);
    ++stats.replaced_uses;
  }
}

void MarkLive(const ValueProgram& graph, BatchScratch& scratch) {
  scratch.pending.clear();
  for (std::size_t i = 0; i < scratch.phi_next.size(); ++i) {
    const auto& use = graph.uses[i];
    const auto* phi = std::get_if<ValueId>(&use.owner);
    if (!phi || use.life != ValueLife::kLive) continue;
    scratch.phi_next[i] = scratch.phi_head[phi->value];
    scratch.phi_head[phi->value] = UseId{static_cast<std::uint32_t>(i)};
  }
  const auto mark_value = [&](const ValueOperand& operand) {
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value || scratch.live_values[value->value]) return;
    scratch.live_values[value->value] = 1;
    scratch.pending.push_back(*value);
  };
  const auto mark_op = [&](OpId id) {
    if (scratch.live_ops[id.value]) return;
    scratch.live_ops[id.value] = 1;
    const auto& op = graph.ops[id.value];
    for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
      mark_value(graph.uses[op.first_use.value + ordinal].operand);
    }
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life == ValueLife::kLive && !CanErasePureOp(op))
      mark_op(OpId{static_cast<std::uint32_t>(i)});
  }
  for (std::size_t i = 0; i < scratch.pending.size(); ++i) {
    const auto id = scratch.pending[i];
    const auto& value = graph.values[id.value];
    if (const auto* result = std::get_if<OpResult>(&value.origin)) {
      mark_op(result->op);
    } else if (std::holds_alternative<PhiDefinition>(value.origin)) {
      for (auto use = scratch.phi_head[id.value]; use;
           use = scratch.phi_next[use->value]) {
        mark_value(graph.uses[use->value].operand);
      }
    }
  }
}

// Selective tail duplication for shared pure exits. Unlike general
// node splitting, each admitted block has one jump and at most one primitive
// copy, no phi/environment/effect, and any result only feeds the outgoing phi.
// Dead literal elimination can leave a jump-only tail; preserve its outgoing
// phi operands on every copied edge without inventing a new value.
// Every original incoming path still executes any retained literal once. This
// removes cross-entry diamonds without moving or duplicating property reads.
void SpecializePureTails(ValueProgram& graph, ValueSimplifyStats& stats) {
  struct Candidate { std::optional<OpId> literal; OpId jump; };
  PhaseArena memory;
  std::pmr::vector<std::optional<Candidate>> candidates{&memory};
  std::pmr::vector<std::optional<EdgeId>> first{&memory}, next{&memory};
  std::pmr::vector<std::optional<UseId>> phi_first{&memory}, phi_next{&memory};
  std::pmr::vector<bool> phi_blocks(&memory);
  const auto size = [&](auto& values, std::size_t count) {
    Reserve(values, count); values.resize(count);
  };
  const auto blocks = graph.blocks.size(), edges = graph.edges.size(), uses = graph.uses.size();
  if (blocks < 2) return;  // The invocation block cannot be specialized.
  for (const auto& value : graph.values) {
    if (value.life == ValueLife::kLive)
      if (const auto* phi = std::get_if<PhiDefinition>(&value.origin)) {
        if (phi_blocks.empty()) size(phi_blocks, blocks);
        phi_blocks[phi->block.value] = true;
      }
  }
  std::size_t copies = 0, extra_uses = 0, extra_ops = 0, extra_values = 0;
  const auto add = [&](std::size_t& count, std::size_t amount) {
    Require(amount <= std::numeric_limits<std::uint32_t>::max() - count, Error::kResourceLimit);
    count += amount;
  };
  for (std::size_t b = 1; b < blocks; ++b) {
    const auto& block = graph.blocks[b];
    if ((!phi_blocks.empty() && phi_blocks[b]) || block.edge_count != 1) continue;
    std::optional<OpId> literal, jump;
    bool valid = true;
    for (std::size_t i = block.first_op.value; i < block.first_op.value + block.op_count; ++i) {
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive) continue;
      if (!literal && !jump && IsValueOperation<ValueCopy>(op.operation) && CanErasePureOp(op) && op.result && op.use_count == 1 &&
          !std::holds_alternative<ValueId>(graph.uses[op.first_use.value].operand) &&
          graph.values[op.result->value].domain.Join(ValueKinds::Language()) == ValueKinds::Language()) {
        literal = OpId{static_cast<std::uint32_t>(i)};
      } else if (!jump && IsValueOperation<ValueJump>(op.operation) && op.use_count == 0 && !op.result &&
          op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
          op.exceptional == ExceptionalCompletion::kImpossible) jump = OpId{static_cast<std::uint32_t>(i)};
      else { valid = false; break; }
    }
    if (!valid || !jump) continue;
    const auto value = literal ? graph.ops[literal->value].result : std::nullopt;
    for (auto use = value ? graph.values[value->value].first_use : std::nullopt; use; use = graph.uses[use->value].next) {
      const auto& input = graph.uses[use->value];
      if (!std::holds_alternative<ValueId>(input.owner) || !input.incoming ||
          !std::holds_alternative<EdgeId>(*input.incoming) || std::get<EdgeId>(*input.incoming) != block.first_edge) {
        valid = false; break;
      }
    }
    if (valid) {
      if (candidates.empty()) size(candidates, blocks);
      candidates[b] = Candidate{literal, *jump};
    }
  }
  if (candidates.empty()) return;
  // The tail proof is unchanged. Index incoming edges only when there is
  // a tail to consider, and prove cycle freedom only if it is shared.
  size(first, blocks); size(next, edges);
  bool shared = false;
  for (std::size_t i = 0; i < edges; ++i) {
    const auto target = graph.edges[i].target.value;
    shared |= first[target].has_value() && candidates[target].has_value();
    next[i] = first[target]; first[target] = EdgeId{static_cast<std::uint32_t>(i)};
  }
  if (!shared) return;
  // A tail must eventually leave the copy/jump chain. In particular, do not
  // manufacture more blocks each time simplification sees a pure jump cycle.
  enum class TailState : std::uint8_t { kUnknown, kVisiting, kExit, kCycle };
  std::pmr::vector<TailState> states{&memory}; std::pmr::vector<std::size_t> path{&memory};
  size(states, blocks); Reserve(path, blocks);
  for (std::size_t b = 1; b < blocks; ++b) {
    if (!candidates[b] || states[b] != TailState::kUnknown) continue;
    auto cursor = b; path.clear();
    while (candidates[cursor] && states[cursor] == TailState::kUnknown) {
      states[cursor] = TailState::kVisiting; path.push_back(cursor);
      cursor = graph.edges[graph.blocks[cursor].first_edge.value].target.value;
    }
    const auto terminal = !candidates[cursor] || states[cursor] == TailState::kExit ? TailState::kExit : TailState::kCycle;
    for (const auto item : path) { states[item] = terminal; }
  }
  for (std::size_t b = 1; b < blocks; ++b) {
    if (!candidates[b]) continue;
    if (states[b] != TailState::kExit || !first[b] || !next[first[b]->value]) { candidates[b].reset(); continue; }
    if (copies == 0 && !phi_blocks.empty()) {
      size(phi_first, edges); size(phi_next, uses);
      for (std::size_t i = 0; i < uses; ++i) {
        const auto& use = graph.uses[i];
        if (use.life != ValueLife::kLive || !std::holds_alternative<ValueId>(use.owner) || !use.incoming) continue;
        const auto* edge = std::get_if<EdgeId>(&*use.incoming);
        if (!edge) continue;
        phi_next[i] = phi_first[edge->value]; phi_first[edge->value] = UseId{static_cast<std::uint32_t>(i)};
      }
    }
    const auto& block = graph.blocks[b];
    std::size_t count = 0, phi_count = 0;
    for (auto edge = first[b]; edge; edge = next[edge->value]) { ++count; }
    for (auto use = phi_first.empty() ? std::nullopt : phi_first[block.first_edge.value];
         use; use = phi_next[use->value]) { ++phi_count; }
    const auto duplicates = count - 1;
    Require(phi_count < std::numeric_limits<std::uint32_t>::max() &&
        duplicates <= std::numeric_limits<std::uint32_t>::max() / (phi_count + 1), Error::kResourceLimit);
    add(copies, duplicates);
    const auto has_literal = candidates[b]->literal.has_value();
    add(extra_values, has_literal ? duplicates : 0);
    add(extra_ops, duplicates); if (has_literal) add(extra_ops, duplicates);
    add(extra_uses, duplicates * (phi_count + (has_literal ? 1U : 0U)));
  }
  if (!copies) return;
  const auto grow = [&](auto& values, std::size_t count) {
    Require(count <= std::numeric_limits<std::uint32_t>::max() - values.size(), Error::kResourceLimit);
    Reserve(values, values.size() + count);
  };
  grow(graph.blocks, copies); grow(graph.edges, copies); grow(graph.ops, extra_ops);
  grow(graph.origins, extra_ops); grow(graph.values, extra_values); grow(graph.uses, extra_uses);
  for (std::size_t b = 1; b < blocks; ++b) {
    if (!candidates[b]) continue;
    const auto candidate = *candidates[b];
    const auto original_edge = graph.blocks[b].first_edge;
    const auto original_value = candidate.literal ? graph.ops[candidate.literal->value].result : std::nullopt;
    // Keep one incoming edge on the original block, so no original block or
    // source PC becomes unreachable. Each remaining path gets a private copy.
    for (auto incoming = next[first[b]->value]; incoming; incoming = next[incoming->value]) {
      const WorkBlockId block{static_cast<std::uint32_t>(graph.blocks.size())};
      const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
      const OpId op{static_cast<std::uint32_t>(graph.ops.size())};
      const ValueId value{static_cast<std::uint32_t>(graph.values.size())};
      if (original_value) {
        auto definition = graph.values[original_value->value];
        definition.origin = OpResult{op, {}}; definition.first_use.reset(); graph.values.push_back(definition);
        auto constant = graph.ops[candidate.literal->value];
        auto input = graph.uses[constant.first_use.value];
        input.owner = op; input.previous.reset(); input.next.reset();
        constant.block = block; constant.order = 0; constant.result = value;
        constant.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())};
        graph.uses.push_back(input);
        const auto constant_origin = graph.origins[constant.origin.value];
        constant.origin = OriginId{static_cast<std::uint32_t>(graph.origins.size())};
        graph.origins.push_back(constant_origin); graph.ops.push_back(constant);
      }
      auto jump = graph.ops[candidate.jump.value];
      jump.block = block; jump.order = original_value ? 1 : 0; jump.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())};
      const auto jump_origin = graph.origins[jump.origin.value];
      jump.origin = OriginId{static_cast<std::uint32_t>(graph.origins.size())};
      graph.origins.push_back(jump_origin); graph.ops.push_back(jump);
      auto outgoing = graph.edges[original_edge.value]; outgoing.source = block;
      graph.edges.push_back(outgoing); graph.blocks.push_back({op, original_value ? 2U : 1U, edge, 1});
      graph.edges[incoming->value].target = block;
      for (auto use = phi_first.empty() ? std::nullopt : phi_first[original_edge.value];
           use; use = phi_next[use->value]) {
        auto copied = graph.uses[use->value];
        copied.incoming = IncomingKey{edge}; copied.previous.reset(); copied.next.reset();
        if (const auto* operand = std::get_if<ValueId>(&copied.operand); original_value && operand && *operand == *original_value)
          copied.operand = value;
        graph.uses.push_back(copied);
      }
    }
  }
  // Rebuild occurrence links once after the batch, never per new phi input.
  for (auto& value : graph.values) { value.first_use.reset(); }
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    auto& use = graph.uses[i]; use.previous.reset(); use.next.reset();
    const auto* id = std::get_if<ValueId>(&use.operand);
    if (use.life != ValueLife::kLive || !id) continue;
    auto& value = graph.values[id->value]; use.next = value.first_use;
    if (use.next) graph.uses[use.next->value].previous = UseId{static_cast<std::uint32_t>(i)};
    value.first_use = UseId{static_cast<std::uint32_t>(i)};
  }
  CheckFlow(graph);
  stats.specialized_edges = copies;
}

// Pure literal rematerialization on phi edges. Preserve SSA identities rather
// than introducing literal phi operands. Each selected edge gets one block;
// immutable language literals may be evaluated only when their edge is taken.
// Effectful producers, refinements and VM sentinels cannot enter this pass.
// Indexed edge/use batches are linear, including multiple phis on one edge.
void RematerializePhiLiterals(ValueProgram& graph,
                              ValueSimplifyStats& stats) {
  const auto edges = graph.edges.size(), uses = graph.uses.size(),
             ops = graph.ops.size();
  if (!edges) return;
  PhaseArena memory;
  std::pmr::vector<std::optional<UseId>> heads{&memory}, next{&memory};
  std::pmr::vector<std::optional<OpId>> producers{&memory};
  const auto size = [&](auto& a, std::size_t n) {
    Reserve(a, n);
    a.resize(n);
  };
  struct Occurrence {
    UseId use;
    ValueId owner, value;
    EdgeId edge;
  };
  std::pmr::vector<Occurrence> occurrences{&memory};
  std::pmr::vector<WorkEdge> original_edges{&memory};

  const auto blocks = graph.blocks.size(), values = graph.values.size();
  std::size_t count = 0, splits = 0;
  for (std::size_t i = 0; i < uses; ++i) {
    const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive ||
        !std::holds_alternative<ValueId>(use.owner) || !use.incoming)
      continue;
    const auto* edge = std::get_if<EdgeId>(&*use.incoming);
    if (!edge) continue;
    const auto value = std::get<ValueId>(use.operand);

    const auto* result =
        std::get_if<OpResult>(&graph.values[value.value].origin);
    if (!result) continue;
    const auto& op = graph.ops[result->op.value];
    const auto source = graph.edges[edge->value].source;
    // A constant in a single-successor source already belongs to its phi
    // edge. At a branch, split the selected edge to create that ownership.
    if ((op.block == source && graph.blocks[source.value].edge_count == 1 &&
         graph.values[value.value].first_use &&
         !graph.uses[graph.values[value.value].first_use->value].next) ||
        !IsValueOperation<ValueCopy>(op.operation) ||
        !CanErasePureOp(op) || op.use_count != 1 ||
        !graph.values[value.value].domain.IsLanguage())
      continue;
    const auto& input = graph.uses[op.first_use.value];
    if (input.role != OperandRole::kInput ||
        input.purpose != ReadPurpose::kOperand ||
        std::holds_alternative<ValueId>(input.operand))
      continue;
    if (producers.empty()) size(producers, uses);
    producers[i] = result->op;
    ++count;
  }
  if (!count) return;
  // Keep every existing phi occurrence for independent verification, but
  // build these edge lists only after a literal needs rematerialization.
  size(heads, edges);
  size(next, uses);
  std::size_t edge_occurrences = 0;
  for (std::size_t i = 0; i < uses; ++i) {
    const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive ||
        !std::holds_alternative<ValueId>(use.owner) || !use.incoming)
      continue;
    const auto* edge = std::get_if<EdgeId>(&*use.incoming);
    if (!edge) continue;
    next[i] = heads[edge->value];
    heads[edge->value] = UseId{static_cast<std::uint32_t>(i)};
    ++edge_occurrences;
  }
  for (std::size_t e = 0; e < edges; ++e) {
    bool found = false;
    for (auto u = heads[e]; u; u = next[u->value]) {
      found |= producers[u->value].has_value();
    }
    splits += found;
  }
  Reserve(occurrences, edge_occurrences);
  Reserve(original_edges, edges);
  original_edges.assign(graph.edges.begin(), graph.edges.end());
  for (std::size_t e = 0; e < edges; ++e) {
    for (auto u = heads[e]; u; u = next[u->value]) {
      const auto& use = graph.uses[u->value];
      occurrences.push_back({*u, std::get<ValueId>(use.owner),
                             std::get<ValueId>(use.operand),
                             EdgeId{static_cast<std::uint32_t>(e)}});
    }
  }
  const auto grow = [&](auto& a, std::size_t n) {
    Require(n <= std::numeric_limits<std::uint32_t>::max() - a.size(),
            Error::kResourceLimit);
    Reserve(a, a.size() + n);
  };
  grow(graph.blocks, splits);
  grow(graph.edges, splits);
  grow(graph.ops, count + splits);
  grow(graph.origins, count + splits);
  grow(graph.values, count);
  grow(graph.uses, count);
  for (std::size_t e = 0; e < edges; ++e) {
    std::uint32_t n = 0;
    for (auto u = heads[e]; u; u = next[u->value]) {
      n += producers[u->value].has_value();
    }
    if (!n) continue;
    const auto old = graph.edges[e];
    const WorkBlockId block{static_cast<std::uint32_t>(graph.blocks.size())};
    const EdgeId edge{static_cast<std::uint32_t>(graph.edges.size())};
    const OpId first{static_cast<std::uint32_t>(graph.ops.size())};
    std::uint32_t order = 0;
    for (auto u = heads[e]; u; u = next[u->value]) {
      graph.uses[u->value].incoming = IncomingKey{edge};
      if (!producers[u->value]) continue;
      const auto original = *producers[u->value];
      auto op = graph.ops[original.value];
      auto input = graph.uses[op.first_use.value];
      const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
      const ValueId value{static_cast<std::uint32_t>(graph.values.size())};
      auto definition = graph.values[op.result->value];
      definition.origin = OpResult{id, {}};
      definition.first_use.reset();
      graph.values.push_back(definition);
      input.owner = id;
      input.previous.reset();
      input.next.reset();
      op.block = block;
      op.order = order++;
      op.result = value;
      op.first_use = UseId{static_cast<std::uint32_t>(graph.uses.size())};
      const auto origin = graph.origins[op.origin.value];
      op.origin = OriginId{static_cast<std::uint32_t>(graph.origins.size())};
      graph.origins.push_back(origin);
      graph.uses.push_back(input);
      graph.ops.push_back(op);
      Require(!ReplaceUse(graph, *u, value), Error::kInvalidGraph);
      ++stats.replaced_uses;
    }
    const auto& source = graph.blocks[old.source.value];
    // Import appends unreachable input blocks as removed NOPs to the
    // preceding live block. They have PCs but cannot own a live transfer.
    // Keep elided copies eligible: their original input was reachable.
    auto tail = source.first_op.value + source.op_count - 1;
    while (tail > source.first_op.value && graph.ops[tail].life == ValueLife::kRemoved &&
           IsValueOperation<ValueNop>(graph.ops[tail].operation) &&
           graph.origins[graph.ops[tail].origin.value].disposition == OriginDisposition::kRetained)
      --tail;
    const auto original = graph.ops[tail].origin;
    const OriginId origin{static_cast<std::uint32_t>(graph.origins.size())};
    auto jump_origin = graph.origins[original.value];
    // A source block may end with a tombstoned copy. The inserted transfer is
    // live; it inherits only the source location, never that copy's elision.
    jump_origin.disposition = OriginDisposition::kRetained;
    graph.origins.push_back(jump_origin);
    graph.ops.push_back({ValueJump{},
                         block,
                         order,
                         UseId{static_cast<std::uint32_t>(graph.uses.size())},
                         0,
                         {},
                         LanguageEffect::kNone,
                         LanguageEffect::kNone,
                         ExceptionalCompletion::kImpossible,
                         origin});
    graph.blocks.push_back({first, n + 1, edge, 1});
    auto outgoing = old;
    outgoing.source = block;
    outgoing.kind = FlowEdgeKind::kTaken;
    outgoing.successor = 0;
    graph.edges.push_back(outgoing);
    graph.edges[e].target = block;
  }
  for (std::size_t i = 0; i < ops; ++i) {
    const auto& op = graph.ops[i];
    if (op.life == ValueLife::kLive && op.result &&
        !graph.values[op.result->value].first_use && CanErasePureOp(op)) {
      Require(!ErasePureOp(graph, OpId{static_cast<std::uint32_t>(i)}),
              Error::kInvalidGraph);
      ++stats.removed_ops;
    }
  }
  // Independently reconstruct each original phi occurrence through the new
  // edge. Compare the exact literal payload (including NaN and signed zero
  // bits), result domain and source origin; a value-kind match is insufficient.
  const auto same_literal = [](const ValueOperand& a, const ValueOperand& b) {
    return std::visit(
        [&](const auto& x) {
          using T = std::decay_t<decltype(x)>;
          const auto* y = std::get_if<T>(&b);
          if constexpr (std::is_same_v<T, SpecialValue>)
            return y && x == *y;
          else
            return y && x.value == y->value;
        },
        a);
  };
  std::size_t verified = 0, verified_edges = 0;
  for (std::size_t e = 0; e < edges; ++e) {
    const auto& before = original_edges[e];
    const auto& after = graph.edges[e];
    Require(before.source == after.source && before.kind == after.kind &&
                before.successor == after.successor,
            Error::kInvalidGraph);
    if (before.target == after.target) continue;
    Require(after.target.value >= blocks &&
                after.target.value < graph.blocks.size(),
            Error::kInvalidGraph);
    const auto& block = graph.blocks[after.target.value];
    Require(block.edge_count == 1 && block.first_edge.value >= edges &&
                block.op_count > 1 && block.first_op.value >= ops,
            Error::kInvalidGraph);
    const auto& outgoing = graph.edges[block.first_edge.value];
    Require(
        outgoing.source == after.target && outgoing.target == before.target &&
            outgoing.kind == FlowEdgeKind::kTaken && outgoing.successor == 0,
        Error::kInvalidGraph);
    const auto& jump = graph.ops[block.first_op.value + block.op_count - 1];
    Require(graph.origins[jump.origin.value].disposition == OriginDisposition::kRetained, Error::kInvalidGraph);
    Require(IsValueOperation<ValueJump>(jump.operation) && !jump.result &&
                !jump.use_count && jump.normal == LanguageEffect::kNone &&
                jump.before_throw == LanguageEffect::kNone &&
                jump.exceptional == ExceptionalCompletion::kImpossible,
            Error::kInvalidGraph);
    ++verified_edges;
  }
  for (const auto& occurrence : occurrences) {
    const auto& use = graph.uses[occurrence.use.value];
    Require(use.owner == std::variant<OpId, ValueId>{occurrence.owner} &&
                use.incoming.has_value(),
            Error::kInvalidGraph);
    const auto* incoming = std::get_if<EdgeId>(&*use.incoming);
    Require(incoming != nullptr, Error::kInvalidGraph);
    const auto new_block = graph.edges[occurrence.edge.value].target;
    const auto expected = new_block.value >= blocks
                              ? graph.blocks[new_block.value].first_edge
                              : occurrence.edge;
    Require(*incoming == expected, Error::kInvalidGraph);
    const auto replacement = std::get<ValueId>(use.operand);
    if (!producers[occurrence.use.value]) {
      Require(replacement == occurrence.value, Error::kInvalidGraph);
      continue;
    }
    Require(
        replacement.value >= values && replacement.value < graph.values.size(),
        Error::kInvalidGraph);
    const auto& definition = graph.values[replacement.value];
    const auto* result = std::get_if<OpResult>(&definition.origin);
    Require(result && !result->commit, Error::kInvalidGraph);
    const auto& op = graph.ops[result->op.value];
    const auto& original = graph.ops[producers[occurrence.use.value]->value];
    Require(
        op.block == new_block &&
            IsValueOperation<ValueCopy>(op.operation) &&
            CanErasePureOp(op) && op.result == replacement &&
            op.use_count == 1 &&
            definition.domain == graph.values[occurrence.value.value].domain &&
            definition.domain.IsLanguage(),
        Error::kInvalidGraph);
    Require(
        definition.first_use == occurrence.use && !use.next && !use.previous,
        Error::kInvalidGraph);
    Require(same_literal(graph.uses[op.first_use.value].operand,
                         graph.uses[original.first_use.value].operand),
            Error::kInvalidGraph);
    const auto& origin = graph.origins[op.origin.value];
    const auto& prior = graph.origins[original.origin.value];
    Require(origin.site == prior.site && origin.pc == prior.pc &&
                origin.original == prior.original,
            Error::kInvalidGraph);
    ++verified;
  }
  Require(verified == count && verified_edges == splits &&
              graph.ops.size() == ops + count + splits &&
              graph.values.size() == values + count &&
              graph.blocks.size() == blocks + splits &&
              graph.edges.size() == edges + splits &&
              graph.uses.size() == uses + count,
          Error::kInvalidGraph);
  CheckFlow(graph);
  stats.specialized_edges += splits;
}

}  // namespace

std::variant<ValueSimplifyStats, ValueSimplifyError> SimplifyValues(
    ValueProgram& graph, IrRevision expected) {
  if (graph.revision != expected) return Error::kStaleRevision;
  if (!graph.phases.empty()) return Error::kUnsupportedFlow;
  try {
    // The original stays immutable through rewrite verification. Its use
    // proof also tells us whether any phi scratch or SCC solve is needed.
    const EnsureMethodAnalysis method_analysis(graph);
    CheckFlow(graph);
    const auto uses = VerifyValueUseTopology(graph);
    const auto* topology = std::get_if<ValueUseTopology>(&uses);
    Require(topology != nullptr, Error::kInvalidGraph);
    const bool has_phi = topology->has_live_phi;
    ValueSimplifyStats stats{expected};
    std::optional<NormalRewrite> rewrite;
    {
      PhaseArena memory;
      std::pmr::vector<ValueId> canonical{&memory};
      Reserve(canonical, graph.values.size());
      for (std::size_t i = 0; i < graph.values.size(); ++i)
        canonical.push_back(ValueId{static_cast<std::uint32_t>(i)});
      if (!has_phi && graph.blocks.size() == 1 &&
          std::none_of(graph.ops.begin(), graph.ops.end(), [](const ValueOp& op) {
            return op.life == ValueLife::kLive && CanErasePureOp(op);
          })) {
        // No forwarding, deletion or block splitting. Verify identity too.
        CheckRewrite(graph, graph, canonical);
        return stats;
      }
      auto& candidate = rewrite.emplace(graph).Edits();
      {
        BatchScratch scratch{candidate, has_phi, canonical};
        Canonicalize(candidate, scratch, stats);
        if (has_phi) {
          const auto phis = SimplifyPhis(candidate, scratch.canonical);
          if (const auto* error = std::get_if<ValueSimplifyError>(&phis)) throw *error;
          stats.replaced_uses += std::get<PhiSimplifyStats>(phis).replaced_uses;
        }
        PropagateLiterals(candidate, stats);
        MarkLive(candidate, scratch);
        for (std::size_t i = 0; i < candidate.ops.size(); ++i) {
          if (candidate.ops[i].life == ValueLife::kLive && !scratch.live_ops[i])
            ++stats.removed_ops;
        }
        for (std::size_t i = 0; has_phi && i < candidate.values.size(); ++i) {
          const auto& value = candidate.values[i];
          if (value.life == ValueLife::kLive && !scratch.live_values[i] &&
              std::holds_alternative<PhiDefinition>(value.origin)) ++stats.removed_phis;
        }
        if (stats.removed_ops || stats.removed_phis)
          Require(!EraseUnmarkedValues(candidate, scratch.live_ops, scratch.live_values),
                  Error::kInvalidGraph);
      }
      // Only the representative map survives into independent verification.
      rewrite->Verify(stats.replaced_uses || stats.removed_ops || stats.removed_phis, canonical);
    }
    auto& candidate = rewrite->Edits();
    SpecializePureTails(candidate, stats);
    if (has_phi) RematerializePhiLiterals(candidate, stats);
    if (stats.specialized_edges) {
      Require(candidate.cfg_revision.value != std::numeric_limits<std::uint64_t>::max(), Error::kRevisionLimit);
      ++candidate.cfg_revision.value;
    }
    if (stats.replaced_uses == 0 && stats.removed_ops == 0 && stats.removed_phis == 0 && stats.specialized_edges == 0)
      return stats;
    Require(expected.value != std::numeric_limits<std::uint64_t>::max(),
            Error::kRevisionLimit);
    candidate.revision.value = expected.value + 1;
    stats.revision = candidate.revision;
    rewrite->Publish();
    return stats;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
std::variant<ValueSimplifyStats, ValueSimplifyError> MaterializePhiLiterals(
    ValueProgram& graph, IrRevision expected) {
  if (graph.revision != expected) return Error::kStaleRevision;
  if (!graph.phases.empty()) return Error::kUnsupportedFlow;
  try {
    NormalRewrite rewrite(graph);
    auto& candidate = rewrite.Edits();
    CheckFlow(candidate);
    ValueSimplifyStats stats{expected};
    RematerializePhiLiterals(candidate, stats);
    if (!stats.specialized_edges) return stats;
    Require(expected.value != std::numeric_limits<std::uint64_t>::max() &&
        candidate.cfg_revision.value != std::numeric_limits<std::uint64_t>::max(), Error::kRevisionLimit);
    ++candidate.cfg_revision.value; candidate.revision.value = expected.value + 1;
    stats.revision = candidate.revision;
    rewrite.Publish();
    return stats;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::analysis

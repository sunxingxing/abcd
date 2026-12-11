// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "value_operand_correspondence.h"

#include <array>
#include <stdexcept>

#include "idf_scratch.h"
#include "value_edits.h"
#include "value_flow.h"

namespace abcd::analysis {
namespace {
using Error = ValueOperandCorrespondenceError;

const ValueDefinition& Definition(const ValueOperandLayout& layout, ValueId id) {
  if (id.value >= layout.graph.values.size() || layout.graph.values[id.value].life != ValueLife::kLive)
    throw Error::kInput;
  return layout.graph.values[id.value];
}

ValueId Identity(const ValueOperandLayout& layout, ValueId id) {
  if (id.value >= layout.identities.size()) throw Error::kInput;
  const auto identity = layout.identities[id.value];
  static_cast<void>(Definition(layout, id));
  static_cast<void>(Definition(layout, identity));
  if (layout.identities[identity.value] != identity) throw Error::kInput;
  return identity;
}

const ValueOp* Producer(const ValueOperandLayout& layout, ValueId id) {
  const auto* result = std::get_if<OpResult>(&Definition(layout, id).origin);
  if (!result) return nullptr;
  if (result->op.value >= layout.graph.ops.size()) throw Error::kInput;
  const auto& op = layout.graph.ops[result->op.value];
  if (op.life != ValueLife::kLive || op.result != id) throw Error::kInput;
  return &op;
}

std::span<const OperandUse> Operands(const ValueOperandLayout& layout, const ValueOp& op) {
  const auto uses = std::span(layout.graph.uses);
  if (op.first_use.value > uses.size() || op.use_count > uses.size() - op.first_use.value) throw Error::kInput;
  return uses.subspan(op.first_use.value, op.use_count);
}

bool Pure(const ValueOp& op) {
  return op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible;
}

ValueOperand Normalize(const ValueOperandLayout& layout, ValueOperand operand) {
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value) return operand;
  const auto id = Identity(layout, *value);
  if (const auto* result = std::get_if<OpResult>(&Definition(layout, id).origin))
    if (const auto literal = ImmediateCopyOperand(layout.graph, result->op)) return *literal;
  return id;
}

bool SameLiteral(const ValueOperand& a, const ValueOperand& b) {
  if (a.index() != b.index()) return false;
  if (const auto* value = std::get_if<SpecialValue>(&a)) return *value == std::get<SpecialValue>(b);
  if (const auto* value = std::get_if<IntegerLiteral>(&a)) return value->value == std::get<IntegerLiteral>(b).value;
  if (const auto* value = std::get_if<Float64Bits>(&a)) return value->value == std::get<Float64Bits>(b).value;
  throw Error::kInput;
}

bool SameOperand(const ValueOperand& a, const ValueOperand& b) {
  if (const auto* value = std::get_if<ValueId>(&a)) {
    const auto* peer = std::get_if<ValueId>(&b);
    return peer && *value == *peer;
  }
  return SameLiteral(a, b);
}

struct PairedPendingException {};
using SelectedValue = std::variant<ValueOperand, PairedPendingException>;

// Index operands by phi and case once. A case may have more than one
// physical edge after a split or a merge, but must denote one local value.
class JoinInputs {
 public:
  JoinInputs(const ValueOperandLayout& layout, std::pmr::memory_resource* memory,
             std::span<const ValueJoinPair> joins, bool original, auto step)
      : layout_(layout), labels_(memory), head_(memory), next_(memory), catch_head_(memory),
        catch_next_(memory), forwarded_(memory), cases_(memory), joins_(memory) {
    if (joins.empty()) return;
    const auto& graph = layout_.graph;
    step(graph.blocks.size());
    joins_.resize(graph.blocks.size());
    step(graph.edges.size());
    labels_.resize(graph.edges.size());
    bool catches = false;
    for (const auto& join : joins) {
      step(1);
      const auto block = original ? join.original : join.lowered;
      const auto cases = original ? join.original_cases : join.lowered_cases;
      if (block.value >= joins_.size() || joins_[block.value] || !join.case_count || join.case_count > cases.size())
        throw Error::kInput;
      joins_[block.value] = &join;
      catches |= IsCatch(block);
      for (const auto& row : cases) {
        step(1);
        if (row.index >= join.case_count) throw Error::kInput;
        if (row.edge && (row.edge->value >= graph.edges.size() || graph.edges[row.edge->value].target != block))
          throw Error::kInput;
        if (!row.edge && block.value != 0) throw Error::kInput;
        if (row.paired_pending_exception &&
            (!row.edge || !IsCatch(block) || graph.edges[row.edge->value].kind != FlowEdgeKind::kException))
          throw Error::kInput;
        auto& label = row.edge ? labels_[row.edge->value] : method_entry_;
        if (label) throw Error::kInput;
        label = Label{row.index, row.paired_pending_exception};
      }
    }
    step(graph.values.size());
    head_.resize(graph.values.size());
    step(graph.uses.size());
    next_.resize(graph.uses.size());
    for (std::size_t u = 0; u < graph.uses.size(); ++u) {
      step(1);
      const auto& use = graph.uses[u];
      const auto* value = std::get_if<ValueId>(&use.owner);
      if (!value || use.life != ValueLife::kLive) continue;
      if (value->value >= head_.size()) throw Error::kInput;
      const auto* phi = std::get_if<PhiDefinition>(&graph.values[value->value].origin);
      if (!phi || !Pair(phi->block)) continue;
      next_[u] = head_[value->value];
      head_[value->value] = u;
    }
    if (catches) {
      step(graph.blocks.size());
      catch_head_.resize(graph.blocks.size());
      step(graph.edges.size());
      catch_next_.resize(graph.edges.size());
      for (std::size_t i = 0; i < graph.edges.size(); ++i) {
        step(1);
        const auto target = graph.edges[i].target;
        if (!IsCatch(target)) continue;
        catch_next_[i] = catch_head_[target.value];
        catch_head_[target.value] = i;
      }
      IndexForwarding(memory, step);
    }
  }

  const ValueJoinPair* Pair(WorkBlockId block) const {
    return block.value < joins_.size() ? joins_[block.value] : nullptr;
  }

  ValueOperand Resolve(const ValueOperand& operand) const {
    const auto normal = Normalize(layout_, operand);
    const auto block = CaughtAt(normal);
    if (block && block->value < forwarded_.size() && forwarded_[block->value]) return *forwarded_[block->value];
    return normal;
  }

  std::span<const std::optional<SelectedValue>> SelectPhi(ValueId phi, std::uint32_t count, auto step) {
    step(count);
    cases_.assign(count, std::nullopt);
    for (auto i = head_[phi.value]; i; i = next_[*i]) {
      step(1);
      const auto& use = layout_.graph.uses[*i];
      if (!use.incoming) throw Error::kInput;
      const auto* edge = std::get_if<EdgeId>(&*use.incoming);
      if (edge && edge->value >= labels_.size()) throw Error::kInput;
      Add(edge ? labels_[edge->value] : method_entry_, Resolve(use.operand));
    }
    return cases_;
  }

  std::span<const std::optional<SelectedValue>> SelectCatch(WorkBlockId block, std::uint32_t count, auto step) {
    if (!IsCatch(block) || block.value >= catch_head_.size()) throw Error::kInput;
    step(count);
    cases_.assign(count, std::nullopt);
    for (auto i = catch_head_[block.value]; i; i = catch_next_[*i]) {
      step(1);
      const auto label = labels_[*i];
      if (const auto thrown = ThrownOperand(*i)) {
        if (label && label->paired_pending_exception) throw Error::kInput;
        Add(label, Resolve(*thrown));
      } else {
        if (!label || !label->paired_pending_exception) throw Error::kUnpairedSource;
        Add(label, PairedPendingException{});
      }
    }
    return cases_;
  }

 private:
  struct Label { std::uint32_t index; bool paired_pending_exception; };

  bool IsCatch(WorkBlockId block) const {
    return block.value < layout_.graph.phases.size() &&
        layout_.graph.phases[block.value].phase == ExceptionPhase::kCatch;
  }

  std::optional<WorkBlockId> CaughtAt(const ValueOperand& value) const {
    const auto* id = std::get_if<ValueId>(&value);
    if (!id) return {};
    if (const auto* caught = std::get_if<CatchDefinition>(&Definition(layout_, *id).origin)) return caught->block;
    return {};
  }

  std::optional<ValueOperand> ThrownOperand(std::size_t index) const {
    const auto& edge = layout_.graph.edges[index];
    if (edge.kind != FlowEdgeKind::kException || edge.source.value >= layout_.graph.phases.size()) throw Error::kInput;
    const auto& phase = layout_.graph.phases[edge.source.value];
    if (phase.phase != ExceptionPhase::kBefore || !phase.operation ||
        phase.operation->value >= layout_.graph.ops.size()) throw Error::kInput;
    const auto& op = layout_.graph.ops[phase.operation->value];
    const auto* thrown = std::get_if<ValueThrow>(&op.operation);
    if (!thrown || thrown->kind != ThrowKind::kValue) return {};
    const auto uses = Operands(layout_, op);
    if (uses.size() != 1 || uses.front().role != OperandRole::kThrownValue ||
        uses.front().purpose != ReadPurpose::kOperand) throw Error::kInput;
    return uses.front().operand;
  }

  void IndexForwarding(std::pmr::memory_resource* memory, auto step) {
    step(catch_head_.size());
    forwarded_.resize(catch_head_.size());
    for (std::size_t b = 0; b < catch_head_.size(); ++b) {
      step(1);
      auto& value = forwarded_[b];
      for (auto i = catch_head_[b]; i; i = catch_next_[*i]) {
        step(1);
        const auto thrown = ThrownOperand(*i);
        if (!thrown) { value.reset(); break; }
        const auto candidate = Normalize(layout_, *thrown);
        if (value && !SameOperand(*value, candidate)) { value.reset(); break; }
        value = candidate;
      }
    }
    // Recompiled code can introduce a catch that only forwards a value
    // already caught by an outer source scope. Collapse that payload alias
    // once along its explicit-throw dependencies; dispatch stays unchanged.
    enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
    step(forwarded_.size());
    std::pmr::vector<Visit> visits(forwarded_.size(), Visit::kUnseen, memory);
    std::pmr::vector<std::size_t> chain(memory);
    for (std::size_t i = 0; i < forwarded_.size(); ++i) {
      step(1);
      if (!forwarded_[i] || visits[i] != Visit::kUnseen) continue;
      auto site = i;
      std::optional<ValueOperand> terminal;
      for (;;) {
        step(1);
        if (visits[site] == Visit::kActive) { terminal.reset(); break; }
        terminal = forwarded_[site];
        if (visits[site] == Visit::kDone) break;
        visits[site] = Visit::kActive;
        chain.push_back(site);
        const auto next = CaughtAt(*terminal);
        if (!next || next->value >= forwarded_.size() || !forwarded_[next->value]) break;
        site = next->value;
      }
      for (const auto member : chain) {
        step(1);
        forwarded_[member] = terminal;
        visits[member] = Visit::kDone;
      }
      chain.clear();
    }
  }

  void Add(std::optional<Label> label, const SelectedValue& value) {
    if (!label || label->index >= cases_.size()) throw Error::kUnpairedSource;
    auto& stored = cases_[label->index];
    if (stored) {
      if (stored->index() != value.index()) throw Error::kValue;
      if (const auto* operand = std::get_if<ValueOperand>(&value);
          operand && !SameOperand(std::get<ValueOperand>(*stored), *operand)) throw Error::kValue;
    }
    stored = value;
  }

  const ValueOperandLayout& layout_;
  std::optional<Label> method_entry_;
  std::pmr::vector<std::optional<Label>> labels_;
  std::pmr::vector<std::optional<std::size_t>> head_, next_;
  std::pmr::vector<std::optional<std::size_t>> catch_head_, catch_next_;
  std::pmr::vector<std::optional<ValueOperand>> forwarded_;
  std::pmr::vector<std::optional<SelectedValue>> cases_;
  std::pmr::vector<const ValueJoinPair*> joins_;
};

bool ScalarEquation(const ValueOp& a, const ValueOp& b) {
  if (!Pure(a) || !Pure(b)) return false;
  if (const auto* unary = std::get_if<ValueUnary>(&a.operation)) {
    const auto* peer = std::get_if<ValueUnary>(&b.operation);
    return peer && *unary == *peer;
  }
  if (const auto* binary = std::get_if<ValueBinary>(&a.operation)) {
    const auto* peer = std::get_if<ValueBinary>(&b.operation);
    return peer && *binary == *peer;
  }
  return false;
}

const ValueOp* Event(const ValueOperandLayout& layout, ExceptionNodeId id) {
  if (id.value >= layout.graph.phases.size()) throw Error::kInput;
  const auto& phase = layout.graph.phases[id.value];
  if (phase.input != id || phase.reachability != PhaseReachability::kReachable)
    throw Error::kInput;
  if (phase.phase == ExceptionPhase::kCatch) return nullptr;
  if (!phase.operation || phase.operation->value >= layout.graph.ops.size()) throw Error::kInput;
  const auto& op = layout.graph.ops[phase.operation->value];
  if (op.life != ValueLife::kLive) throw Error::kInput;
  if (phase.phase == ExceptionPhase::kCommit && !std::holds_alternative<ValueBranch>(op.operation)) return nullptr;
  if (Pure(op) && (std::holds_alternative<ValueCopy>(op.operation) || std::holds_alternative<ValueNop>(op.operation) ||
      std::holds_alternative<ValueJump>(op.operation))) return nullptr;
  return &op;
}

struct Decision {
  ValueOperand input;
  UnaryOperator test;
  bool inverted = false;
};

std::optional<std::array<ValueOperandPair, 2>> ComplementaryComparisons(
    const ValueOperandLayout& original, const ValueOperandLayout& lowered,
    const Decision& a, const Decision& b) {
  if (a.test != UnaryOperator::kToBoolean || b.test != UnaryOperator::kToBoolean) return {};
  const auto* x = std::get_if<ValueId>(&a.input);
  const auto* y = std::get_if<ValueId>(&b.input);
  if (!x || !y) return {};
  const auto* lhs = Producer(original, *x);
  const auto* rhs = Producer(lowered, *y);
  if (!lhs || !rhs || !Pure(*lhs) || !Pure(*rhs)) return {};
  const auto* first = std::get_if<ValueBinary>(&lhs->operation);
  const auto* second = std::get_if<ValueBinary>(&rhs->operation);
  using B = BinaryOperator;
  if (!first || !second ||
      !((first->op == B::kStrictEqual && second->op == B::kStrictNotEqual) ||
        (first->op == B::kStrictNotEqual && second->op == B::kStrictEqual))) return {};
  const auto xs = Operands(original, *lhs), ys = Operands(lowered, *rhs);
  if (xs.size() != 2 || ys.size() != 2 || xs[0].role != OperandRole::kLeft ||
      xs[1].role != OperandRole::kRight || xs[0].role != ys[0].role || xs[1].role != ys[1].role ||
      xs[0].purpose != ys[0].purpose || xs[1].purpose != ys[1].purpose) return {};
  return std::array<ValueOperandPair, 2>{{{xs[0].operand, ys[0].operand}, {xs[1].operand, ys[1].operand}}};
}

// Recover a Boolean SSA value from the physical branch edges supplying it.
// We can pass any length of straight, effect-free transport. A second entry
// or an exceptional edge needs its own control proof before it can be folded.
class BooleanPhi {
 public:
  BooleanPhi(const ValueOperandLayout& layout, std::pmr::memory_resource* memory)
      : layout_(layout), entries_(memory), heads_(memory), next_(memory), visited_(memory), path_(memory) {}

  std::optional<Decision> Describe(ValueId id, WorkBlockId block, auto step) {
    const auto& graph = layout_.graph;
    if (graph.phases.size() != graph.blocks.size() || block.value >= graph.blocks.size()) return {};
    Index(step);
    std::optional<WorkBlockId> branch;
    std::array<std::optional<bool>, 2> result{};
    std::size_t count = 0;
    for (auto i = heads_[id.value]; i; i = next_[*i]) {
      step(1);
      const auto& use = graph.uses[*i];
      const auto* incoming = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      if (!incoming || incoming->value >= graph.edges.size() || graph.edges[incoming->value].target != block ||
          visited_[incoming->value] == id) return {};
      visited_[incoming->value] = id;
      ++count;
      const auto input = Normalize(layout_, use.operand);
      const auto* literal = std::get_if<SpecialValue>(&input);
      if (!literal || (*literal != SpecialValue::kTrue && *literal != SpecialValue::kFalse)) return {};
      const auto frontier = Frontier(*incoming, step);
      if (!frontier) return {};
      const auto& edge = graph.edges[frontier->value];
      if (edge.source == block || (branch && *branch != edge.source)) return {};
      branch = edge.source;
      auto& selected = result[edge.kind == FlowEdgeKind::kTaken ? 0 : 1];
      const bool truth = *literal == SpecialValue::kTrue;
      if (selected && *selected != truth) return {};
      selected = truth;
    }
    if (count != entries_[block.value].count || !branch || !result[0] || !result[1] ||
        *result[0] == *result[1]) return {};
    const auto* operation = Operation(*branch);
    const auto uses = Operands(layout_, *operation);
    if (uses.size() != 1 || uses.front().role != OperandRole::kCondition) return {};
    return Decision{uses.front().operand, std::get<ValueBranch>(operation->operation).predicate, !*result[0]};
  }

 private:
  struct Entry {
    EdgeId incoming;
    std::size_t count = 0;
    std::optional<EdgeId> frontier;
    bool indexed = false;
  };

  void Index(auto step) {
    if (!entries_.empty()) return;
    const auto& graph = layout_.graph;
    step(graph.blocks.size());
    step(graph.edges.size());
    step(graph.uses.size());
    step(graph.values.size());
    entries_.resize(graph.blocks.size());
    visited_.resize(graph.edges.size());
    heads_.resize(graph.values.size());
    next_.resize(graph.uses.size());
    for (std::uint32_t i = 0; i < graph.edges.size(); ++i) {
      const auto target = graph.edges[i].target.value;
      if (target >= entries_.size()) throw Error::kInput;
      auto& info = entries_[target];
      ++info.count;
      info.incoming = EdgeId{i};
    }
    for (std::size_t i = 0; i < graph.uses.size(); ++i) {
      const auto& use = graph.uses[i];
      const auto* owner = std::get_if<ValueId>(&use.owner);
      if (!owner || use.life != ValueLife::kLive || use.role != OperandRole::kPhiInput) continue;
      if (owner->value >= heads_.size()) throw Error::kInput;
      next_[i] = heads_[owner->value];
      heads_[owner->value] = i;
    }
  }

  const ValueOp* Operation(WorkBlockId id) const {
    if (id.value >= layout_.graph.phases.size()) throw Error::kInput;
    const auto& phase = layout_.graph.phases[id.value];
    if (phase.input.value != id.value || phase.reachability != PhaseReachability::kReachable ||
        phase.phase == ExceptionPhase::kCatch || !phase.operation) return nullptr;
    if (phase.operation->value >= layout_.graph.ops.size()) throw Error::kInput;
    const auto& op = layout_.graph.ops[phase.operation->value];
    return op.life == ValueLife::kLive && Pure(op) ? &op : nullptr;
  }

  std::optional<EdgeId> Frontier(EdgeId incoming, auto step) {
    const auto& graph = layout_.graph;
    std::optional<EdgeId> result;
    path_.clear();
    for (auto id = incoming;;) {
      step(1);
      const auto& edge = graph.edges[id.value];
      if (edge.kind != FlowEdgeKind::kTaken && edge.kind != FlowEdgeKind::kFallthrough) break;
      const auto* operation = Operation(edge.source);
      if (!operation) break;
      const auto block = edge.source.value;
      if (graph.phases[block].phase == ExceptionPhase::kCommit &&
          std::holds_alternative<ValueBranch>(operation->operation)) {
        if (graph.blocks[block].edge_count == 2) result = id;
        break;
      }
      auto& entry = entries_[block];
      if (graph.blocks[block].edge_count != 1 || entry.count != 1) break;
      if (entry.indexed) {
        result = entry.frontier;
        break;
      }
      entry.indexed = true;
      path_.push_back(edge.source);
      id = entry.incoming;
    }
    for (auto block : path_) {
      step(1);
      entries_[block.value].frontier = result;
    }
    return result;
  }

  const ValueOperandLayout& layout_;
  std::pmr::vector<Entry> entries_;
  std::pmr::vector<std::optional<std::size_t>> heads_, next_;
  std::pmr::vector<std::optional<ValueId>> visited_;
  std::pmr::vector<WorkBlockId> path_;
};

class TruthInputs {
 public:
  TruthInputs(const ValueOperandLayout& layout, std::span<const ValueSourcePair> sources,
      bool original, std::pmr::memory_resource* memory)
      : layout_(layout), sources_(sources), original_(original), phis_(layout, memory), cached_(memory), path_(memory) {}

  Decision Describe(UnaryOperator predicate, ValueOperand operand, auto step) {
    const auto initial = Test(predicate, Normalize(layout_, operand));
    if (initial.test != UnaryOperator::kToBoolean) return initial;
    auto result = Resolve(initial.input, step);
    result.inverted ^= initial.inverted;
    return result;
  }

 private:
  Decision Test(UnaryOperator predicate, ValueOperand operand) const {
    using U = UnaryOperator;
    if (predicate == U::kFalseOrZero || predicate == U::kTrueOrNonzeroNumber) {
      // JEQZ/JNEZ use the VM's Boolean-or-number tests. They form a
      // truthiness decision here only with a proved Boolean input.
      if (!IsBooleanValue(layout_.graph, operand)) return {operand, predicate};
      predicate = predicate == U::kFalseOrZero ? U::kLogicalNot : U::kToBoolean;
    }
    if (predicate == U::kLogicalNot) return {operand, U::kToBoolean, true};
    return {operand, predicate};
  }

  Decision Resolve(ValueOperand operand, auto step) {
    using U = UnaryOperator;
    path_.clear();
    Decision result{operand, U::kToBoolean};
    while (result.test == U::kToBoolean) {
      const auto* value = std::get_if<ValueId>(&result.input);
      if (!value) break;
      step(1);
      const auto* phi = std::get_if<PhiDefinition>(&Definition(layout_, *value).origin);
      const auto* op = Producer(layout_, *value);
      const auto* unary = op ? std::get_if<ValueUnary>(&op->operation) : nullptr;
      if (!phi && (!unary || !Pure(*op) || (unary->op != U::kLogicalNot && unary->op != U::kToBoolean))) break;
      if (cached_.empty()) {
        step(layout_.identities.size());
        cached_.resize(layout_.identities.size());
        for (const auto& source : sources_) {
          step(1);
          const auto input = Normalize(layout_, original_ ? source.original : source.lowered);
          if (const auto* id = std::get_if<ValueId>(&input)) cached_[id->value].source = true;
        }
      }
      auto& row = cached_[value->value];
      if (row.source) break;
      if (const auto& saved = row.decision) {
        result = *saved;
        break;
      }
      if (row.active) throw Error::kInput;
      std::optional<Decision> next;
      if (phi) {
        next = phis_.Describe(*value, phi->block, step);
      } else {
        const auto uses = Operands(layout_, *op);
        if (uses.size() != 1) throw Error::kInput;
        next = Decision{uses.front().operand, unary->op};
      }
      if (!next) {
        row.decision = result;
        break;
      }
      const auto test = Test(next->test, Normalize(layout_, next->input));
      row.active = true;
      path_.push_back({*value, test.inverted != next->inverted});
      result = {test.input, test.test};
    }
    // Compress common Boolean chains once, even when their results feed
    // several decisions. Effectful producers remain ordinary SSA operands.
    for (auto it = path_.rbegin(); it != path_.rend(); ++it) {
      step(1);
      result.inverted ^= it->inverted;
      auto& row = cached_[it->value.value];
      row.decision = result;
      row.active = false;
    }
    return result;
  }

  struct Link { ValueId value; bool inverted; };
  struct Cached {
    std::optional<Decision> decision;
    bool source = false;
    bool active = false;
  };
  const ValueOperandLayout& layout_;
  std::span<const ValueSourcePair> sources_;
  bool original_;
  BooleanPhi phis_;
  std::pmr::vector<Cached> cached_;
  std::pmr::vector<Link> path_;
};
}  // namespace

std::variant<std::uint64_t, ValueOperandCorrespondenceFailure> VerifyValueOperandCorrespondence(
    const ValueOperandLayout& original, const ValueOperandLayout& lowered,
    std::span<const ValueOperandPair> operands, std::span<const ValueSourcePair> sources,
    SemanticBudget budget, std::span<const ValueJoinPair> joins) {
  std::optional<ValueOperandPair> at;
  try {
    if (original.identities.size() != original.graph.values.size() ||
        lowered.identities.size() != lowered.graph.values.size()) throw Error::kInput;
    auto quota = budget.work;
    const auto step = [&](std::uint64_t count = 1) {
      if (count > quota) throw Error::kWorkLimit;
      quota -= count;
    };
    detail::IdfScratch memory(budget.bytes);
    JoinInputs left_inputs(original, &memory, joins, true, step);
    JoinInputs right_inputs(lowered, &memory, joins, false, step);
    step(original.identities.size());
    // One peer per original identity prevents a repeated or cyclic value
    // equation from expanding the product of the two operand graphs.
    std::pmr::vector<std::optional<ValueId>> paired(original.identities.size(), {}, &memory);
    for (const auto& source : sources) {
      step();
      const auto a = left_inputs.Resolve(source.original);
      const auto b = right_inputs.Resolve(source.lowered);
      const auto* left = std::get_if<ValueId>(&a);
      const auto* right = std::get_if<ValueId>(&b);
      if (!left || !right) {
        if (!SameLiteral(a, b)) throw Error::kInput;
        continue;
      }
      auto& peer = paired[left->value];
      if (peer && *peer != *right) throw Error::kInput;
      peer = *right;
    }
    std::pmr::vector<ValueOperandPair> pending(&memory);
    const auto compare = [&](const ValueOperandPair& item) {
      step();
      at = item;
      const auto a = left_inputs.Resolve(at->original);
      const auto b = right_inputs.Resolve(at->lowered);
      const auto* left = std::get_if<ValueId>(&a);
      const auto* right = std::get_if<ValueId>(&b);
      if (!left || !right) {
        if (!SameLiteral(a, b)) throw Error::kValue;
        return;
      }
      auto& peer = paired[left->value];
      if (peer) {
        if (*peer != *right) throw Error::kValue;
        return;
      }
      const auto* phi = std::get_if<PhiDefinition>(&Definition(original, *left).origin);
      const auto* catcher = std::get_if<CatchDefinition>(&Definition(original, *left).origin);
      if (phi || catcher) {
        const auto& other = Definition(lowered, *right).origin;
        const auto* right_phi = std::get_if<PhiDefinition>(&other);
        const auto* right_catch = std::get_if<CatchDefinition>(&other);
        if ((phi && !right_phi) || (catcher && !right_catch)) throw Error::kUnpairedSource;
        const auto block = phi ? phi->block : catcher->block;
        const auto other_block = phi ? right_phi->block : right_catch->block;
        const auto* join = left_inputs.Pair(block);
        if (!join || right_inputs.Pair(other_block) != join) throw Error::kUnpairedSource;
        const auto xs = phi ? left_inputs.SelectPhi(*left, join->case_count, step)
                            : left_inputs.SelectCatch(block, join->case_count, step);
        const auto ys = phi ? right_inputs.SelectPhi(*right, join->case_count, step)
                            : right_inputs.SelectCatch(other_block, join->case_count, step);
        peer = *right;
        for (std::uint32_t k = 0; k < join->case_count; ++k) {
          step();
          if (!xs[k] || !ys[k]) throw Error::kUnpairedSource;
          if (xs[k]->index() != ys[k]->index()) throw Error::kValue;
          if (const auto* operand = std::get_if<ValueOperand>(&*xs[k]))
            pending.push_back({*operand, std::get<ValueOperand>(*ys[k])});
        }
        return;
      }
      const auto* x = Producer(original, *left);
      const auto* y = Producer(lowered, *right);
      if (!x || !y) throw Error::kUnpairedSource;
      if (std::holds_alternative<ValueHole>(x->operation) &&
          std::holds_alternative<ValueHole>(y->operation) && Pure(*x) && Pure(*y)) return;
      if (!ScalarEquation(*x, *y)) throw Error::kUnpairedSource;
      const auto xs = Operands(original, *x);
      const auto ys = Operands(lowered, *y);
      if (xs.size() != ys.size()) throw Error::kValue;
      peer = *right;
      for (std::size_t k = 0; k < xs.size(); ++k) {
        step();
        if (xs[k].role != ys[k].role || xs[k].purpose != ys[k].purpose) throw Error::kValue;
        pending.push_back({xs[k].operand, ys[k].operand});
      }
    };
    for (const auto& root : operands) compare(root);
    for (std::size_t i = 0; i < pending.size(); ++i) compare(pending[i]);
    return budget.work - quota;
  } catch (Error error) { return ValueOperandCorrespondenceFailure{error, at}; }
    catch (const std::bad_alloc&) { return ValueOperandCorrespondenceFailure{Error::kResourceLimit, at}; }
    catch (const std::length_error&) { return ValueOperandCorrespondenceFailure{Error::kResourceLimit, at}; }
}

std::variant<std::uint64_t, ValueOperandCorrespondenceFailure> VerifyFrameRouteOperands(
    const ValueOperandLayout& original, const ValueOperandLayout& lowered,
    std::span<const EnvironmentFrameRouteAnchor> anchors, std::span<const ValueSourcePair> sources,
    SemanticBudget budget, std::span<const ValueJoinPair> joins) {
  try {
    auto quota = budget.work;
    const auto step = [&](std::uint64_t count = 1) {
      if (count > quota) throw Error::kWorkLimit;
      quota -= count;
    };
    if (original.identities.size() != original.graph.values.size() ||
        lowered.identities.size() != lowered.graph.values.size()) throw Error::kInput;
    detail::IdfScratch memory(budget.bytes);
    std::pmr::vector<ValueOperandPair> operands(&memory);
    TruthInputs left_truth(original, sources, true, &memory), right_truth(lowered, sources, false, &memory);
    for (const auto& anchor : anchors) {
      step();
      if (anchor.position == EnvironmentFrameRoutePosition::kExit) continue;
      const auto* left = Event(original, anchor.original);
      const auto* right = Event(lowered, anchor.lowered);
      if (!left && !right) continue;
      if (!left || !right) throw Error::kValue;
      const auto a = Operands(original, *left);
      const auto b = Operands(lowered, *right);
      if (a.size() != b.size()) throw Error::kValue;
      const auto* left_branch = std::get_if<ValueBranch>(&left->operation);
      const auto* right_branch = std::get_if<ValueBranch>(&right->operation);
      if (left_branch || right_branch) {
        if (!left_branch || !right_branch || !Pure(*left) || !Pure(*right) || a.size() != 1 ||
            a.front().role != OperandRole::kCondition || b.front().role != OperandRole::kCondition ||
            a.front().purpose != b.front().purpose) throw Error::kValue;
        const auto x = left_truth.Describe(left_branch->predicate, a.front().operand, step);
        const auto y = right_truth.Describe(right_branch->predicate, b.front().operand, step);
        if (x.test != y.test && left_branch->predicate == right_branch->predicate && !anchor.inverted_branch) {
          // Phase-derived Boolean facts may be more precise on one side.
          // Two identical VM tests also agree on equal unprojected inputs.
          operands.push_back({a.front().operand, b.front().operand});
          continue;
        }
        if (x.test != y.test) throw Error::kValue;
        if ((x.inverted != y.inverted) != anchor.inverted_branch) {
          // Strict equality and inequality are exact complements on the
          // same already evaluated operands. Coercing tests stay separate.
          const auto comparisons = ComplementaryComparisons(original, lowered, x, y);
          if (!comparisons) throw Error::kValue;
          operands.insert(operands.end(), comparisons->begin(), comparisons->end());
          continue;
        }
        operands.push_back({x.input, y.input});
        continue;
      }
      for (std::size_t n = 0; n < a.size(); ++n) {
        step();
        if (a[n].role != b[n].role || a[n].purpose != b[n].purpose) throw Error::kValue;
        operands.push_back({a[n].operand, b[n].operand});
      }
    }
    auto result = VerifyValueOperandCorrespondence(original, lowered, operands, sources, {memory.Available(), quota}, joins);
    if (auto* work = std::get_if<std::uint64_t>(&result)) *work += budget.work - quota;
    return result;
  } catch (Error error) { return ValueOperandCorrespondenceFailure{error, {}}; }
    catch (const std::bad_alloc&) { return ValueOperandCorrespondenceFailure{Error::kResourceLimit, {}}; }
    catch (const std::length_error&) { return ValueOperandCorrespondenceFailure{Error::kResourceLimit, {}}; }
}
}  // namespace abcd::analysis

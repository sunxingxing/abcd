#include "value_operand_correspondence.h"

#include <stdexcept>

#include "idf_scratch.h"
#include "value_edits.h"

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

// Index operands by phi and case once. A case may have more than one
// physical edge after a split or a merge, but must denote one local value.
class JoinInputs {
 public:
  JoinInputs(const ValueOperandLayout& layout, std::pmr::memory_resource* memory,
             std::span<const ValueJoinPair> joins, bool original, auto step)
      : layout_(layout), labels_(memory), head_(memory), next_(memory), cases_(memory), joins_(memory) {
    if (joins.empty()) return;
    const auto& graph = layout_.graph;
    step(graph.blocks.size());
    joins_.resize(graph.blocks.size());
    step(graph.edges.size());
    labels_.resize(graph.edges.size());
    for (const auto& join : joins) {
      step(1);
      const auto block = original ? join.original : join.lowered;
      const auto cases = original ? join.original_cases : join.lowered_cases;
      if (block.value >= joins_.size() || joins_[block.value] || !join.case_count || join.case_count > cases.size())
        throw Error::kInput;
      joins_[block.value] = &join;
      for (const auto& row : cases) {
        step(1);
        if (row.index >= join.case_count) throw Error::kInput;
        if (row.edge && (row.edge->value >= graph.edges.size() || graph.edges[row.edge->value].target != block))
          throw Error::kInput;
        if (!row.edge && block.value != 0) throw Error::kInput;
        auto& label = row.edge ? labels_[row.edge->value] : method_entry_;
        if (label) throw Error::kInput;
        label = row.index;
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
  }

  const ValueJoinPair* Pair(WorkBlockId block) const {
    return block.value < joins_.size() ? joins_[block.value] : nullptr;
  }

  std::span<const std::optional<ValueOperand>> Select(ValueId phi, std::uint32_t count, auto step) {
    step(count);
    cases_.assign(count, std::nullopt);
    for (auto i = head_[phi.value]; i; i = next_[*i]) {
      step(1);
      const auto& use = layout_.graph.uses[*i];
      if (!use.incoming) throw Error::kInput;
      const auto* edge = std::get_if<EdgeId>(&*use.incoming);
      if (edge && edge->value >= labels_.size()) throw Error::kInput;
      const auto label = edge ? labels_[edge->value] : method_entry_;
      if (!label || *label >= count) throw Error::kUnpairedSource;
      auto& case_value = cases_[*label];
      const auto value = Normalize(layout_, use.operand);
      if (case_value && !SameOperand(*case_value, value)) throw Error::kValue;
      case_value = value;
    }
    return cases_;
  }

 private:
  const ValueOperandLayout& layout_;
  std::optional<std::uint32_t> method_entry_;
  std::pmr::vector<std::optional<std::uint32_t>> labels_;
  std::pmr::vector<std::optional<std::size_t>> head_, next_;
  std::pmr::vector<std::optional<ValueOperand>> cases_;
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
      const auto left = Identity(original, source.original);
      const auto right = Identity(lowered, source.lowered);
      auto& peer = paired[left.value];
      if (peer && *peer != right) throw Error::kInput;
      peer = right;
    }
    std::pmr::vector<ValueOperandPair> pending(&memory);
    const auto compare = [&](const ValueOperandPair& item) {
      step();
      at = item;
      const auto a = Normalize(original, at->original);
      const auto b = Normalize(lowered, at->lowered);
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
      if (phi) {
        const auto* other = std::get_if<PhiDefinition>(&Definition(lowered, *right).origin);
        const auto* join = left_inputs.Pair(phi->block);
        if (!join || !other || right_inputs.Pair(other->block) != join) throw Error::kUnpairedSource;
        const auto xs = left_inputs.Select(*left, join->case_count, step);
        const auto ys = right_inputs.Select(*right, join->case_count, step);
        peer = *right;
        for (std::uint32_t k = 0; k < join->case_count; ++k) {
          step();
          if (!xs[k] || !ys[k]) throw Error::kUnpairedSource;
          pending.push_back({*xs[k], *ys[k]});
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
    const auto step = [&] {
      if (!quota) throw Error::kWorkLimit;
      --quota;
    };
    detail::IdfScratch memory(budget.bytes);
    std::pmr::vector<ValueOperandPair> operands(&memory);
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

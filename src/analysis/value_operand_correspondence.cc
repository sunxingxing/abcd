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
    SemanticBudget budget) {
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
    SemanticBudget budget) {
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
    auto result = VerifyValueOperandCorrespondence(original, lowered, operands, sources, {memory.Available(), quota});
    if (auto* work = std::get_if<std::uint64_t>(&result)) *work += budget.work - quota;
    return result;
  } catch (Error error) { return ValueOperandCorrespondenceFailure{error, {}}; }
    catch (const std::bad_alloc&) { return ValueOperandCorrespondenceFailure{Error::kResourceLimit, {}}; }
    catch (const std::length_error&) { return ValueOperandCorrespondenceFailure{Error::kResourceLimit, {}}; }
}
}  // namespace abcd::analysis

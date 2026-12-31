// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_update.h"

#include "assignment_values.h"
#include "call_plan.h"
#include "cell_evaluation.h"
#include "effect_order.h"
#include "evaluation_aliases.h"
#include "evaluation_sequence.h"
#include "logical_evaluation.h"
#include "module_evaluation.h"
#include "phase_corridor.h"
#include "reference_arguments.h"
#include "tree_checks.h"
#include "recovery_scratch.h"
namespace abcd::source {
namespace {
using namespace analysis;
constexpr std::size_t kReferenceObservations = 2;  // Original Get and Set.
constexpr std::size_t kMemberInputs = 3;           // Base, key, RHS.
constexpr std::size_t kMemberPorts = 4;  // Get, ToNumeric, operation, Set.
void Require(bool ok,
             MemberUpdateError error = MemberUpdateError::kCorrespondence) {
  if (!ok) throw error;
}
}  // namespace
bool MemberCompoundOperator(BinaryOperator op) {
  switch (op) {
    case BinaryOperator::kAdd:
    case BinaryOperator::kSubtract:
    case BinaryOperator::kMultiply:
    case BinaryOperator::kDivide:
    case BinaryOperator::kRemainder:
    case BinaryOperator::kExponent:
    case BinaryOperator::kShiftLeft:
    case BinaryOperator::kShiftRightUnsigned:
    case BinaryOperator::kShiftRightSigned:
    case BinaryOperator::kBitAnd:
    case BinaryOperator::kBitOr:
    case BinaryOperator::kBitXor:
      return true;
    default:
      return false;
  }
}
namespace {
void Inputs(const ValueProgram& graph, OpId id) {
  const auto& op = graph.ops[id.value];
  const auto shape = DescribeEvaluation(op.operation);
  Require(shape && shape->Count() == op.use_count &&
              op.first_use.value <= graph.uses.size() &&
              op.use_count <= graph.uses.size() - op.first_use.value,
          MemberUpdateError::kUse);
  for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
    const auto& use = graph.uses[op.first_use.value + ordinal];
    Require(use.life == ValueLife::kLive &&
                use.owner == decltype(use.owner){id} &&
                !CheckEvaluationUse(graph, use, *shape, ordinal),
            MemberUpdateError::kUse);
  }
}
std::optional<OpId> Producer(const ValueProgram& g, const EvaluationPlan& p,
                             UseId u) {
  const auto input = ResolveEvaluationOperand(p, g.uses[u.value].operand);
  const auto* v = std::get_if<ValueId>(&input);
  const auto* result =
      v ? std::get_if<OpResult>(&g.values[v->value].origin) : nullptr;
  return result ? std::optional{result->op} : std::nullopt;
}
bool Same(const ValueProgram& g, const EvaluationPlan& p, UseId a, UseId b) {
  const auto x = ResolveEvaluationOperand(p, g.uses[a.value].operand),
             y = ResolveEvaluationOperand(p, g.uses[b.value].operand);
  if (x.index() != y.index()) return false;
  return std::visit(
      [&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, SpecialValue>)
          return value == std::get<T>(y);
        else
          return value.value == std::get<T>(y).value;
      },
      x);
}
// Allocation-free semantic census. Unmet calls alone do not justify per-value
// indexes or a certificate arena: most families contain no member mutation.
// The same identity derivation runs in discovery and independent verification.
struct ReferenceCandidate {
  OpId read, calculation;
  std::optional<OpId> conversion;
  NativeMemberOperation operation;
  bool computed;
};
std::optional<ReferenceCandidate> Candidate(const ValueProgram& g,
    const EvaluationPlan& p, OpId id) {
  const auto& write = g.ops[id.value];
  if (write.life != ValueLife::kLive) return {};
  const bool named = std::holds_alternative<ValueNamedWrite>(write.operation),
             computed =
                 std::holds_alternative<ValuePropertyWrite>(write.operation);
  if (!named && !computed) return {};
  if ((named && std::get<ValueNamedWrite>(write.operation).lookup != PropertyLookup::kObject) ||
      (computed && std::get<ValuePropertyWrite>(write.operation).lookup != PropertyLookup::kObject)) return {};
  Inputs(g, id);
  const UseId stored{write.first_use.value + write.use_count - 1};
  const auto calc = Producer(g, p, stored);
  if (!calc) return {};
  const auto& operation = g.ops[calc->value];
  const auto* inc = std::get_if<ValueUnary>(&operation.operation);
  const auto* binary = std::get_if<ValueBinary>(&operation.operation);
  NativeMemberOperation native;
  if (inc && (inc->op == UnaryOperator::kIncrement ||
              inc->op == UnaryOperator::kDecrement))
    native = MemberIncrement{inc->op == UnaryOperator::kIncrement
                                 ? UpdateDirection::kIncrement
                                 : UpdateDirection::kDecrement,
                             UpdateResult::kPrefix};
  else if (binary && MemberCompoundOperator(binary->op))
    native = binary->op;
  else
    return {};
  // Reject non-arithmetic producers before visiting their operands. One call
  // result can feed many writes; revisiting its argument list per write is
  // quadratic in an otherwise linear-size graph.
  Inputs(g, *calc);
  auto read = Producer(g, p, operation.first_use);
  std::optional<OpId> conversion;
  if (read)
    if (const auto* numeric =
            std::get_if<ValueUnary>(&g.ops[read->value].operation);
        numeric && numeric->op == UnaryOperator::kToNumeric) {
      Inputs(g, *read);
      conversion = read;
      read = Producer(g, p, g.ops[read->value].first_use);
    }
  if (!read || (binary && conversion)) return {};
  const auto& get = g.ops[read->value];
  if (named) {
    const auto* property = std::get_if<ValueNamedRead>(&get.operation);
    if (!property || property->lookup != PropertyLookup::kObject ||
        property->name != std::get<ValueNamedWrite>(write.operation).name)
      return {};
  } else if (!std::holds_alternative<ValuePropertyRead>(get.operation) ||
             std::get<ValuePropertyRead>(get.operation).lookup != PropertyLookup::kObject)
    return {};
  Inputs(g, *read);
  const auto base = get.first_use;
  if (!Same(g, p, base, write.first_use) ||
      (computed &&
       !Same(g, p, {base.value + 1}, {write.first_use.value + 1})))
    return {};
  return ReferenceCandidate{*read, *calc, conversion, native, computed};
}
void BindPorts(const ValueProgram& g, const EffectOrderFacts& order,
    std::span<const std::optional<std::size_t>> exceptions, MemberMutationProof& mutation) {
  mutation.ports.reserve(kMemberPorts);
  const auto add = [&](OpId id, MemberUpdatePhase phase) {
    MemberUpdatePort port{id,
                          phase,
                          order.completions.empty()
                              ? std::nullopt
                              : order.completions[id.value],
                          exceptions[id.value],
                          {}};
    if (port.exception)
      port.handler = g.exceptional_exits[*port.exception].handler;
    mutation.ports.push_back(port);
  };
  add(mutation.read, MemberUpdatePhase::kGet);
  if (mutation.conversion)
    add(*mutation.conversion, MemberUpdatePhase::kToNumeric);
  add(mutation.calculation, MemberUpdatePhase::kOperation);
  add(mutation.write, MemberUpdatePhase::kSet);
}
}  // namespace

// The array already owns the result's operand tree. A matching Set can
// consume that number again, but cannot introduce a second observable read.
void IndexArrayMutations(const ValueProgram& g, const EvaluationPlan& p, ArrayInitializationPlan& arrays) {
  for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
    const auto match = Candidate(g, p, OpId{i});
    if (!match) continue;
    const auto calc = match->calculation;
    const bool postfix = match->conversion && arrays.nested[match->conversion->value] &&
        !arrays.nested[calc.value];
    const auto result = postfix ? *match->conversion : calc;
    if (!g.ops[result.value].result) continue;
    if (!arrays.nested[result.value] || !arrays.nested[match->read.value]) continue;
    const auto& read = g.ops[match->read.value];
    const auto& operation = g.ops[calc.value];
    if (arrays.nested[match->read.value] != g.ops[match->conversion.value_or(calc).value].first_use ||
        (!postfix && match->conversion && arrays.nested[match->conversion->value] != operation.first_use))
      continue;
    auto native = match->operation;
    if (postfix) std::get<MemberIncrement>(native).result = UpdateResult::kPostfix;
    if (arrays.mutation_events.empty()) arrays.mutation_events.resize(g.ops.size());
    const auto claim = [&](OpId id) {
      if (arrays.mutation_events[id.value] || arrays.owners[id.value])
        throw ArrayInitializationError::kSharedOperand;
      arrays.mutation_events[id.value] = arrays.mutations.size();
    };
    claim(match->read);
    if (match->conversion) claim(*match->conversion);
    claim(calc);
    claim(OpId{i});
    MemberMutationProof proof{};
    proof.read = proof.first = match->read;
    proof.calculation = calc;
    proof.write = OpId{i};
    proof.base = read.first_use;
    if (match->computed) proof.key = UseId{read.first_use.value + 1};
    if (std::holds_alternative<BinaryOperator>(native)) proof.rhs = UseId{operation.first_use.value + 1};
    proof.result = arrays.nested[result.value];
    proof.conversion = match->conversion;
    proof.operation = native;
    proof.value = *g.ops[result.value].result;
    arrays.mutations.push_back(std::move(proof));
  }
}

void BindArrayMutationPorts(const ValueProgram& g, const EffectOrderFacts& order, ArrayInitializationPlan& arrays) {
  if (arrays.mutations.empty()) return;
  std::vector<std::optional<std::size_t>> exceptions(g.ops.size());
  for (std::size_t i = 0; i < g.exceptional_exits.size(); ++i) {
    const auto id = g.exceptional_exits[i].op;
    if (!arrays.Mutation(id)) continue;
    if (exceptions[id.value]) throw ArrayInitializationError::kCatch;
    exceptions[id.value] = i;
  }
  for (auto& mutation : arrays.mutations) BindPorts(g, order, exceptions, mutation);
}
const MemberUpdatePlan& MemberUpdates(const EvaluationPlan& p) {
  static const MemberUpdatePlan empty;
  return p.member_updates ? *p.member_updates : empty;
}
const MemberUpdate* MemberUpdateAt(const EvaluationPlan& p, OpId id) {
  if (!p.member_updates) return nullptr;
  const auto& list = p.member_updates->updates;
  const auto at =
      std::lower_bound(list.begin(), list.end(), id,
                       [](const auto& x, OpId n) { return x.write < n; });
  return at != list.end() && at->write == id ? &*at : nullptr;
}
bool MemberUpdateIntrinsic(const EvaluationPlan& p, OpId id) {
  if (const auto* arrays = ArrayInitializations(p)) {
    if (const auto* mutation = arrays->Mutation(id)) return mutation->write != id;
  }
  if (!p.member_updates) return false;
  const auto& events = p.member_updates->events;
  return id.value < events.size() && events[id.value] && events[id.value] != id;
}
bool MemberUpdateWire(const EvaluationPlan& p, UseId id) {
  return p.member_updates && id.value < p.member_updates->wires.size() &&
         p.member_updates->wires[id.value];
}
namespace {
struct SavedReferenceInput {
  OpId write;
  MemberUpdateInput input;
};
MemberUpdatePlan DiscoverUpdates(const ValueProgram& g, const EvaluationPlan& p,
                                 std::vector<SavedReferenceInput>* saved) {
  MemberUpdatePlan out;
  bool needed = !MemberUpdates(p).updates.empty();
  for (std::size_t i = 0; i < g.ops.size() && !needed; ++i) {
    if (const auto property =
            MemberProperty(g, p, OpId{static_cast<std::uint32_t>(i)})) {
      const auto at = BeforeLogicalFusion(g, p, property->value);
      needed = at.kind == EvaluationKind::kRoot;
    }
  }
  if (!needed) return out;
  std::size_t candidates = 0;
  for (std::size_t i = 0; i < g.ops.size(); ++i) {
    candidates += Candidate(g, p, OpId{static_cast<std::uint32_t>(i)}).has_value();
  }
  if (!candidates) return out;
  // No successful Reference is a seed. The same original disposition is
  // recovered after composition by its separately verified root registration.
  std::vector<std::uint8_t> proposed_calls;
  if (!MemberUpdates(p).updates.empty()) {
    proposed_calls.resize(g.ops.size());
    for (const auto& update : MemberUpdates(p).updates) {
      Require(update.call.value < g.ops.size());
      proposed_calls[update.call.value] = 1;
    }
  }
  const bool normal = p.flow == EvaluationFlow::kNormal;
  std::vector<std::optional<OpId>> member_reads;
  std::vector<std::uint8_t> member_calls;
  member_reads.resize(g.ops.size());
  member_calls.resize(g.ops.size());
  for (std::size_t i = 0; i < g.ops.size(); ++i) {
    const OpId call{static_cast<std::uint32_t>(i)};
    const auto property = MemberProperty(g, p, call);
    if (!property) continue;
    const auto placement = BeforeLogicalFusion(g, p, property->value);
    const bool proposed = placement.kind == EvaluationKind::kInline &&
                          placement.consumer == g.ops[i].first_use &&
                          (!proposed_calls.empty() && proposed_calls[i]);
    if (!proposed && placement.kind != EvaluationKind::kRoot) continue;
    member_reads[i] = property;
    member_calls[i] = true;
  }
  std::vector<std::uint32_t> counts;
  std::vector<std::array<UseId, kReferenceObservations>> observations;
  counts.resize(g.values.size());
  observations.resize(g.values.size());
  // The result can reach an actual argument through its eager expression.
  // Retain the exact original result use for the mutation certificate; the
  // member Reference and phase planners verify the intervening operations.
  std::optional<ReferenceArguments> references;
  const auto argument_call = [&](const OperandUse& use) {
    if (const auto* owner = std::get_if<OpId>(&use.owner);
        !normal && owner && member_calls[owner->value] && use.role == OperandRole::kArgument)
      return std::optional{*owner};
    if (!references) references.emplace(g, p, member_calls);
    return references->ArgumentCall(use);
  };
  for (std::size_t u = 0; u < g.uses.size(); ++u) {
    const auto& use = g.uses[u];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(p, use)) continue;
    const auto* op = std::get_if<OpId>(&use.owner);
    // A paired module guard or receiver belongs to the corresponding read.
    // The result can be the base of that same native Reference. Keep other
    // uses, including a mismatched receiver or a live TDZ check.
    if (use.role == OperandRole::kReceiver && IsMemberReceiver(g, p, use)) continue;
    if (op && (IsProvedReceiverGuard(p.receiver_guards, *op) ||
               p.operations[op->value].kind == EvaluationKind::kAlias ||
               p.operations[op->value].kind == EvaluationKind::kElidedPure ||
               p.operations[op->value].kind == EvaluationKind::kModuleGuard ||
               (p.cells && IsInitializedCellGuard(g, *p.cells, *op))))
      continue;
    const auto x = ResolveEvaluationOperand(p, use.operand);
    if (const auto* v = std::get_if<ValueId>(&x)) {
      const auto count = counts[v->value]++;
      if (count < kReferenceObservations)
        observations[v->value][count] = UseId{static_cast<std::uint32_t>(u)};
    }
  }
  struct Destination { OpId call, callee; UseId use; };
  const auto destination = [&](ValueId value, UseId internal) -> std::optional<Destination> {
    if (counts[value.value] != kReferenceObservations) return {};
    const auto [first, second] = observations[value.value];
    if (first != internal && second != internal) return {};
    const auto use = first == internal ? second : first;
    const auto call = argument_call(g.uses[use.value]);
    if (!call || !member_reads[call->value]) return {};
    return Destination{*call, *member_reads[call->value], use};
  };
  out.updates.reserve(candidates);
  for (std::size_t w = 0; w < g.ops.size(); ++w) {
    const auto candidate = Candidate(g, p, OpId{static_cast<std::uint32_t>(w)});
    if (!candidate) continue;
    const auto& write = g.ops[w];
    const auto read = std::optional{candidate->read};
    const auto calc = std::optional{candidate->calculation};
    const auto conversion = candidate->conversion;
    auto native = candidate->operation;
    const bool computed = candidate->computed;
    const auto& operation = g.ops[calc->value];
    const auto& get = g.ops[read->value];
    const auto base = get.first_use;
    const bool inc = std::holds_alternative<MemberIncrement>(native);
    const bool binary = !inc;
    if (!operation.result) continue;
    auto result = *operation.result;
    auto target = destination(result, UseId{write.first_use.value + write.use_count - 1});
    if (inc && conversion && g.ops[conversion->value].result) {
      const auto converted = *g.ops[conversion->value].result;
      if (const auto old = destination(converted, operation.first_use)) {
        result = converted;
        target = old;
        std::get<MemberIncrement>(native).result = UpdateResult::kPostfix;
      }
    }
    if (!target) continue;
    // Internal read/numeric values have no foreign observations. The sole
    // external result is the original argument occurrence; the store wire
    // and postfix old-number dependency are explicit, never duplicate reads.
    if (!get.result || counts[get.result->value] != 1) continue;
    const auto result_count = counts[result.value];
    if (result_count != kReferenceObservations) continue;
    if (conversion && result != *g.ops[conversion->value].result &&
        counts[g.ops[conversion->value].result->value] != 1)
      continue;
    if (result != *operation.result && counts[operation.result->value] != 1)
      continue;
    MemberUpdate proof{{
        *read,
        *calc,
        OpId{static_cast<std::uint32_t>(w)},
        *read,
        base,
        computed ? std::optional{UseId{base.value + 1}} : std::nullopt,
        binary ? std::optional{UseId{operation.first_use.value + 1}}
               : std::nullopt,
        target->use,
        conversion,
        native,
        result,
        {},
        {}}, target->call, target->callee};
    proof.inputs.reserve(kMemberInputs);
    for (const auto input : {std::optional{proof.base}, proof.key, proof.rhs})
      if (input) {
        if (const auto producer = Producer(g, p, *input)) {
          const auto value =
              ResolveEvaluationOperand(p, g.uses[input->value].operand);
          const auto id = std::get<ValueId>(value);
          const bool shared =
              input != proof.rhs && counts[id.value] == kReferenceObservations;
          const auto placement = BeforeLogicalFusion(g, p, producer->value);
          const bool eager = placement.kind == EvaluationKind::kInline &&
                             placement.consumer == input;
          if (shared || eager)
            proof.inputs.push_back({*input, *producer, shared});
        }
      }
    out.updates.push_back(std::move(proof));
  }
  if (out.updates.empty()) return {};
  out.results.resize(g.uses.size());
  out.events.resize(g.ops.size());
  out.moves.resize(g.ops.size());
  out.wires.resize(g.uses.size());
  out.owned.resize(g.ops.size());
  // One prepaid functional-owner index contracts the existing inline forests.
  // Reference inputs and intrinsic ports cut that forest. The shared effect
  // equations then prove a must-reach chain, not adjacency or block layout.
  std::vector<OpId> parents, roots, stack;
  std::vector<std::uint8_t> color, update_anchors;
  std::vector<ExecutionAnchor> anchors;
  parents.resize(g.ops.size());
  roots.resize(g.ops.size());
  stack.resize(g.ops.size());
  color.resize(g.ops.size());
  anchors.resize(g.ops.size());
  if (normal) update_anchors.resize(g.ops.size());
  for (std::size_t i = 0; i < g.ops.size(); ++i) {
    parents[i] = OpId{static_cast<std::uint32_t>(i)};
    if (p.cells) {
      if (const auto value = InitializedCellGuardInput(g, *p.cells, parents[i])) {
        parents[i] = std::get<OpResult>(g.values[value->value].origin).op;
        continue;
      }
    }
    const auto placement = BeforeLogicalFusion(g, p, i);
    if (placement.kind == EvaluationKind::kInline && placement.consumer)
      if (const auto* op =
              std::get_if<OpId>(&g.uses[placement.consumer->value].owner))
        parents[i] = *op;
  }
  for (const auto& module : p.modules) {
    if (module.pair.guard) parents[module.pair.guard->value] = module.pair.read;
  }
  for (const auto& mutation : out.updates) {
    for (const auto id : {mutation.read, mutation.calculation, mutation.write,
                          mutation.callee, mutation.call}) {
      parents[id.value] = id;
      anchors[id.value] = ExecutionAnchor::kRequired;
    }
    if (mutation.conversion) {
      parents[mutation.conversion->value] = *mutation.conversion;
      anchors[mutation.conversion->value] = ExecutionAnchor::kRequired;
    }
    if (normal) {
      for (const auto id : {mutation.read, mutation.calculation, mutation.write})
        update_anchors[id.value] = 1;
      if (mutation.conversion) update_anchors[mutation.conversion->value] = 1;
    }
    for (const auto& input : mutation.inputs) {
      parents[input.producer.value] = input.producer;
      anchors[input.producer.value] = ExecutionAnchor::kRequired;
      if (normal) update_anchors[input.producer.value] = 1;
    }
  }
  for (std::size_t i = 0; i < g.ops.size(); ++i) {
    if (color[i]) continue;
    std::size_t depth = 0, at = i;
    while (!color[at]) {
      color[at] = 1;
      stack[depth++] = {static_cast<std::uint32_t>(at)};
      if (parents[at].value == at) break;
      at = parents[at].value;
    }
    Require(parents[at].value == at || color[at] == 2);
    const auto root = parents[at].value == at
                          ? OpId{static_cast<std::uint32_t>(at)}
                          : roots[at];
    while (depth) {
      const auto id = stack[--depth];
      roots[id.value] = root;
      color[id.value] = 2;
    }
  }
  std::vector<OpId> execution;
  if (normal) {
    execution.resize(g.ops.size());
    // Group only the mutation's acknowledged operands. A distinct argument
    // effect inside Get..Set would otherwise disappear into the outer call.
    for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
      execution[i] = update_anchors[roots[i].value] ? roots[i] : OpId{i};
    }
  }
  auto order_result = BuildEffectOrder(g,
                                      normal ? execution : roots, anchors, p.receiver_guards);
  if (const auto* e = std::get_if<ValueAvailabilityError>(&order_result)) {
    if (*e == ValueAvailabilityError::kResourceLimit)
      throw TreeStructureError::kResourceLimit;
    if (*e == ValueAvailabilityError::kWorkLimit)
      throw TreeStructureError::kWorkLimit;
    throw MemberUpdateError::kOrder;
  }
  const auto& order = std::get<EffectOrder>(order_result);
  std::vector<std::optional<std::size_t>> exceptions, by_root;
  exceptions.resize(g.ops.size());
  by_root.resize(g.ops.size());
  for (std::size_t i = 0; i < g.exceptional_exits.size(); ++i) {
    Require(!exceptions[g.exceptional_exits[i].op.value],
            MemberUpdateError::kCatchState);
    exceptions[g.exceptional_exits[i].op.value] = i;
  }
  std::size_t kept = 0;
  for (auto& mutation : out.updates) {
    // An enclosing call evaluates its member Reference before evaluating
    // arguments. A previously completed mutation can supply a saved value,
    // but folding that mutation into an argument would move Get and Set.
    const auto& read = g.ops[mutation.read.value];
    if (!order.Before(g, mutation.callee, read.block, read.order)) continue;
    // A shared base or key already saved before the outer lookup remains
    // a read of that snapshot. Moving its producer into the argument would
    // reorder it across GetValue. Only moved inputs belong to this interval.
    const auto& lookup = g.ops[mutation.callee.value];
    std::erase_if(mutation.inputs, [&](const auto& input) {
      if (!input.moved || !order.Before(g, input.producer, lookup.block, lookup.order)) return false;
      const auto& placement = p.operations[input.producer.value];
      if (placement.kind != EvaluationKind::kRoot || !placement.temporary) return false;
      if (saved) saved->push_back({mutation.write, input});
      return true;
    });
    std::array<OpId, kMemberInputs + kMemberPorts> chain{};
    std::size_t count = 0;
    for (const auto& input : mutation.inputs)
      if (input.use == mutation.base || input.use == mutation.key)
        chain[count++] = input.producer;
    chain[count++] = mutation.read;
    if (mutation.conversion) chain[count++] = *mutation.conversion;
    for (const auto& input : mutation.inputs)
      if (input.use == mutation.rhs) chain[count++] = input.producer;
    chain[count++] = mutation.calculation;
    chain[count++] = mutation.write;
    bool valid = true;
    for (std::size_t i = 1; i < count; ++i) {
      valid &= order->after[chain[i - 1].value] == chain[i] &&
               order->before[chain[i].value] == EffectPredecessor{chain[i - 1]};
    }
    if (!valid) continue;
    mutation.first = chain[0];
    for (std::size_t i = 0; i < count; ++i) {
      by_root[chain[i].value] = kept;
    }
    BindPorts(g, *order.operator->(), exceptions, mutation);
    if (kept != std::size_t(&mutation - out.updates.data()))
      out.updates[kept] = std::move(mutation);
    ++kept;
  }
  out.updates.resize(kept);
  if (!kept) return {};
  std::vector<std::uint8_t> bad;
  bad.resize(kept);
  if (p.flow == EvaluationFlow::kPhased) {
    PhaseCorridors corridors(g, p);
    for (std::size_t i = 0; i < g.ops.size(); ++i) {
      if (!by_root[roots[i].value]) continue;
      const auto candidate = *by_root[roots[i].value];
      auto& update = out.updates[candidate];
      if (g.ops[i].life == ValueLife::kLive &&
          (HasOrderedEffect(g.ops[i]) ||
           anchors[i] == ExecutionAnchor::kRequired)) {
        const OpId operation{static_cast<std::uint32_t>(i)};
        bad[candidate] |= corridors.HasCatchCopies(operation) ||
            (g.ops[i].exceptional == ExceptionalCompletion::kMayThrow &&
             !corridors.SameCatch(operation, update.write));
        // The original inline forest already owns a reference input's
        // eager children. Include its earlier events in the same interval.
        if (PhaseCorridors::Event(g.ops[i], p.operations[i]) &&
            corridors.BeforeInSequence(operation, update.first))
          update.first = operation;
      }
    }
    if (p.phase_selection_placement != PhaseSelectionPlacement::kStatements)
      for (std::size_t i = 0; i < out.updates.size(); ++i) {
        const auto& update = out.updates[i];
        if (bad[i] || !update.result) continue;
        const auto& result = g.uses[update.result->value];
        if (result.owner == decltype(OperandUse::owner){update.call} &&
            result.role == OperandRole::kArgument &&
            !corridors.BeforeInSequence(update.write, update.call)) {
          out.revisit_argument_selections = true;
          break;
        }
      }
  }
  std::vector<std::optional<OpId>> root_write;
  root_write.resize(g.ops.size());
  kept = 0;
  for (std::size_t i = 0; i < out.updates.size(); ++i) {
    auto& update = out.updates[i];
    if (bad[i]) continue;
    for (const auto& port : update.ports) {
      Require(!out.events[port.operation.value]);
      out.events[port.operation.value] = update.write;
    }
    Require(update.result.has_value());
    Require(!out.results[update.result->value]);
    out.results[update.result->value] = update.write;
    const auto& write = g.ops[update.write.value];
    out.wires[write.first_use.value] = 1;
    if (update.key) out.wires[write.first_use.value + 1] = 1;
    for (const auto& input : update.inputs)
      if (input.moved) out.moves[input.producer.value] = input.use;
    for (const auto& port : update.ports)
      root_write[port.operation.value] = update.write;
    for (const auto& input : update.inputs)
      root_write[input.producer.value] = update.write;
    if (kept != i) out.updates[kept] = std::move(update);
    ++kept;
  }
  out.updates.resize(kept);
  if (!kept) return {};
  for (std::size_t i = 0; i < g.ops.size(); ++i) {
    out.owned[i] = root_write[roots[i].value];
  }
  if (normal) {
    const EvaluationSequence sequence(g, p);
    const auto indexed = IndexModuleEvaluations(g, p.modules);
    if (const auto* error = std::get_if<EvaluationFailure>(&indexed)) throw *error;
    const auto& modules = std::get<ModuleEvaluationIndex>(indexed);
    PhaseArena census;
    std::pmr::vector<std::uint8_t> allocations(g.ops.size(), &census);
    if (p.literals) for (const auto& object : p.literals->objects) {
      allocations[object.allocation.value] = 1;
    }
    const auto visible = IndexEvaluationUses(census, g, p, modules, allocations,
        EvaluationMemberOwners(p), p.cells ? &*p.cells : nullptr,
        p.receiver_guards);
    if (!references) references.emplace(g, p, member_calls);
    enum class ReferenceMotion : std::uint8_t { kNone, kConstruction, kActive };
    std::pmr::vector<ReferenceMotion> motion(g.ops.size(), &census);
    out.reference_moves.resize(g.ops.size());
    // The mutation owns Get, conversion and Set. An argument with staged
    // definitions still needs the literal Reference proof to own the
    // allocation, each field and every intervening effect as one interval.
    // Keep the ordinary callee at GetValue until that proof runs. Use the
    // original construction ancestry on replay even if it has since fused.
    if (p.literals) for (const auto& object : p.literals->objects) {
      if (object.form != LiteralForm::kStatements) continue;
      const auto call = references->ArgumentCall(object.allocation);
      if (!call || !member_reads[call->value]) continue;
      const auto commit = p.literals->definitions[object.first + object.count - 1];
      if (sequence.Before(*member_reads[call->value], commit) && sequence.Before(commit, *call))
        motion[call->value] = ReferenceMotion::kConstruction;
    }
    for (const auto& update : out.updates) {
      if (motion[update.call.value] == ReferenceMotion::kConstruction) continue;
      motion[update.call.value] = ReferenceMotion::kActive;
      // A selection between GetValue and Call needs its checked branch
      // interval. Only the straight-line sequence owns a move here.
      // Explicit calls can retain their original callee read. Let snapshot
      // planning move it together with a later saved receiver, or keep both
      // reads at their roots. Forcing only this read inline breaks replay.
      if (p.receiver_uses != ReceiverUses::kExplicit && sequence.Before(update.callee, update.call))
        out.reference_moves[update.callee.value] = g.ops[update.call.value].first_use;
    }
    // The eager forest identifies the actual use to move. Only values first
    // produced between this callee and invocation participate. The common
    // forward verifier checks their effect order and independent references.
    for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
      const auto [occurrence, multiple] = visible[i];
      if (!occurrence || multiple || out.owned[i]) continue;
      const auto& use = g.uses[occurrence->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (!owner) continue;
      const auto call = references->ArgumentCall(use);
      if (!call || motion[call->value] != ReferenceMotion::kActive) continue;
      if (!sequence.Before(*member_reads[call->value], OpId{i}) ||
          !sequence.Before(OpId{i}, *owner)) continue;
      const auto shape = DescribeEvaluation(g.ops[owner->value].operation);
      if (!shape || shape->NeedsSnapshot(p, *owner, use.role) ||
          PredicateSnapshot(g, g.ops[owner->value], use.operand)) continue;
      const auto placement = BeforeLogicalFusion(g, p, i);
      const bool inline_here = placement.kind == EvaluationKind::kInline && placement.consumer == occurrence;
      const bool snapshot = placement.kind == EvaluationKind::kRoot &&
          (placement.temporary == TemporaryReason::kEffectSnapshot ||
           placement.temporary == TemporaryReason::kCrossRegionValue);
      if (inline_here || snapshot) out.reference_moves[i] = occurrence;
    }
  }
  return out;
}
}  // namespace
MemberUpdatePlan DiscoverMemberUpdates(const ValueProgram& g, const EvaluationPlan& p) {
  return DiscoverUpdates(g, p, nullptr);
}
void BuildMemberUpdates(const ValueProgram& g, EvaluationPlan& p) {
  std::vector<SavedReferenceInput> saved;
  auto discovered = DiscoverUpdates(g, p, &saved);
  p.member_updates.reset();
  if (discovered.updates.empty()) return;
  auto owned = std::make_shared<MemberUpdatePlan>(std::move(discovered));
  p.member_updates = std::move(owned);
  // The exact Get/Set pair now has one visible read. Reclassify only
  // accepted updates; rejected candidates still have both original uses.
  for (const auto& [write, input] : saved) {
    if (MemberUpdates(p).events[write.value] != write) continue;
    auto& placement = p.operations[input.producer.value];
    Require(placement.kind == EvaluationKind::kRoot);
    placement.temporary = RootTemporaryReason(g, p, input.producer, {input.use});
  }
  auto& prefixes = p.argument_prefixes;
  bool transferred_prefix = false;
  for (const auto& update : MemberUpdates(p).updates) {
    p.operations[update.read.value] = {
        EvaluationKind::kInline,
        g.ops[update.conversion.value_or(update.calculation).value].first_use,
        {}};
    if (update.conversion)
      p.operations[update.conversion->value] = {
          EvaluationKind::kInline,
          g.ops[update.calculation.value].first_use,
          {}};
    p.operations[update.calculation.value] = {
        EvaluationKind::kInline,
        UseId{g.ops[update.write.value].first_use.value +
              g.ops[update.write.value].use_count - 1},
        {}};
    // An eager Reference can own a selected argument, but the original
    // incoming edge still owns the mutation result within that selection.
    p.operations[update.write.value] = {
        AssignmentResultKind(g.uses[update.result->value]), update.result, {}};
    // A provisional argument prefix can contain both the discarded Set
    // and snapshots feeding it. Transfer every port now executed by the
    // native update, leaving independent argument effects in order.
    const auto transfer = [&](OpId id) {
      if (!prefixes.Owns(id)) return;
      prefixes.owners[id.value].reset();
      transferred_prefix = true;
    };
    for (const auto& port : update.ports) transfer(port.operation);
    for (const auto& input : update.inputs)
      if (input.moved) transfer(input.producer);
  }
  if (transferred_prefix) {
    std::size_t next = 0;
    for (auto& range : prefixes.operands) {
      const auto original = range;
      range.first = next;
      for (std::size_t i = original.first; i < original.first + original.count; ++i) {
        const auto root = prefixes.roots[i];
        if (prefixes.Owns(root)) prefixes.roots[next++] = root;
      }
      range.count = next - range.first;
      if (!range.count) range.logical_reference = false;
    }
    prefixes.roots.resize(next);
    if (!next) prefixes = {};
  }
  for (std::size_t i = 0; i < MemberUpdates(p).moves.size(); ++i)
    if (MemberUpdates(p).moves[i]) {
      p.operations[i] = {
          EvaluationKind::kInline, MemberUpdates(p).moves[i], {}};
    }
  for (std::size_t i = 0; i < MemberUpdates(p).reference_moves.size(); ++i) {
    const auto move = MemberUpdates(p).reference_moves[i];
    if (!move) continue;
    // The checked Reference now owns this operand at its original use. Its
    // placement must no longer depend on the provisional argument snapshot
    // that the member update replaced with its native result.
    if (i < p.snapshot_operands.size()) p.snapshot_operands[i] = 0;
    p.operations[i] = {EvaluationKind::kInline, move, {}};
    const auto owner = std::get<OpId>(g.uses[move->value].owner);
    if (g.ops[i].block != g.ops[owner.value].block) {
      if (p.normal_expressions.empty()) p.normal_expressions.resize(g.ops.size());
      p.normal_expressions[i] = move;
    }
  }
}
void VerifyMemberUpdates(const ValueProgram& g, const EvaluationPlan& p) {
  if (MemberUpdates(p).updates.empty()) {
    Require(MemberUpdates(p).events.empty() &&
            MemberUpdates(p).results.empty() &&
            MemberUpdates(p).moves.empty() && MemberUpdates(p).wires.empty() &&
            MemberUpdates(p).reference_moves.empty() &&
            MemberUpdates(p).owned.empty());
    return;
  }
  const auto expected = DiscoverMemberUpdates(g, p);
  Require(expected.updates == MemberUpdates(p).updates &&
          expected.results == MemberUpdates(p).results &&
          expected.events == MemberUpdates(p).events &&
          expected.moves == MemberUpdates(p).moves &&
          expected.reference_moves == MemberUpdates(p).reference_moves &&
          expected.wires == MemberUpdates(p).wires &&
          expected.owned == MemberUpdates(p).owned);
  for (const auto& update : expected.updates) {
    Require(p.operations[update.read.value].kind == EvaluationKind::kInline &&
            p.operations[update.read.value].consumer ==
                g.ops[update.conversion.value_or(update.calculation).value]
                    .first_use);
    if (update.conversion)
      Require(p.operations[update.conversion->value].kind ==
                  EvaluationKind::kInline &&
              p.operations[update.conversion->value].consumer ==
                  g.ops[update.calculation.value].first_use);
    Require(p.operations[update.calculation.value].kind ==
                EvaluationKind::kInline &&
            p.operations[update.calculation.value].consumer ==
                UseId{g.ops[update.write.value].first_use.value +
                      g.ops[update.write.value].use_count - 1});
    Require(p.operations[update.write.value].kind == AssignmentResultKind(g.uses[update.result->value]) &&
            p.operations[update.write.value].consumer == update.result);
  }
  for (std::size_t i = 0; i < expected.moves.size(); ++i)
    if (expected.moves[i])
      Require(p.operations[i].kind == EvaluationKind::kInline &&
              p.operations[i].consumer == expected.moves[i]);
  for (std::size_t i = 0; i < expected.reference_moves.size(); ++i) {
    if (expected.reference_moves[i])
      Require(p.operations[i].kind == EvaluationKind::kInline &&
              p.operations[i].consumer == expected.reference_moves[i] &&
              (i >= p.snapshot_operands.size() || !p.snapshot_operands[i]));
  }
}
}  // namespace abcd::source

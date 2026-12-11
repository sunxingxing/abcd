// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "value_flow.h"
#include "phased_availability_scope.h"
#include "guarded_reads.h"
#include "value_use_topology.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/analysis/dominators.h"
#include "abcd/analysis/detail/prepaid_shared.h"
#include "abcd/analysis/environment_renewal.h"

namespace abcd::analysis {
namespace {
bool Boolean(UnaryOperator op) {
  using U = UnaryOperator;
  switch (op) {
    case U::kToBoolean: case U::kLogicalNot: case U::kFalseOrZero:
    case U::kTrueOrNonzeroNumber: return true;
    case U::kTemplateObject: case U::kToPropertyKey:
    case U::kLegacyNegate: case U::kNegate: case U::kBitNot: case U::kTypeOf: case U::kToNumber:
    case U::kToNumeric: case U::kIncrement: case U::kDecrement: return false;
  }
  return false;
}
bool Boolean(BinaryOperator op) {
  using B = BinaryOperator;
  switch (op) {
    case B::kEqual: case B::kNotEqual: case B::kLess: case B::kLessEqual:
    case B::kGreater: case B::kGreaterEqual: case B::kStrictEqual:
    case B::kStrictNotEqual: case B::kInstanceOf: case B::kIn: return true;
    case B::kAdd: case B::kSubtract: case B::kMultiply: case B::kDivide:
    case B::kRemainder: case B::kExponent: case B::kShiftLeft:
    case B::kShiftRightUnsigned: case B::kShiftRightSigned:
    case B::kBitAnd: case B::kBitOr: case B::kBitXor: return false;
  }
  return false;
}
bool IsBooleanLiteral(const ValueOperand& operand) {
  const auto* value = std::get_if<SpecialValue>(&operand);
  return value && (*value == SpecialValue::kTrue || *value == SpecialValue::kFalse);
}
}  // namespace

bool IsBooleanValue(const ValueProgram& graph, const ValueOperand& operand) {
  if (IsBooleanLiteral(operand)) return true;
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value || value->value >= graph.values.size()) return false;
  // Fresh common value flow carries exact Boolean through copies and unanimous
  // phi/SCC joins. This is a result fact only: scheduling still owns effects,
  // catch snapshots and execution count. Null's numeric 0/1 refinement is not
  // Boolean, so it must keep the original VM predicate semantics.
  const auto& definition = graph.values[value->value];
  if (definition.life != ValueLife::kLive) return false;
  if (definition.domain.IsBoolean()) return true;
  const auto* result = std::get_if<OpResult>(&definition.origin);
  if (!result || result->op.value >= graph.ops.size()) return false;
  const auto& op = graph.ops[result->op.value];
  if (op.life != ValueLife::kLive || op.result != *value) return false;
  if (const auto* unary = std::get_if<ValueUnary>(&op.operation)) return Boolean(unary->op);
  if (const auto* binary = std::get_if<ValueBinary>(&op.operation)) return Boolean(binary->op);
  return std::holds_alternative<ValueCopy>(op.operation) && op.use_count == 1 &&
      op.first_use.value < graph.uses.size() && IsBooleanLiteral(graph.uses[op.first_use.value].operand);
}

namespace {
using Error = ValueAvailabilityError;
void Require(bool condition, Error error) {
  if (!condition) throw error;
}
class FlowQuota {
 public:
  explicit FlowQuota(SemanticBudget budget) : remaining_(budget) {}
  void Work(std::uint64_t count = 1) {
    Require(count <= remaining_.work, Error::kWorkLimit);
    remaining_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    Require(count <= remaining_.bytes / width, Error::kResourceLimit);
    remaining_.bytes -= count * width;
  }
  template <typename T> void Reserve(std::vector<T>& items, std::size_t count) {
    Require(count <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    Admit(count, sizeof(T));
    items.reserve(count);
    if (items.capacity() > count) Admit(items.capacity() - count, sizeof(T));
  }
  SemanticBudget Remaining() const { return remaining_; }
 private:
  SemanticBudget remaining_;
};
struct PhiKey {
  ValueId phi;
  std::optional<EdgeId> edge;  // Absence is MethodEntry, not a fabricated edge.
  auto operator<=>(const PhiKey&) const = default;
};

// Validate the original SSA control and count each incoming edge for Phi arity.
std::vector<std::size_t> ReadPredecessors(const ValueProgram& graph, FlowQuota& quota) {
  Require(!graph.blocks.empty(), Error::kInvalidGraph);
  const bool phased = !graph.phases.empty();
  Require(!phased || graph.phases.front().phase == ExceptionPhase::kBefore,
          Error::kInvalidGraph);
  std::vector<std::size_t> predecessors;
  quota.Reserve(predecessors, graph.blocks.size());
  quota.Work(graph.blocks.size());
  predecessors.resize(graph.blocks.size());
  std::size_t next_op = 0;
  std::size_t next_edge = 0;
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
    quota.Work();
    const auto& block = graph.blocks[b];
    Require(block.first_op.value == next_op &&
        block.op_count <= graph.ops.size() - next_op &&
        block.first_edge.value == next_edge &&
        block.edge_count <= graph.edges.size() - next_edge &&
        block.edge_count <= kMaxNormalSuccessors, Error::kInvalidGraph);
    std::optional<OpId> last;
    const ValuePhaseSite* phase = phased ? &graph.phases[b] : nullptr;
    if (phase) {
      quota.Work();
      switch (phase->phase) {
        case ExceptionPhase::kBefore:
          Require(block.op_count == 1 && phase->operation == block.first_op,
                  Error::kInvalidGraph);
          break;
        case ExceptionPhase::kCommit:
          Require(block.op_count == 0 && phase->operation &&
              phase->operation->value < graph.ops.size(), Error::kInvalidGraph);
          break;
        case ExceptionPhase::kCatch:
          Require(block.op_count == 0 && !phase->operation, Error::kInvalidGraph);
          break;
        default: throw Error::kInvalidGraph;
      }
      if (phase->operation) {
        const auto& op = graph.ops[phase->operation->value];
        const bool reset = graph.environment_renewal &&
            graph.environment_renewal->proof.ResetTransport(InstructionId{phase->instruction.value}) &&
            op.origin.value < graph.origins.size() &&
            graph.origins[op.origin.value].disposition == OriginDisposition::kElidedResetTransport &&
            op.exceptional == ExceptionalCompletion::kImpossible;
        Require((op.life == ValueLife::kLive || phase->reachability == PhaseReachability::kUnreachable || reset) &&
            op.origin.value < graph.origins.size() &&
            graph.origins[op.origin.value].site == phase->instruction &&
            op.block.value < graph.phases.size(), Error::kInvalidGraph);
        const auto& before = graph.phases[op.block.value];
        Require(before.phase == ExceptionPhase::kBefore &&
            before.operation == phase->operation, Error::kInvalidGraph);
      }
    }
    for (std::uint32_t order = 0; order < block.op_count; ++order) {
      quota.Work();
      const auto index = next_op + order;
      const auto& op = graph.ops[index];
      Require(op.block.value == b && op.order == order, Error::kInvalidGraph);
      if (op.life != ValueLife::kLive) continue;
      if (const auto* thrown = std::get_if<ValueThrow>(&op.operation)) {
        Require(op.exceptional == ExceptionalCompletion::kAlwaysThrow && !op.result &&
            op.use_count == (thrown->kind == ThrowKind::kValue ? 1U : 0U), Error::kInvalidTerminator);
        const bool tdz = thrown->kind == ThrowKind::kNamedTdz;
        Require(thrown->tdz_name.has_value() == tdz && (!tdz || (phased &&
            op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kGuard)),
            Error::kInvalidTerminator);
      }
      if (last) {
        const auto& prior = graph.ops[last->value];
        Require(!std::holds_alternative<ValueReturn>(prior.operation) &&
                !std::holds_alternative<ValueJump>(prior.operation) &&
                !std::holds_alternative<ValueBranch>(prior.operation) &&
                prior.exceptional != ExceptionalCompletion::kAlwaysThrow,
                Error::kInvalidTerminator);
      }
      last = OpId{static_cast<std::uint32_t>(index)};
    }
    next_op += block.op_count;
    for (std::uint8_t e = 0; e < block.edge_count; ++e) {
      quota.Work();
      const auto& edge = graph.edges[next_edge++];
      Require(edge.source.value == b && edge.successor == e &&
              edge.target.value < graph.blocks.size(), Error::kInvalidGraph);
      Require(edge.kind != FlowEdgeKind::kResume, Error::kResumeFlow);
      Require(edge.kind == FlowEdgeKind::kTaken || edge.kind == FlowEdgeKind::kFallthrough ||
              (phased && edge.kind == FlowEdgeKind::kException),
              Error::kInvalidGraph);
      ++predecessors[edge.target.value];
    }
    if (phase && phase->reachability == PhaseReachability::kUnreachable) {
      Require(block.edge_count == 0 && !last, Error::kUnreachableBlock);
      continue;
    }
    if (phase && phase->phase == ExceptionPhase::kBefore) {
      const auto& op = graph.ops[phase->operation->value];
      if (op.exceptional == ExceptionalCompletion::kAlwaysThrow) {
        Require(std::holds_alternative<ValueThrow>(op.operation) && block.edge_count <= 1,
            Error::kInvalidTerminator);
        if (block.edge_count != 0) {
          const auto& edge = graph.edges[block.first_edge.value];
          Require(edge.kind == FlowEdgeKind::kException &&
              graph.phases[edge.target.value].phase == ExceptionPhase::kCatch, Error::kInvalidGraph);
        }
        continue;
      }
      Require(block.edge_count >= 1, Error::kInvalidTerminator);
      const auto& normal = graph.edges[block.first_edge.value];
      const auto& commit = graph.phases[normal.target.value];
      Require(normal.kind == FlowEdgeKind::kFallthrough &&
          commit.phase == ExceptionPhase::kCommit && commit.operation == phase->operation,
          Error::kInvalidGraph);
      if (op.result) {
        const auto& result = std::get<OpResult>(graph.values[op.result->value].origin);
        Require(result.commit == normal.target, Error::kInvalidGraph);
      }
      if (block.edge_count == kMaxNormalSuccessors) {
        const auto& caught = graph.edges[block.first_edge.value + 1];
        Require(op.exceptional == ExceptionalCompletion::kMayThrow &&
            caught.kind == FlowEdgeKind::kException &&
            graph.phases[caught.target.value].phase == ExceptionPhase::kCatch,
            Error::kInvalidGraph);
      }
      continue;
    }
    if (phase) {
      for (std::uint8_t e = 0; e < block.edge_count; ++e) {
        quota.Work();
        const auto& edge = graph.edges[block.first_edge.value + e];
        Require(edge.kind != FlowEdgeKind::kException &&
            graph.phases[edge.target.value].phase == ExceptionPhase::kBefore,
            Error::kInvalidGraph);
        if (phase->phase == ExceptionPhase::kCatch)
          Require(phase->instruction == graph.phases[edge.target.value].instruction,
                  Error::kInvalidGraph);
      }
      if (phase->phase == ExceptionPhase::kCommit) last = phase->operation;
    }
    const auto* terminal = last ? &graph.ops[last->value] : nullptr;
    const bool returns = terminal && std::holds_alternative<ValueReturn>(terminal->operation);
    const bool jumps = terminal && std::holds_alternative<ValueJump>(terminal->operation);
    const bool branches = terminal && std::holds_alternative<ValueBranch>(terminal->operation);
    const bool throws = terminal && terminal->exceptional == ExceptionalCompletion::kAlwaysThrow;
    if (returns || throws) {
      Require(block.edge_count == 0, Error::kInvalidTerminator);
    } else if (branches) {
      Require(block.edge_count == kMaxNormalSuccessors &&
          graph.edges[block.first_edge.value].kind == FlowEdgeKind::kTaken &&
          graph.edges[block.first_edge.value + 1].kind == FlowEdgeKind::kFallthrough,
          Error::kInvalidTerminator);
    } else {
      Require(block.edge_count == 1 && graph.edges[block.first_edge.value].kind ==
          (jumps ? FlowEdgeKind::kTaken : FlowEdgeKind::kFallthrough),
          Error::kInvalidTerminator);
    }
  }
  Require(next_op == graph.ops.size() && next_edge == graph.edges.size(), Error::kInvalidGraph);
  return predecessors;
}

bool Available(const ValueProgram& graph, const DominatorTree& dominators,
               ValueId value, WorkBlockId block, std::uint32_t order) {
  const auto& definition = graph.values[value.value];
  if (std::holds_alternative<EntryDefinition>(definition.origin)) return true;
  if (const auto* result = std::get_if<OpResult>(&definition.origin)) {
    const auto& op = graph.ops[result->op.value];
    if (op.exceptional == ExceptionalCompletion::kAlwaysThrow) return false;
    if (result->commit)
      return dominators.Dominates({result->commit->value}, {block.value});
    if (op.block == block) return op.order < order;
    return dominators.Dominates({op.block.value}, {block.value});
  }
  if (const auto* caught = std::get_if<CatchDefinition>(&definition.origin))
    return dominators.Dominates({caught->block.value}, {block.value});
  const auto phi = std::get<PhiDefinition>(definition.origin);
  return dominators.Dominates({phi.block.value}, {block.value});
}
}  // namespace

bool ValueAvailableAt(const ValueProgram& graph, const DominatorTree& dominators,
                      ValueId value, WorkBlockId block, std::uint32_t order) {
  return Available(graph, dominators, value, block, order);
}

static std::variant<ValueFlowProof, ValueAvailabilityError> VerifyAvailability(
    const ValueProgram& graph, SemanticBudget budget) {
  try {
    FlowQuota quota{budget};
    quota.Admit(graph.uses.size(), sizeof(std::uint8_t));
    quota.Work(graph.values.size());
    quota.Work(graph.ops.size());
    quota.Work(graph.uses.size());
    quota.Work(graph.uses.size());
    quota.Work(graph.uses.size());
    const auto uses = VerifyValueUseTopology(graph, graph.uses.size());
    if (const auto* error = std::get_if<ValueGraphError>(&uses))
      throw *error == ValueGraphError::kResourceLimit ? Error::kResourceLimit : Error::kInvalidGraph;
    const auto predecessors = ReadPredecessors(graph, quota);
    const auto allowance = quota.Remaining();
    // Availability includes exception edges. Dominance borrows the same
    // validated topology without recoding it as a second normal-flow graph.
    auto built = BuildValueDominators(graph, {}, {allowance.bytes, allowance.work});
    auto* dominators = std::get_if<DominatorTree>(&built);
    if (!dominators) {
      const auto error = std::get<DominatorError>(built);
      if (error == DominatorError::kWorkLimit) return Error::kWorkLimit;
      if (error == DominatorError::kResourceLimit) return Error::kResourceLimit;
      return Error::kInvalidGraph;
    }
    quota.Work(dominators->work.steps);
    // Conservatively retain the builder's peak allocation charge, although its
    // temporary arrays have already been released. No independent full budget.
    quota.Admit(dominators->work.allocated_bytes, 1);
    for (std::size_t b = 0; b < dominators->nodes.size(); ++b) {
      quota.Work();
      const bool reachable = dominators->nodes[b].begin != 0;
      if (graph.phases.empty()) Require(reachable, Error::kUnreachableBlock);
      else Require(reachable == (graph.phases[b].reachability == PhaseReachability::kReachable),
          Error::kUnreachableBlock);
    }
    std::vector<PhiKey> keys;
    quota.Reserve(keys, std::get<ValueUseTopology>(uses).live_phi_inputs);
    for (const auto& use : graph.uses) {
      quota.Work();
      if (use.life != ValueLife::kLive) continue;
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (!value) continue;
      if (const auto* owner = std::get_if<OpId>(&use.owner)) {
        const auto& op = graph.ops[owner->value];
        Require(Available(graph, *dominators, *value, op.block, op.order),
                Error::kUnavailableValue);
      } else {
        const auto phi_owner = std::get<ValueId>(use.owner);
        const auto phi = std::get<PhiDefinition>(graph.values[phi_owner.value].origin);
        if (const auto* edge = std::get_if<EdgeId>(&*use.incoming)) {
          Require(edge->value < graph.edges.size(), Error::kInvalidPhi);
          const auto& incoming = graph.edges[edge->value];
          Require(incoming.target == phi.block, Error::kInvalidPhi);
          Require(Available(graph, *dominators, *value, incoming.source,
                            graph.blocks[incoming.source.value].op_count),
                  Error::kUnavailableValue);
          keys.push_back({phi_owner, *edge});
        } else {
          Require(phi.block.value == 0, Error::kInvalidPhi);
          Require(std::holds_alternative<EntryDefinition>(graph.values[value->value].origin),
                  Error::kUnavailableValue);
          keys.push_back({phi_owner, {}});
        }
      }
    }
    // Walk the sorted phi inputs against their definitions. Real edge IDs
    // distinguish parallel predecessors. Method entry has its own key.
    std::sort(keys.begin(), keys.end(), [&](const PhiKey& a, const PhiKey& b) {
      quota.Work();
      return a < b;
    });
    std::size_t next = 0;
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      quota.Work();
      const auto& value = graph.values[i];
      const auto* phi = std::get_if<PhiDefinition>(&value.origin);
      if (!phi || value.life != ValueLife::kLive) continue;
      const auto expected = predecessors[phi->block.value] + (phi->block.value == 0);
      Require(expected != 0 && expected <= keys.size() - next, Error::kInvalidPhi);
      for (std::size_t input = 0; input < expected; ++input, ++next) {
        quota.Work();
        Require(keys[next].phi.value == i && (input == 0 || keys[next] != keys[next - 1]),
                Error::kInvalidPhi);
      }
    }
    Require(next == keys.size(), Error::kInvalidPhi);
    return ValueFlowProof{graph.revision, graph.cfg_revision,
                          budget.work - quota.Remaining().work,
                          budget.bytes - quota.Remaining().bytes, std::move(*dominators)};
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

std::variant<ValueFlowProof, ValueAvailabilityError> VerifyValueFlow(
    const ValueProgram& graph, SemanticBudget budget) {
  if (!graph.phases.empty()) return Error::kInvalidGraph;
  return VerifyAvailability(graph, budget);
}

std::variant<PhasedValueFlowProof, ValueAvailabilityError> VerifyPhasedValueFlow(
    const ValueProgram& graph, SemanticBudget budget) {
  if (graph.phases.empty()) return Error::kInvalidGraph;
  const auto* scope = PhasedAvailabilityScope::active_;
  if (scope && &scope->graph_ == &graph && scope->dominators_) {
    if (scope->revision_ != graph.revision || scope->cfg_revision_ != graph.cfg_revision)
      return Error::kInvalidGraph;
    const auto count = scope->dominators_->nodes.size();
    if (count > budget.work) return Error::kWorkLimit;
    if (count > budget.bytes / sizeof(DominatorNode)) return Error::kResourceLimit;
    try {
      auto dominators = *scope->dominators_;
      const auto bytes = dominators.nodes.capacity() * sizeof(DominatorNode);
      if (bytes > budget.bytes) return Error::kResourceLimit;
      return PhasedValueFlowProof{scope->revision_, scope->cfg_revision_, count, bytes,
                                  std::move(dominators)};
    } catch (const std::bad_alloc&) {
      return Error::kResourceLimit;
    }
  }
  auto checked = VerifyAvailability(graph, budget);
  if (auto* proof = std::get_if<ValueFlowProof>(&checked))
    return PhasedValueFlowProof{proof->revision, proof->cfg_revision, proof->work, proof->allocated_bytes, std::move(proof->dominators)};
  return std::get<ValueAvailabilityError>(checked);
}

PhasedAvailabilityScope::PhasedAvailabilityScope(const ValueProgram& graph,
    SemanticBudget budget, const GuardedReads* guarded)
    : previous_(active_), graph_(graph), revision_(graph.revision), cfg_revision_(graph.cfg_revision) {
  if (const auto* shared = Find(graph)) {
    dominators_ = shared->dominators_;
    retained_bytes_ = shared->retained_bytes_;
    guarded_ = shared->guarded_;
  } else if (!graph.phases.empty()) {
    auto checked = VerifyAvailability(graph, budget);
    if (auto* proof = std::get_if<ValueFlowProof>(&checked)) {
      try {
        detail::IdfScratch storage(budget.bytes);
        retained_bytes_ = proof->dominators.nodes.capacity() * sizeof(DominatorNode);
        storage.Retain(retained_bytes_);
        dominators_ = std::allocate_shared<const DominatorTree>(
            detail::PrepaidSharedAllocator<DominatorTree>{storage, retained_bytes_},
            std::move(proof->dominators));
        owns_ = true;
        work_ = proof->work;
      } catch (const std::bad_alloc&) {
        retained_bytes_ = 0;
      }
    }
  }
  if (guarded && guarded->revision == revision_ && guarded->cfg_revision == cfg_revision_) guarded_ = guarded;
  active_ = this;
}
PhasedAvailabilityScope::~PhasedAvailabilityScope() { active_ = previous_; }
const PhasedAvailabilityScope* PhasedAvailabilityScope::Find(const ValueProgram& graph) {
  if (!active_ || &active_->graph_ != &graph || !active_->dominators_) return nullptr;
  return active_->revision_ == graph.revision && active_->cfg_revision_ == graph.cfg_revision ? active_ : nullptr;
}
std::shared_ptr<const DominatorTree> PhasedAvailabilityScope::ShareDominators(
    const ValueProgram& graph, std::size_t& retained_bytes) {
  const auto* scope = Find(graph);
  retained_bytes = scope ? scope->retained_bytes_ : 0;
  return scope ? scope->dominators_ : nullptr;
}
}  // namespace abcd::analysis

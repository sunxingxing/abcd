// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "value_operation.h"
#include <memory_resource>
#include "value_flow.h"
#include "phased_availability_scope.h"
#include "guarded_reads.h"
#include "method_analysis_context.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/analysis/dominators.h"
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
  return IsValueOperation<ValueCopy>(op.operation) && op.use_count == 1 &&
      op.first_use.value < graph.uses.size() && IsBooleanLiteral(graph.uses[op.first_use.value].operand);
}

namespace {
using Error = ValueAvailabilityError;
void Require(bool condition, Error error) {
  if (!condition) throw error;
}
struct PhiKey {
  ValueId phi;
  std::optional<EdgeId> edge;  // Absence is MethodEntry, not a fabricated edge.
  auto operator<=>(const PhiKey&) const = default;
};

// Validate the original SSA control and count each incoming edge for Phi arity.
void CheckControl(const ValueProgram& graph, const ValueProgram* original,
                  std::span<std::size_t> predecessors) {
  Require(!graph.blocks.empty(), Error::kInvalidGraph);
  const bool phased = !graph.phases.empty();
  Require(!phased || graph.phases.front().phase == ExceptionPhase::kBefore,
          Error::kInvalidGraph);
  if (original) {
    Require(graph.blocks.size() == original->blocks.size() &&
            graph.edges.size() == original->edges.size(), Error::kInvalidGraph);
  }
  Require(graph.blocks.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
  std::size_t next_op = 0;
  std::size_t next_edge = 0;
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
    const auto& block = graph.blocks[b];
    if (original) {
      const auto& prior = original->blocks[b];
      Require(block.first_edge == prior.first_edge && block.edge_count == prior.edge_count,
              Error::kInvalidGraph);
    }
    Require(block.first_op.value == next_op &&
        block.op_count <= graph.ops.size() - next_op &&
        block.first_edge.value == next_edge &&
        block.edge_count <= graph.edges.size() - next_edge &&
        block.edge_count <= kMaxNormalSuccessors, Error::kInvalidGraph);
    std::optional<OpId> last;
    const ValuePhaseSite* phase = phased ? &graph.phases[b] : nullptr;
    if (phase) {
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
        Require(!IsValueOperation<ValueReturn>(prior.operation) &&
                !IsValueOperation<ValueJump>(prior.operation) &&
                !IsValueOperation<ValueBranch>(prior.operation) &&
                prior.exceptional != ExceptionalCompletion::kAlwaysThrow,
                Error::kInvalidTerminator);
      }
      last = OpId{static_cast<std::uint32_t>(index)};
    }
    next_op += block.op_count;
    for (std::uint8_t e = 0; e < block.edge_count; ++e) {
      const auto& edge = graph.edges[next_edge++];
      Require(edge.source.value == b && edge.successor == e &&
              edge.target.value < graph.blocks.size(), Error::kInvalidGraph);
      Require(edge.kind != FlowEdgeKind::kResume, Error::kResumeFlow);
      Require(edge.kind == FlowEdgeKind::kTaken || edge.kind == FlowEdgeKind::kFallthrough ||
              (phased && edge.kind == FlowEdgeKind::kException),
              Error::kInvalidGraph);
      if (original) {
        const auto& prior = original->edges[next_edge - 1];
        Require(edge.target == prior.target && edge.kind == prior.kind, Error::kInvalidGraph);
      }
      if (!predecessors.empty()) ++predecessors[edge.target.value];
    }
    if (phase && phase->reachability == PhaseReachability::kUnreachable) {
      Require(block.edge_count == 0 && !last, Error::kUnreachableBlock);
      continue;
    }
    if (phase && phase->phase == ExceptionPhase::kBefore) {
      const auto& op = graph.ops[phase->operation->value];
      if (op.exceptional == ExceptionalCompletion::kAlwaysThrow) {
        Require(IsValueOperation<ValueThrow>(op.operation) && block.edge_count <= 1,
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
    const bool returns = terminal && IsValueOperation<ValueReturn>(terminal->operation);
    const bool jumps = terminal && IsValueOperation<ValueJump>(terminal->operation);
    const bool branches = terminal && IsValueOperation<ValueBranch>(terminal->operation);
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

static std::optional<Error> ValidateAvailability(const ValueProgram& graph,
    NormalFlowAnalysis& result, const ValueProgram* original = nullptr,
    const NormalFlowAnalysis* shared = nullptr) {
  try {
    const auto uses = VerifyValueUseTopology(graph);
    if (const auto* error = std::get_if<ValueGraphError>(&uses))
      throw *error == ValueGraphError::kResourceLimit ? Error::kResourceLimit : Error::kInvalidGraph;
    const bool needs_counts = std::get<ValueUseTopology>(uses).has_live_phi;
    if (needs_counts && (!shared || shared->predecessors.empty()))
      result.predecessors.resize(graph.blocks.size());
    // Compare candidate edges while validating the terminators and order.
    // Equal revisions alone never authorize a different graph to borrow.
    CheckControl(graph, original, result.predecessors);
    const auto& predecessors = shared && !shared->predecessors.empty()
        ? shared->predecessors : result.predecessors;
    if (!shared && !result.retained) {
      auto built = BuildValueDominators(graph, {});
      if (const auto* error = std::get_if<DominatorError>(&built)) {
        if (*error == DominatorError::kWorkLimit) return Error::kWorkLimit;
        if (*error == DominatorError::kResourceLimit) return Error::kResourceLimit;
        return Error::kInvalidGraph;
      }
      result.dominators = std::get<DominatorTree>(std::move(built));
    }
    const auto* dominators = shared ? &shared->Dominators() : &result.Dominators();
    for (std::size_t b = 0; b < dominators->nodes.size(); ++b) {
      const bool reachable = dominators->nodes[b].begin != 0;
      if (graph.phases.empty()) Require(reachable, Error::kUnreachableBlock);
      else Require(reachable == (graph.phases[b].reachability == PhaseReachability::kReachable),
          Error::kUnreachableBlock);
    }
    std::vector<PhiKey> keys;
    Require(std::get<ValueUseTopology>(uses).live_phi_inputs <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    keys.reserve(std::get<ValueUseTopology>(uses).live_phi_inputs);
    for (const auto& use : graph.uses) {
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
      return a < b;
    });
    std::size_t next = 0;
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      const auto& value = graph.values[i];
      const auto* phi = std::get_if<PhiDefinition>(&value.origin);
      if (!phi || value.life != ValueLife::kLive) continue;
      const auto expected = predecessors[phi->block.value] + (phi->block.value == 0);
      Require(expected != 0 && expected <= keys.size() - next, Error::kInvalidPhi);
      for (std::size_t input = 0; input < expected; ++input, ++next) {
        Require(keys[next].phi.value == i && (input == 0 || keys[next] != keys[next - 1]),
                Error::kInvalidPhi);
      }
    }
    Require(next == keys.size(), Error::kInvalidPhi);
    return {};
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

static std::variant<ValueFlowProof, ValueAvailabilityError> VerifyAvailability(
    const ValueProgram& graph) {
  NormalFlowAnalysis result;
  if (const auto error = ValidateAvailability(graph, result)) return *error;
  return ValueFlowProof{graph.revision, graph.cfg_revision, {}, {}, std::move(result.dominators)};
}

std::optional<ValueAvailabilityError> CheckNormalValueFlow(const ValueProgram& graph) {
  if (!graph.phases.empty()) return Error::kInvalidGraph;
  auto* scope = MethodAnalysisContext::Match(graph);
  if (scope && scope->normal_) return {};
  NormalFlowAnalysis result;
  if (scope) result.retained = scope->control_dominators_;
  if (const auto error = ValidateAvailability(graph, result)) return error;
  if (scope) scope->normal_.emplace(std::move(result));
  return {};
}

std::variant<const DominatorTree*, DominatorError>
MethodAnalysisContext::NormalPostdominators(const ValueProgram& graph,
                                             DominatorTree& standalone) {
  if (!graph.phases.empty()) return DominatorError::kInvalidEdge;
  auto* scope = Match(graph);
  if (scope && scope->postdominators_) return &*scope->postdominators_;
  auto result = BuildValuePostdominators(graph);
  if (const auto* error = std::get_if<DominatorError>(&result)) return *error;
  auto& tree = std::get<DominatorTree>(result);
  if (scope) return &scope->postdominators_.emplace(std::move(tree));
  standalone = std::move(tree);
  return &standalone;
}

std::variant<const EdgeDominance*, DominatorError>
MethodAnalysisContext::ExecutionIngress(const ValueProgram& graph, const DominatorTree& tree,
                                         EdgeDominance& standalone) {
  auto* scope = Match(graph);
  const bool owned = scope && (graph.phases.empty()
      ? scope->control_dominators_.get() == &tree ||
            (scope->normal_ && &scope->normal_->Dominators() == &tree)
      : scope->phased_ && scope->phased_->dominators_.get() == &tree);
  if (owned && scope->ingress_) return &*scope->ingress_;
  auto result = BuildValueEdgeDominance(graph, tree, {});
  if (const auto* error = std::get_if<DominatorError>(&result)) return *error;
  auto& index = std::get<EdgeDominance>(result);
  if (owned) return &scope->ingress_.emplace(std::move(index));
  standalone = std::move(index);
  return &standalone;
}

std::shared_ptr<const DominatorTree> MethodAnalysisContext::ShareNormalDominators(
    const ValueProgram& graph) {
  auto* scope = Match(graph);
  if (!scope || !scope->normal_) return {};
  auto& flow = *scope->normal_;
  if (!flow.retained)
    flow.retained = std::make_shared<const DominatorTree>(std::move(flow.dominators));
  return flow.retained;
}

const MethodAnalysisContext::CommitIndex* MethodAnalysisContext::Commits(
    const ValueProgram& graph) {
  auto* context = Match(graph);
  if (!context || graph.phases.empty() || graph.blocks.size() != graph.phases.size()) return nullptr;
  if (!context->commits_) {
    CommitIndex index(graph.ops.size());
    for (std::size_t b = 0; b < graph.phases.size(); ++b) {
      const auto& phase = graph.phases[b];
      if (phase.phase != ExceptionPhase::kCommit) continue;
      if (!phase.operation || phase.operation->value >= index.size() ||
          index[phase.operation->value] || b > std::numeric_limits<std::uint32_t>::max())
        return nullptr;
      index[phase.operation->value] = WorkBlockId{static_cast<std::uint32_t>(b)};
    }
    context->commits_.emplace(std::move(index));
  }
  return &*context->commits_;
}

std::variant<MethodOrder, ValueAvailabilityError> VerifyMethodOrder(const ValueProgram& graph) {
  try {
    MethodOrder result{&graph, graph.revision, graph.cfg_revision, {}, {}};
    if (!graph.phases.empty()) {
      result.shared = PhasedAvailabilityScope::ShareDominators(graph);
      if (!result.shared) {
        auto proof = VerifyPhasedValueFlow(graph);
        if (auto* error = std::get_if<ValueAvailabilityError>(&proof)) return *error;
        result.owned = std::move(std::get<PhasedValueFlowProof>(proof).dominators);
      }
    } else if (MethodAnalysisContext::ActiveFor(graph)) {
      if (auto error = CheckNormalValueFlow(graph)) return *error;
      result.shared = MethodAnalysisContext::ShareNormalDominators(graph);
    } else {
      auto proof = VerifyAvailability(graph);
      if (auto* error = std::get_if<ValueAvailabilityError>(&proof)) return *error;
      result.owned = std::move(std::get<ValueFlowProof>(proof).dominators);
    }
    return result;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
}

std::optional<ValueAvailabilityError> CheckValueOnlyRewrite(
    const ValueProgram& original, const ValueProgram& candidate) {
  if (!original.phases.empty() || !candidate.phases.empty() ||
      original.cfg_revision != candidate.cfg_revision) return Error::kInvalidGraph;
  const auto* scope = MethodAnalysisContext::Match(original);
  const auto* shared = scope && scope->normal_ ? &*scope->normal_ : nullptr;
  NormalFlowAnalysis independent;
  return ValidateAvailability(candidate, independent, &original, shared);
}

std::variant<ValueFlowProof, ValueAvailabilityError> VerifyValueFlow(
    const ValueProgram& graph) {
  if (!graph.phases.empty()) return Error::kInvalidGraph;
  return VerifyAvailability(graph);
}

std::variant<PhasedValueFlowProof, ValueAvailabilityError> VerifyPhasedValueFlow(
    const ValueProgram& graph) {
  if (graph.phases.empty()) return Error::kInvalidGraph;
  const auto* scope = PhasedAvailabilityScope::active_;
  if (scope && &scope->graph_ == &graph && scope->dominators_) {
    if (scope->revision_ != graph.revision || scope->cfg_revision_ != graph.cfg_revision)
      return Error::kInvalidGraph;
    try {
      auto dominators = *scope->dominators_;
      return PhasedValueFlowProof{scope->revision_, scope->cfg_revision_, {}, {},
                                  std::move(dominators)};
    } catch (const std::bad_alloc&) {
      return Error::kResourceLimit;
    }
  }
  auto checked = VerifyAvailability(graph);
  if (auto* proof = std::get_if<ValueFlowProof>(&checked))
    return PhasedValueFlowProof{proof->revision, proof->cfg_revision, proof->work, proof->allocated_bytes, std::move(proof->dominators)};
  return std::get<ValueAvailabilityError>(checked);
}

PhasedAvailabilityScope::PhasedAvailabilityScope(const ValueProgram& graph, const GuardedReads* guarded)
    : previous_(active_), graph_(graph), revision_(graph.revision), cfg_revision_(graph.cfg_revision) {
  if (const auto* shared = Find(graph)) {
    dominators_ = shared->dominators_;
    guarded_ = shared->guarded_;
  } else if (!graph.phases.empty()) {
    auto checked = VerifyAvailability(graph);
    if (auto* proof = std::get_if<ValueFlowProof>(&checked)) {
      try {
        dominators_ = std::make_shared<const DominatorTree>(std::move(proof->dominators));
      } catch (const std::bad_alloc&) {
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
    const ValueProgram& graph) {
  const auto* scope = Find(graph);
  return scope ? scope->dominators_ : nullptr;
}
}  // namespace abcd::analysis

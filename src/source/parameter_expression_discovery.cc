// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <utility>

#include "parameter_expression.h"
#include "tree_checks.h"
namespace abcd::source {
namespace {
using namespace analysis;
using E = ParameterExpressionError;
void Need(bool ok, E kind = E::kControl) {
  if (!ok) throw ParameterExpressionFailure{kind};
}
// Follow only single-entry, single-exit transfers on the supplied arm.
// Register moves already folded by SSA have no events. Never hide a load,
// guard, or effect here. The caller records exclusive block ownership.
template<class Visit>
std::optional<EdgeId> SuppliedInput(const ValueProgram& g,
    std::span<const std::uint32_t> pred, EdgeId edge, Visit visit) {
  while (edge.value < g.edges.size()) {
    const auto at = g.edges[edge.value].target;
    if (at.value >= pred.size()) return {};
    if (pred[at.value] == 2) return edge;
    if (pred[at.value] != 1 || !visit(at)) return {};
    const auto& block = g.blocks[at.value];
    if (block.edge_count != 1) return {};
    for (std::uint32_t n = 0; n < block.op_count; ++n) {
      const auto& op = g.ops[block.first_op.value + n];
      if (op.life != ValueLife::kLive) continue;
      if ((!std::holds_alternative<ValueNop>(op.operation) &&
           !std::holds_alternative<ValueJump>(op.operation)) ||
          op.result || op.use_count || op.normal != LanguageEffect::kNone ||
          op.before_throw != LanguageEffect::kNone ||
          op.exceptional != ExceptionalCompletion::kImpossible) return {};
    }
    edge = block.first_edge;
  }
  return {};
}
struct Discovery {
  const ValueProgram& g;
  const ParameterPlan& p;
  const CellPlan* cells;
  std::vector<std::uint32_t> pred, arm_generation;
  std::vector<std::uint8_t> seen;
  std::vector<std::optional<UseId>> phi_heads, phi_next;
  std::uint32_t generation = 0;
  const ValueOperand& Operand(const ValueOp& op, std::uint32_t n) {
    Need(n < op.use_count && op.first_use.value + n < g.uses.size());
    return g.uses[op.first_use.value + n].operand;
  }
  const ValueOp* Definition(const ValueOperand& value) {
    const auto* v = std::get_if<ValueId>(&value);
    if (!v || v->value >= g.values.size()) return nullptr;
    const auto* op = std::get_if<OpResult>(&g.values[v->value].origin);
    return op && op->op.value < g.ops.size() ? &g.ops[op->op.value] : nullptr;
  }
  std::uint32_t prefix_end = 0;
  std::optional<DefaultCandidate> Match(WorkBlockId entry) {
    Need(generation < UINT32_MAX);
    ++generation;
    auto header = entry;
    const ValueOp* branch = nullptr;
    while (true) {
      if (header.value >= g.blocks.size() || seen[header.value]) return {};
      seen[header.value] = 1;
      const auto& block = g.blocks[header.value];
      for (std::uint32_t n = 0; n < block.op_count; ++n) {
        const OpId id{block.first_op.value + n};
        if ((header.value == 0 && id.value < prefix_end) ||
            (cells && entry.value == 0 && ParameterEnvironmentOperation(g, id, p.formals.size()))) continue;
        const auto& op = g.ops[id.value];
        if (op.life != ValueLife::kLive ||
            std::holds_alternative<ValueNop>(op.operation))
          continue;
        if (!std::holds_alternative<ValueCopy>(op.operation) &&
            !std::holds_alternative<ValueBinary>(op.operation) &&
            !std::holds_alternative<ValueJump>(op.operation) &&
            !std::holds_alternative<ValueBranch>(op.operation) &&
            !(cells && std::holds_alternative<ValueLexicalLoad>(op.operation)))
          return {};
        branch = &op;
      }
      if (block.edge_count == 2) break;
      if (block.edge_count != 1) return {};
      header = g.edges[block.first_edge.value].target;
      if (header.value >= pred.size() || pred[header.value] != 1) return {};
    }
    const auto* b =
        branch ? std::get_if<ValueBranch>(&branch->operation) : nullptr;
    if (!b || branch->use_count != 1) return {};
    if (b->predicate != UnaryOperator::kTrueOrNonzeroNumber &&
        b->predicate != UnaryOperator::kFalseOrZero)
      return {};
    const auto* comparison = Definition(Operand(*branch, 0));
    const auto* binary =
        comparison ? std::get_if<ValueBinary>(&comparison->operation) : nullptr;
    if (!binary || comparison->use_count != 2 ||
        (binary->op != BinaryOperator::kStrictEqual &&
         binary->op != BinaryOperator::kStrictNotEqual))
      return {};
    std::optional<OpId> undefined;
    const auto is_undefined = [&](const ValueOperand& value) {
      if (const auto* v = std::get_if<SpecialValue>(&value))
        return *v == SpecialValue::kUndefined;
      const auto* op = Definition(value);
      if (!op || op->use_count != 1 ||
          !std::holds_alternative<ValueCopy>(op->operation))
        return false;
      const auto* literal = std::get_if<SpecialValue>(&Operand(*op, 0));
      if (!literal || *literal != SpecialValue::kUndefined) return false;
      undefined = OpId{static_cast<std::uint32_t>(op - g.ops.data())};
      return true;
    };
    const auto& lhs = Operand(*comparison, 0);
    const auto& rhs = Operand(*comparison, 1);
    const auto* value = std::get_if<ValueId>(is_undefined(lhs)   ? &rhs
                                             : is_undefined(rhs) ? &lhs
                                                                 : nullptr);
    if (!value || value->value >= g.values.size()) return {};
    std::optional<CellId> target;
    std::optional<DefaultCellStorage> storage;
    if (cells) {
      const auto* load = std::get_if<OpResult>(&g.values[value->value].origin);
      if (load && cells->operations[load->op.value] &&
          std::holds_alternative<ValueLexicalLoad>(g.ops[load->op.value].operation)) {
        target = cells->operations[load->op.value];
        const auto& cell = cells->cells[target->value];
        if (!cell.count || !std::holds_alternative<AllocatedCell>(cell.storage)) return {};
        const auto& first = cells->accesses[cell.first];
        if (first.kind != CellAccessKind::kStore || g.ops[first.operation.value].use_count != 1) return {};
        value = std::get_if<ValueId>(&Operand(g.ops[first.operation.value], 0));
        if (!value || value->value >= g.values.size()) return {};
        storage = DefaultCellStorage{first.operation, load->op, {}};
      }
    }
    const auto* origin =
        std::get_if<EntryDefinition>(&g.values[value->value].origin);
    const auto* parameter =
        origin ? std::get_if<ParameterEntry>(origin) : nullptr;
    if (!parameter || parameter->index >= p.formals.size() ||
        p.formals[parameter->index].entry != *value)
      return {};
    const auto& block = g.blocks[header.value];
    const bool taken = (binary->op == BinaryOperator::kStrictEqual) ==
                       (b->predicate == UnaryOperator::kTrueOrNonzeroNumber);
    const EdgeId first = block.first_edge, second{first.value + 1};
    const bool first_taken = g.edges[first.value].kind == FlowEdgeKind::kTaken;
    const auto missing = first_taken == taken ? first : second;
    const auto present = first_taken == taken ? second : first;
    const auto supplied = SuppliedInput(g, pred, present, [&](WorkBlockId block) {
      return !std::exchange(seen[block.value], 1);
    });
    if (!supplied) return {};
    const auto arm = g.edges[missing.value].target,
               join = g.edges[supplied->value].target;
    if (arm == join || join.value >= g.blocks.size() || pred[join.value] != 2)
      return {};
    auto at = arm;
    std::optional<EdgeId> merge;
    std::optional<OpId> last_result, commit;
    while (at != join) {
      if (at.value >= g.blocks.size() || seen[at.value] || pred[at.value] != 1)
        return {};
      seen[at.value] = 1;
      arm_generation[at.value] = generation;
      const auto& current = g.blocks[at.value];
      if (current.edge_count != 1) return {};
      for (std::uint32_t n = 0; n < current.op_count; ++n) {
        const auto id = OpId{current.first_op.value + n};
        const auto& op = g.ops[id.value];
        if (op.life == ValueLife::kLive && op.result) last_result = id;
        if (target && cells->operations[id.value] == target &&
            std::holds_alternative<ValueLexicalStore>(op.operation)) {
          if (commit || op.use_count != 1) return {};
          commit = id;
        }
      }
      merge = current.first_edge;
      at = g.edges[merge->value].target;
    }
    if (!merge || (storage && !commit)) return {};
    const auto compare =
                   OpId{static_cast<std::uint32_t>(comparison - g.ops.data())},
               test = OpId{static_cast<std::uint32_t>(branch - g.ops.data())};
    // Resolve the parameter's commit phi by its provided input, not by a VM
    // register or by requiring the join to have a particular physical layout.
    std::optional<ValueId> merged;
    std::optional<UseId> fallback;
    for (auto at = phi_heads[supplied->value]; at; at = phi_next[at->value]) {
      const auto& use = g.uses[at->value];
      const auto* owner = std::get_if<ValueId>(&use.owner);
      const auto* input = std::get_if<ValueId>(&use.operand);
      if (!input || *input != *value) continue;
      if (merged) return {};
      merged = *owner;
    }
    if (merged)
      for (auto at = phi_heads[merge->value]; at; at = phi_next[at->value]) {
        const auto& use = g.uses[at->value];
        const auto* owner = std::get_if<ValueId>(&use.owner);
        if (owner && *owner == *merged) {
          if (fallback) return {};
          fallback = *at;
        }
      }
    if (merged && !fallback) return {};
    if (storage && merged) return {};
    ValueOperand result = storage ? Operand(g.ops[commit->value], 0)
                          : merged ? g.uses[fallback->value].operand
                          : last_result
                              ? ValueOperand{*g.ops[last_result->value].result}
                              : ValueOperand{SpecialValue::kUndefined};
    const auto* root = Definition(result);
    const bool local = root && root->block.value < arm_generation.size() &&
                       arm_generation[root->block.value] == generation;
    if (!local && !fallback) return {};
    DefaultCandidate candidate{
        parameter->index,
        *value,
        merged,
        result,
        local ? OpId{static_cast<std::uint32_t>(root - g.ops.data())} : test,
        compare,
        test,
        header,
        arm,
        join,
        present,
        missing,
        *merge,
        undefined,
        {}};
    if (!local) candidate.input = fallback;
    candidate.prologue = entry;
    if (storage) {
      storage->commit = *commit;
      candidate.cell = storage;
    }
    return candidate;
  }
  DefaultCandidates Run(std::uint32_t length) {
    Need(p.revision == g.revision && p.cfg_revision == g.cfg_revision,
         E::kRevision);
    Need(!cells || (cells->revision == g.revision && cells->cfg_revision == g.cfg_revision &&
                    cells->operations.size() == g.ops.size()), E::kRevision);
    pred.resize(g.blocks.size());
    seen.resize(g.blocks.size());
    arm_generation.resize(g.blocks.size());
    phi_heads.resize(g.edges.size());
    phi_next.resize(g.uses.size());
    for (std::uint32_t i = 0; i < g.uses.size(); ++i) {
      const auto& u = g.uses[i];
      const auto* edge =
          u.incoming ? std::get_if<EdgeId>(&*u.incoming) : nullptr;
      if (u.life == ValueLife::kLive &&
          std::holds_alternative<ValueId>(u.owner) && edge) {
        Need(edge->value < phi_heads.size());
        phi_next[i] = phi_heads[edge->value];
        phi_heads[edge->value] = UseId{i};
      }
    }
    for (const auto& e : g.edges) {
      Need(e.target.value < pred.size());
      ++pred[e.target.value];
    }
    DefaultCandidates out;
    out.revision = g.revision;
    out.cfg_revision = g.cfg_revision;
    if (length >= p.formals.size() || g.blocks.empty()) return out;
    out.values.reserve(p.formals.size() - length);
    prefix_end = ParameterEnvironmentPrefixEnd(g, length);
    WorkBlockId at{0};
    std::uint32_t next = length;
    while (true) {
      auto candidate = Match(at);
      if (!candidate || candidate->parameter < next ||
          (out.values.empty() && candidate->parameter != length))
        break;
      out.values.push_back(*candidate);
      next = candidate->parameter + 1;
      at = candidate->join;
    }
    return out;
  }
};
}  // namespace
std::variant<DefaultCandidates, DefaultCandidateError>
FindParameterExpressionCandidates(const analysis::ValueProgram& g,
                                  const ParameterPlan& p, std::uint32_t length, const CellPlan* cells) {
  try {
    return Discovery{g, p, cells}.Run(length);
  } catch (const ParameterExpressionFailure& e) {
    return e.kind == E::kRevision ? DefaultCandidateError::kRevision
                                  : DefaultCandidateError::kInvalidGraph;
  } catch (TreeStructureError e) {
    return e == TreeStructureError::kWorkLimit
               ? DefaultCandidateError::kWorkLimit
               : DefaultCandidateError::kResourceLimit;
  } catch (const std::bad_alloc&) {
    return DefaultCandidateError::kResourceLimit;
  }
}
bool ParameterEnvironmentOperation(const ValueProgram& g, OpId id, std::uint32_t formals) {
  const auto& op = g.ops[id.value];
  if (op.life != ValueLife::kLive) return false;
  if (std::holds_alternative<ValueEnvironmentPush>(op.operation)) return !op.use_count;
  if (!std::holds_alternative<ValueLexicalStore>(op.operation) || op.use_count != 1 ||
      op.first_use.value >= g.uses.size()) return false;
  const auto* stored = std::get_if<ValueId>(&g.uses[op.first_use.value].operand);
  const auto* entry = stored && stored->value < g.values.size()
      ? std::get_if<EntryDefinition>(&g.values[stored->value].origin) : nullptr;
  const auto* parameter = entry ? std::get_if<ParameterEntry>(entry) : nullptr;
  return entry && !std::holds_alternative<UnknownEntry>(*entry) && (!parameter || parameter->index < formals);
}
std::uint32_t ParameterEnvironmentPrefixEnd(const ValueProgram& g, std::uint32_t length) {
  if (g.blocks.empty()) return 0;
  const auto& block = g.blocks[0];
  auto end = block.first_op.value;
  for (std::uint32_t n = 0; n < block.op_count; ++n) {
    const auto id = block.first_op.value + n;
    if (id >= g.ops.size()) break;
    const auto& op = g.ops[id];
    if (op.life != ValueLife::kLive || std::holds_alternative<ValueNop>(op.operation)) {
      continue;
    }
    if (!ParameterEnvironmentOperation(g, OpId{id}, length)) break;
    end = id + 1;
  }
  return end;
}
std::variant<ParameterRegions, ParameterExpressionFailure>
DeriveParameterRegions(const ValueProgram& g,
                       std::span<const DefaultCandidate> defaults) {
  try {
    std::vector<std::uint32_t> pred;
    std::vector<std::uint8_t> seen;
    pred.resize(g.blocks.size());
    seen.resize(g.blocks.size());
    for (const auto& e : g.edges) {
      Need(e.target.value < pred.size());
      ++pred[e.target.value];
    }
    ParameterRegions result;
    result.blocks.reserve(g.blocks.size());
    WorkBlockId expected{0};
    for (std::uint32_t i = 0; i < defaults.size(); ++i) {
      const auto& d = defaults[i];
      auto at = d.prologue.value_or(d.header);
      Need(at == expected);
      bool first = true;
      while (true) {
        Need(at.value < g.blocks.size() && !seen[at.value] &&
             pred[at.value] == (first ? (i ? 2U : 0U) : 1U));
        seen[at.value] = 1;
        result.blocks.push_back({at, i, ParameterRegionRole::kTest});
        first = false;
        const auto& block = g.blocks[at.value];
        if (at == d.header) {
          Need(block.edge_count == 2);
          break;
        }
        Need(block.edge_count == 1);
        at = g.edges[block.first_edge.value].target;
      }
      Need(d.present.value < g.edges.size() &&
           d.missing.value < g.edges.size() &&
           g.edges[d.present.value].source == d.header &&
           g.edges[d.missing.value].source == d.header &&
           g.edges[d.missing.value].target == d.arm);
      const auto supplied = SuppliedInput(g, pred, d.present, [&](WorkBlockId block) {
        if (seen[block.value]) return false;
        seen[block.value] = 1;
        result.blocks.push_back({block, i, ParameterRegionRole::kTest});
        return true;
      });
      Need(supplied && g.edges[supplied->value].target == d.join);
      result.supplied.push_back(*supplied);
      at = d.arm;
      std::optional<EdgeId> last;
      while (at != d.join) {
        Need(at.value < g.blocks.size() && !seen[at.value] &&
             pred[at.value] == 1);
        seen[at.value] = 1;
        result.blocks.push_back({at, i, ParameterRegionRole::kInitializer});
        const auto& block = g.blocks[at.value];
        Need(block.edge_count == 1);
        last = block.first_edge;
        at = g.edges[last->value].target;
      }
      Need(last && *last == d.merge && d.join.value < pred.size() &&
           pred[d.join.value] == 2);
      expected = d.join;
    }
    return result;
  } catch (const ParameterExpressionFailure& e) {
    return e;
  } catch (TreeStructureError e) {
    return ParameterExpressionFailure{e == TreeStructureError::kWorkLimit
                                          ? E::kWorkLimit
                                          : E::kResourceLimit};
  } catch (const std::bad_alloc&) {
    return ParameterExpressionFailure{E::kResourceLimit};
  }
}
}  // namespace abcd::source

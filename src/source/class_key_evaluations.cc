// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_key_evaluations.h"

#include "../analysis/value_edits.h"
#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
std::variant<std::vector<ClassKeyEvaluation>, MemberDefinitionError>
ProveClassKeyEvaluations(const analysis::ValueProgram& graph,
    std::span<const MemberDefinitionSite> definitions, std::span<const analysis::ValueId> canonical,
    const EffectOrder& order, analysis::SemanticBudget& budget) {
  using namespace analysis;
  using Error = MemberDefinitionError;
  const auto step = [&](std::uint64_t count = 1) {
    if (count > budget.work) throw Error::kWorkLimit;
    budget.work -= count;
  };
  const auto admit = [&](std::size_t count, std::size_t width) {
    if (count > budget.bytes / width) throw Error::kResourceLimit;
    budget.bytes -= count * width;
  };
  const auto reserve = [&]<class T>(std::vector<T>& values, std::size_t count) {
    admit(count, sizeof(T));
    values.reserve(count);
    admit(values.capacity() - count, sizeof(T));
  };
  try {
    std::vector<ClassKeyEvaluation> result;
    std::size_t count = 0;
    for (const auto& site : definitions) {
      step(); count += std::holds_alternative<ComputedMemberKey>(site.key);
    }
    if (!count) return result;

    struct KeyUse { std::optional<UseId> first; bool multiple = false; };
    std::vector<KeyUse> census;
    reserve(census, graph.values.size()); step(graph.values.size());
    census.resize(graph.values.size());
    for (std::size_t i = 0; i < graph.uses.size(); ++i) {
      step();
      const auto& use = graph.uses[i];
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (use.life != ValueLife::kLive || !value) continue;
      const auto root = canonical[value->value];
      if (const auto* phi = std::get_if<ValueId>(&use.owner)) {
        if (canonical[phi->value] == root) continue;
      } else {
        const auto& op = graph.ops[std::get<OpId>(use.owner).value];
        if (op.result && std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op) &&
            canonical[op.result->value] == root) continue;
      }
      auto& indexed = census[root.value];
      if (indexed.first) indexed.multiple = true;
      else indexed.first = UseId{static_cast<std::uint32_t>(i)};
    }

    struct Candidate {
      OpId creation;
      DefinitionOrder install_order;
      std::optional<ClassKeyEvaluation> key;
    };
    std::vector<Candidate> candidates;
    reserve(candidates, count);
    for (const auto& site : definitions) {
      step();
      const auto* key = std::get_if<ComputedMemberKey>(&site.key);
      if (!key) continue;
      auto& candidate = candidates.emplace_back(Candidate{site.creation, site.order, {}});
      const auto& use = graph.uses[key->use.value];
      const auto* value = std::get_if<ValueId>(&use.operand);
      if (!value) continue;
      const auto root = canonical[value->value];
      const auto& consumers = census[root.value];
      if (consumers.first != key->use || consumers.multiple) continue;
      const auto* origin = std::get_if<OpResult>(&graph.values[root.value].origin);
      if (!origin) continue;
      const auto& conversion = graph.ops[origin->op.value];
      const auto* unary = std::get_if<ValueUnary>(&conversion.operation);
      if (!unary || unary->op != UnaryOperator::kToPropertyKey) continue;
      if (conversion.use_count != 1 || conversion.result != root ||
          conversion.exceptional != ExceptionalCompletion::kMayThrow) return Error::kInput;
      const auto input = conversion.first_use;
      const auto& original_input = graph.uses[input.value];
      if (original_input.role != OperandRole::kInput || original_input.purpose != ReadPurpose::kOperand)
        return Error::kInput;
      if (const auto* input_value = std::get_if<ValueId>(&original_input.operand);
          input_value && !graph.values[input_value->value].domain.IsLanguage()) continue;
      const auto& creation = graph.ops[site.creation.value];
      // Before uses the conversion's successful commit in phased graphs.
      if (!order.Before(graph, origin->op, creation.block, creation.order)) continue;
      std::optional<ClassKeyPhases> phases;
      if (!graph.phases.empty()) {
        const auto exit = std::lower_bound(graph.exceptional_exits.begin(), graph.exceptional_exits.end(), origin->op,
            [&](const auto& entry, OpId wanted) { step(); return entry.op < wanted; });
        if (!origin->commit || exit == graph.exceptional_exits.end() || exit->op != origin->op ||
            exit->origin != conversion.origin || exit->before_throw != conversion.before_throw) return Error::kInput;
        phases = ClassKeyPhases{*origin->commit, exit->handler};
      }
      candidate.key = ClassKeyEvaluation{site.creation, site.definition, origin->op, key->use, input, phases};
    }

    std::sort(candidates.begin(), candidates.end(), [&](const auto& a, const auto& b) {
      step();
      return a.creation != b.creation ? a.creation < b.creation : a.install_order < b.install_order;
    });
    // Project selected execution events only. Skipped operand effects remain on
    // the original graph and must still be accounted for by the source tree.
    std::vector<ExecutionAnchor> anchors;
    const auto is_present = [](const auto& candidate) { return candidate.key.has_value(); };
    step(candidates.size());
    if (std::none_of(candidates.begin(), candidates.end(), is_present)) return result;
    reserve(anchors, graph.ops.size()); step(graph.ops.size());
    anchors.resize(graph.ops.size(), ExecutionAnchor::kNone);
    for (const auto& candidate : candidates) {
      step();
      if (!candidate.key) continue;
      anchors[candidate.creation.value] = ExecutionAnchor::kRequired;
      anchors[candidate.key->conversion.value] = ExecutionAnchor::kRequired;
    }
    const auto built = BuildExecutionAnchorOrder(graph, anchors, budget);
    if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
      if (*error == ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
      if (*error == ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
      return Error::kFlow;
    }
    const auto& sequence = std::get<ExecutionAnchorOrder>(built);
    admit(sequence.allocated_bytes, 1); step(sequence.work);
    reserve(result, count);
    for (std::size_t begin = 0; begin < candidates.size();) {
      const auto creation = candidates[begin].creation;
      auto end = begin;
      bool valid = true;
      do {
        step();
        const auto& current = candidates[end++].key;
        const auto* next = end < candidates.size() && candidates[end].creation == creation ? &candidates[end] : nullptr;
        valid &= current && (!next || next->key) &&
            sequence.next[current->conversion.value] == (next ? next->key->conversion : creation);
      } while (end < candidates.size() && candidates[end].creation == creation);
      if (valid) for (auto i = begin; i < end; ++i) {
        step(); result.push_back(*candidates[i].key);
      }
      begin = end;
    }
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_self.h"
#include "../analysis/value_edits.h"

#include <algorithm>
#include <new>
#include <stdexcept>

#include "effect_order.h"

namespace abcd::source {
std::variant<ClassSelfStores, ClassSelfError> FindClassSelfStores(
    const analysis::ValueProgram& graph, const analysis::ValueEnvironments& environments,
    const CellPlan& cells, std::span<const ClassInitializerCall> requested) {
  using namespace analysis;
  using Error = ClassSelfError;
  try {
    const auto require = [](bool condition, Error error) { if (!condition) throw error; };
    const auto array = [&]<class T>(std::vector<T>& values, std::size_t count) {
      values.resize(count);
    };
    const auto flow = BuildEffectOrder(graph);
    if (const auto* error = std::get_if<ValueAvailabilityError>(&flow)) {
      if (*error == ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
      if (*error == ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
      return Error::kFlow;
    }
    const auto& order = std::get<EffectOrder>(flow);

    // Phased plans carry exception topology and have their own verifier.
    const auto verified = graph.phases.empty() ? VerifyCellPlan(graph,environments,cells)
                                               : VerifyPhasedCellPlan(graph,environments,cells);
    if (const auto* error = std::get_if<CellError>(&verified)) {
      if (*error == CellError::kResourceLimit) return Error::kResourceLimit;
      if (*error == CellError::kWorkLimit) return Error::kWorkLimit;
      return Error::kCells;
    }
    auto found = FindClassInitializerCalls(graph);
    if (const auto* error = std::get_if<ClassInitializerError>(&found)) {
      if (*error == ClassInitializerError::kResourceLimit) return Error::kResourceLimit;
      if (*error == ClassInitializerError::kWorkLimit) return Error::kWorkLimit;
      return Error::kInput;
    }
    const auto& calls = std::get<ClassInitializerCalls>(found);

    std::vector<std::optional<OpId>> initializers;
    array(initializers,graph.ops.size());
    for (const auto& call : requested) {
      const auto known = std::lower_bound(calls.calls.begin(),calls.calls.end(),call.method,
          [&](const auto& candidate, auto id) { return candidate.method < id; });
      require(known != calls.calls.end() && *known == call && call.creation.value < initializers.size() &&
          !initializers[call.creation.value],Error::kInput);
      initializers[call.creation.value] = call.call;
    }
    ClassSelfStores result;
    result.stores.reserve(cells.cells.size());
    // CellPlan already groups accesses. Count writes once per group; no
    // per-class whole-graph walk and no guessing from a debug scope literal.
    for (std::size_t i = 0; i < cells.cells.size(); ++i) {
      const auto& cell = cells.cells[i];
      const auto* local = std::get_if<AllocatedCell>(&cell.storage);
      if (!local) continue;
      std::optional<OpId> store;
      bool multiple = false;
      for (std::uint32_t j = 0; j < cell.count; ++j) {
        const auto& access = cells.accesses[cell.first+j];
        if (access.kind != CellAccessKind::kStore) continue;
        if (store) multiple = true;
        else store = access.operation;
      }
      if (!store || multiple) continue;
      const auto& write = graph.ops[store->value];
      if (write.use_count != 1) continue;
      const auto* value = std::get_if<ValueId>(&graph.uses[write.first_use.value].operand);
      // Phased graphs may store a pure register copy of the class value.
      const auto stored = value ? std::optional{CopyRoot(graph, *value)} : std::nullopt;
      const auto* source = stored ? std::get_if<OpResult>(&graph.values[stored->value].origin) : nullptr;
      if (!source || !initializers[source->op.value]) continue;
      const auto& creation = graph.ops[source->op.value];
      const auto call = *initializers[source->op.value];
      const auto& invoke = graph.ops[call.value];
      if (!std::holds_alternative<ValueClassCreation>(creation.operation) ||
          !order.Before(graph,local->allocation,creation.block,creation.order) ||
          !order.Before(graph,source->op,write.block,write.order) ||
          !order.Before(graph,*store,invoke.block,invoke.order)) continue;
      // One effect corridor proves this allocation has no earlier exposure
      // before the class captures it. Heritage and computed keys can both
      // evaluate in the fresh frame (ClassDefinitionEvaluation). Ambient
      // effects cannot access it unless an operation captures or observes
      // it. The source scheduler still owns their placement and exceptions.
      if (creation.use_count != 1 || order->before[store->value] != EffectPredecessor{source->op} ||
          order->after[source->op.value] != *store) continue;
      bool linear = true;
      for (auto at = source->op;;) {
        const auto* previous = std::get_if<OpId>(&order->before[at.value]);
        if (!previous || order->after[previous->value] != at) { linear = false; break; }
        if (*previous == local->allocation) break;
        const auto& event = graph.ops[previous->value];
        const auto* read = std::get_if<ValueLexicalLoad>(&event.operation);
        if (ObservesValueEnvironment(event) && (!read || !read->address.depth.value)) {
          linear = false;
          break;
        }
        at = *previous;
      }
      if (!linear) continue;
      bool observed = false;
      for (std::uint32_t j = 0; j < cell.count; ++j) {
        const auto& access = cells.accesses[cell.first+j];
        if (access.kind != CellAccessKind::kLoad) continue;
        const auto& load = graph.ops[access.operation.value];
        if (!order.Before(graph,call,load.block,load.order)) observed = true;
      }
      if (observed) continue;
      result.stores.push_back({source->op,*store,call,CellId{static_cast<std::uint32_t>(i)},local->allocation});
    }
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

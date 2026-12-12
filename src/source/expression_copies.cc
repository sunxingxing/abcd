// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "assignment_values.h"
#include "evaluation_liveness.h"
#include "expression_copies.h"
#include "exception_result_stages.h"
#include "for_of_emission.h"
#include "for_in_emission.h"
#include "recovery_scratch.h"

#include <bit>
#include <limits>
#include <type_traits>

namespace abcd::source {
namespace {
using Error = ExpressionError;
void Require(bool valid, Error error) { if (!valid) throw error; }
class CopyExpressions {
 public:
  CopyExpressions(const analysis::ValueProgram& graph,
                  const EvaluationPlan& evaluation, ExpressionForest& forest,
                  FunctionOwnerId owner, CallableKind callable,
                  std::size_t& available, std::uint64_t work,
                  std::span<const std::uint8_t> selected_edges, const ExceptionResultStageIndex* results,
                  const ForOfEmissionView* iteration, const ForInEmissionView* enumeration)
      : graph_(graph),
        evaluation_(evaluation),
        forest_(forest),
        owner_(owner),
        callable_(callable),
        available_(available),
        work_(work),
        selected_edges_(selected_edges), results_(results), iteration_(iteration), enumeration_(enumeration) {}
  EdgeExpressions Normal(std::size_t b) {
    Step();
    const auto& bundle = evaluation_.phis->bundles[b];
    const auto* edge = std::get_if<analysis::EdgeId>(&bundle.incoming);
    Require(!edge || ((!iteration_ || !iteration_->exit_copies.Suppresses(*edge)) &&
        (!enumeration_ || !enumeration_->Suppresses(*edge))), Error::kOwnership);
    Require(!evaluation_.exceptions ||
        !std::holds_alternative<ThrowCopies>(evaluation_.exceptions->placements[b]), Error::kOwnership);
    const auto first = static_cast<std::uint32_t>(forest_.edge_assignments.size());
    const auto* steps = StepPlan(edge);
    const auto step = steps ? steps->At(*edge) : LoopStepEdge{};
    // Parallel-copy scheduling may erase every self-assignment on a loop
    // backedge. Retain its empty placement range, but do not create an orphan
    // syntax origin when no assignment expression will consume it.
    if (bundle.schedule.steps.empty() && !step.count) {
      return {bundle.incoming, first, 0};
    }
    const auto origin = Origin(edge ? TreeOrigin{EdgeOrigin{*edge}} : TreeOrigin{EntryOrigin{}});
    for (const auto& copy : bundle.schedule.steps) {
      Step();
      const auto* temporary = std::get_if<CopyTempId>(&copy.destination);
      const auto destination = temporary ? CycleSymbol(b, *temporary)
          : PhiSymbol(std::get<analysis::ValueId>(copy.destination));
      const auto* saved = std::get_if<CopyTempId>(&copy.source);
      const auto assignment = bundle.expression_input ? AssignmentProducer(evaluation_, *bundle.expression_input) : std::nullopt;
      if (assignment) Require(!saved && bundle.schedule.steps.size() == 1 &&
          forest_.operations[assignment->value].has_value(), Error::kOwnership);
      const auto source = assignment ? *forest_.operations[assignment->value] :
          saved ? Add(SymbolExpr{CycleSymbol(b, *saved)}, origin)
                : Operand(std::get<analysis::ValueOperand>(copy.source), origin);
      Push(forest_.edge_assignments, Add(AssignmentExpr{SymbolTarget{destination}, source}, origin));
    }
    for (std::uint32_t j = 0; j < step.count; ++j) {
      Step(); const auto& slot = steps->slots[step.first_slot + j];
      Require(slot.repeat_value.has_value(), Error::kOwnership);
      const auto source = Add(SymbolExpr{PhiSymbol(*slot.repeat_value)}, origin);
      Push(forest_.edge_assignments, Add(AssignmentExpr{SymbolTarget{SlotSymbol(slot.slot)}, source}, origin));
    }
    return {bundle.incoming, first, static_cast<std::uint32_t>(bundle.schedule.steps.size()) + step.count};
  }
  void Append() {
    if (!evaluation_.phis) return;
    for (std::size_t b = 0; b < evaluation_.phis->bundles.size(); ++b) {
      Step();
      const auto& bundle = evaluation_.phis->bundles[b];
      const auto* edge = std::get_if<analysis::EdgeId>(&bundle.incoming);
      if (edge && iteration_ && iteration_->exit_copies.Suppresses(*edge)) continue;
      if (edge && enumeration_ && enumeration_->Suppresses(*edge)) continue;
      if (edge && !selected_edges_.empty() && selected_edges_[edge->value]) continue;
      if (evaluation_.exceptions) {
        if (const auto* placement = std::get_if<ThrowCopies>(&evaluation_.exceptions->placements[b])) {
          if (!evaluation_.exception_emission.bundles.empty()) {
            if (const auto group = evaluation_.exception_emission.bundles[b]) {
              const auto& shared = evaluation_.exception_emission.groups[*group];
              if (shared.bundle == b) SharedStage(shared);
              continue;
            }
          }
          bool ordinary=false;
          for(std::size_t i=bundle.first;i<std::size_t(bundle.first)+bundle.count;++i) {
            Step();ordinary|=!ProtocolConsumedCopy(*evaluation_.exceptions,*evaluation_.phis,i) && !SavedResult(i);
          }
          if(ordinary) {
            const auto origin = Origin(edge ? TreeOrigin{EdgeOrigin{*edge}} : TreeOrigin{EntryOrigin{}});
            Stage(bundle, *placement, origin);
          }
          continue;
        }
      }
      Push(forest_.edges, Normal(b));
    }
    if (iteration_ && !iteration_->close_stages.before.empty()) CloseStages();
    if (enumeration_) EmitForwardedStages(enumeration_->stages);
    if (evaluation_.exceptions)
      for (const auto& commit : evaluation_.exceptions->commits) {
        if (iteration_ && iteration_->exit_copies.Private(commit.first)) continue;
        Commit(commit);
      }
  }
  std::uint64_t Remaining() const { return work_; }
 private:
  const LoopStepStages* StepPlan(const analysis::EdgeId* edge) const {
    if (!edge) return nullptr;
    const auto* iteration = iteration_ && iteration_->step_stages.At(*edge).count ? &iteration_->step_stages : nullptr;
    const auto* enumeration = enumeration_ && enumeration_->step_stages.At(*edge).count ? &enumeration_->step_stages : nullptr;
    Require(!iteration || !enumeration, Error::kOwnership);
    return iteration ? iteration : enumeration;
  }
  bool SavedResult(std::size_t copy) const {
    return results_ && results_->copies[copy].has_value();
  }
  void Step() { Require(work_ != 0, Error::kWorkLimit); --work_; }
  template <typename T> void Push(std::vector<T>& items, T value) {
    Require(items.size() < items.capacity(), Error::kResourceLimit);
    items.push_back(std::move(value));
  }
  ExprId Add(TreeExpression expression, TreeOriginId origin) {
    Step();
    Require(GrowSyntax(forest_.expressions, 1, available_), Error::kResourceLimit);
    const ExprId id{static_cast<std::uint32_t>(forest_.expressions.size())};
    Push(forest_.expressions, ExprNode{std::move(expression), origin});
    return id;
  }
  TreeOriginId Origin(TreeOrigin value) {
    Step();
    const TreeOriginId id{static_cast<std::uint32_t>(forest_.origins.size())};
    Push(forest_.origins, std::move(value));
    return id;
  }
  SymbolId CycleSymbol(std::size_t bundle, CopyTempId temporary) {
    Require(bundle < forest_.bindings.cycle_bases.size(), Error::kBinding);
    const auto base = forest_.bindings.cycle_bases[bundle];
    Require(base && base->value < forest_.bindings.symbols.size() &&
        temporary.value < forest_.bindings.symbols.size() - base->value, Error::kBinding);
    const SymbolId symbol{base->value + temporary.value};
    const auto* binding = std::get_if<CycleBinding>(&forest_.bindings.symbols[symbol.value]);
    Require(binding && binding->bundle == bundle && binding->temporary == temporary, Error::kBinding);
    return symbol;
  }
  SymbolId PhiSymbol(analysis::ValueId value) {
    Require(value.value < forest_.bindings.values.size(), Error::kBinding);
    const auto* symbol = std::get_if<SymbolId>(&forest_.bindings.values[value.value]);
    Require(symbol && symbol->value < forest_.bindings.symbols.size(), Error::kBinding);
    const auto* phi = std::get_if<PhiBinding>(&forest_.bindings.symbols[symbol->value]);
    Require(phi && phi->value == value, Error::kBinding);
    return *symbol;
  }
  SymbolId SlotSymbol(CatchSlotId slot) {
    Require(slot.value < forest_.bindings.catch_slots.size(), Error::kBinding);
    const auto symbol = forest_.bindings.catch_slots[slot.value];
    Require(symbol.value < forest_.bindings.symbols.size(), Error::kBinding);
    const auto* binding = std::get_if<CatchSlotBinding>(&forest_.bindings.symbols[symbol.value]);
    Require(binding && binding->slot == slot, Error::kBinding);
    return symbol;
  }
  ExprId Operand(const analysis::ValueOperand& operand, TreeOriginId origin) {
    // Most inputs read existing bindings. A checked sole-use tail expression
    // instead transfers ownership to this assignment without a snapshot.
    const auto resolved = ResolveEvaluationOperand(evaluation_, operand);
    const auto repeated = RepeatedEvaluationOperand(graph_, evaluation_, resolved);
    return std::visit([&](const auto& value) -> ExprId {
      using T = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<T, analysis::ValueId>) {
        Require(value.value < forest_.bindings.values.size(), Error::kBinding);
        const auto& binding = forest_.bindings.values[value.value];
        if (const auto* symbol = std::get_if<SymbolId>(&binding)) return Add(SymbolExpr{*symbol}, origin);
        const auto* producer = std::get_if<analysis::OpResult>(&graph_.values[value.value].origin);
        if (producer && evaluation_.operations[producer->op.value].kind == EvaluationKind::kPhiInput) {
          Require(forest_.operations[producer->op.value].has_value(), Error::kUnavailableValue);
          return *forest_.operations[producer->op.value];
        }
        // A spill move inside a for-of protocol event has no binding of its
        // own; the copy receives the value that move transports.
        if (producer && evaluation_.operations[producer->op.value].kind == EvaluationKind::kForOfEvent &&
            std::holds_alternative<analysis::ValueCopy>(graph_.ops[producer->op.value].operation)) {
          const auto& use = graph_.uses[graph_.ops[producer->op.value].first_use.value];
          return Operand(use.operand, origin);
        }
        if (std::holds_alternative<NewTargetEntryBinding>(binding)) return Add(NewTargetExpr{owner_}, origin);
        if (std::holds_alternative<UndefinedLocalBinding>(binding)) return Add(TreeLiteral{UndefinedLiteral{}}, origin);
        // The derived ABI entry is a value (undefined), whereas native this
        // is a checked read. Phi edges obey the same distinction as operands.
        if (std::holds_alternative<ReceiverEntryBinding>(binding) &&
            callable_ == CallableKind::kDerivedConstructor)
          return Add(TreeLiteral{UndefinedLiteral{}}, origin);
        Require(std::holds_alternative<ReceiverEntryBinding>(binding) ||
            std::holds_alternative<NativeReceiverBinding>(binding), Error::kUnavailableValue);
        return Add(ThisExpr{owner_}, origin);
      } else if constexpr (std::is_same_v<T, analysis::IntegerLiteral>) {
        return Add(TreeLiteral{IntegerLiteral{value.value}}, origin);
      } else if constexpr (std::is_same_v<T, analysis::Float64Bits>) {
        return Add(TreeLiteral{NumberLiteral{value.value}}, origin);
      } else {
        static_assert(std::is_same_v<T, analysis::SpecialValue>);
        switch (value) {
          case analysis::SpecialValue::kUndefined: return Add(TreeLiteral{UndefinedLiteral{}}, origin);
          case analysis::SpecialValue::kNull: return Add(TreeLiteral{NullLiteral{}}, origin);
          case analysis::SpecialValue::kTrue: return Add(TreeLiteral{BooleanLiteral{true}}, origin);
          case analysis::SpecialValue::kFalse: return Add(TreeLiteral{BooleanLiteral{false}}, origin);
          case analysis::SpecialValue::kNaN:
            return Add(TreeLiteral{NumberLiteral{std::bit_cast<std::uint64_t>(
                std::numeric_limits<double>::quiet_NaN())}}, origin);
          case analysis::SpecialValue::kInfinity:
            return Add(TreeLiteral{NumberLiteral{std::bit_cast<std::uint64_t>(
                std::numeric_limits<double>::infinity())}}, origin);
        }
        throw Error::kUnsupportedOperation;
      }
    }, repeated.value_or(resolved));
  }
  void SharedStage(const StageGroup& group) {
    const auto& original = std::get<ThrowCopies>(evaluation_.exceptions->placements[group.bundle]);
    std::uint32_t count = group.count;
    if (results_) {
      count = 0;
      for (std::uint32_t j = 0; j < group.count; ++j) {
        Step(); const auto slot = evaluation_.exception_emission.assignments[group.first + j].slot;
        count += !results_->saved_slots[slot.value];
      }
    }
    if (!count) return;
    const auto origin = Origin(EdgeOrigin{original.edge});
    const auto first = static_cast<std::uint32_t>(forest_.throw_assignments.size());
    for (std::uint32_t j = 0; j < group.count; ++j) {
      Step(); const auto& assignment = evaluation_.exception_emission.assignments[group.first + j];
      if (results_ && results_->saved_slots[assignment.slot.value]) continue;
      const auto source = Operand(assignment.source, origin);
      Push(forest_.throw_assignments, Add(AssignmentExpr{SymbolTarget{SlotSymbol(assignment.slot)}, source}, origin));
    }
    Push(forest_.throws, ThrowExpressions{ThrowCopies{original.edge, group.entry, group.handler},
        group.root, first, count});
  }
  void Stage(const PhiBundle& bundle, ThrowCopies placement, TreeOriginId origin) {
    const auto first = static_cast<std::uint32_t>(forest_.throw_assignments.size());
    for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
      Step();
      if(ProtocolConsumedCopy(*evaluation_.exceptions,*evaluation_.phis,i) || SavedResult(i))continue;
      const auto slot = evaluation_.exceptions->staging[i];
      Require(slot.has_value(), Error::kBinding);
      const auto source = Operand(evaluation_.phis->copies[i].source, origin);
      Push(forest_.throw_assignments, Add(AssignmentExpr{SymbolTarget{SlotSymbol(*slot)}, source}, origin));
    }
    Push(forest_.throws, ThrowExpressions{placement, placement.operation, first,
        static_cast<std::uint32_t>(forest_.throw_assignments.size())-first});
  }
  void CloseStages() {
    const auto& plan = iteration_->close_stages;
    const auto emit = [&](ControlId unit, std::optional<analysis::OpId> operation,
                          std::optional<analysis::OpId> execution = {}) {
      const auto& range = plan.entries[unit.value];
      if (!range.count) return;
      const auto close = iteration_->StageEntry(unit);
      const auto origin = Origin(EdgeOrigin{close.edge});
      const auto first = static_cast<std::uint32_t>(forest_.throw_assignments.size());
      for (auto i = range.first; i < range.first + range.count; ++i) {
        Step();
        const auto& row = plan.assignments[i];
        const auto source = Operand(row.source, origin);
        const auto root = Add(AssignmentExpr{SymbolTarget{SlotSymbol(row.slot)}, source}, origin);
        if (operation) Push(forest_.throw_assignments, root);
        else forest_.close_assignments[i] = root;
      }
      if (operation) Push(forest_.throws, ThrowExpressions{
          {close.edge, *operation, graph_.edges[close.edge.value].target}, execution.value_or(*operation), first, range.count});
    };
    for (std::uint32_t i = 0; i < plan.before.size(); ++i) {
      Step(); if (const auto* site = iteration_->SourceStage(analysis::OpId{i})) emit(site->unit, analysis::OpId{i}, site->execution);
    }
    for (std::uint32_t i = 0; i < plan.transfers.size(); ++i) {
      Step(); if (plan.transfers[i]) emit(ControlId{i}, {});
    }
  }
  void EmitForwardedStages(const ForwardedStages& plan) {
    for (std::uint32_t i = 0; i < plan.before.size(); ++i) {
      Step(); const auto& site = plan.before[i]; if (!site) continue;
      const auto origin = Origin(EdgeOrigin{site->entry});
      const auto first = static_cast<std::uint32_t>(forest_.throw_assignments.size());
      for (const auto& row : std::span{plan.assignments}.subspan(site->first, site->count)) {
        Step(); const auto source = Operand(row.source, origin);
        Push(forest_.throw_assignments, Add(AssignmentExpr{SymbolTarget{SlotSymbol(row.slot)}, source}, origin));
      }
      const analysis::OpId operation{i};
      Push(forest_.throws, ThrowExpressions{{site->entry, operation, site->handler}, operation, first, site->count});
    }
  }
  void Commit(const CatchCommit& commit) {
    Step();
    Require(commit.block.value < graph_.blocks.size() &&
        graph_.phases[commit.block.value].phase == analysis::ExceptionPhase::kCatch, Error::kBinding);
    const auto& block = graph_.blocks[commit.block.value];
    Require(block.edge_count == 1, Error::kOrigin);
    // Catch has no instruction PC. Its only outgoing edge is the synthetic
    // binding/commit boundary; the handler's first instruction keeps its own PC.
    const auto origin = Origin(EdgeOrigin{block.first_edge});
    const auto first = static_cast<std::uint32_t>(forest_.catch_assignments.size());
    for (std::uint32_t i = 0; i < commit.count; ++i) {
      Step();
      const CatchSlotId slot{commit.first.value + i};
      const auto& copy = evaluation_.exceptions->slots[slot.value];
      const auto source = Add(SymbolExpr{SlotSymbol(slot)}, origin);
      Push(forest_.catch_assignments, Add(AssignmentExpr{SymbolTarget{PhiSymbol(copy.destination)}, source}, origin));
    }
    Push(forest_.catches, CatchExpressions{commit.block, first, commit.count});
  }
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& evaluation_;
  ExpressionForest& forest_;
  FunctionOwnerId owner_;
  CallableKind callable_;
  std::size_t& available_;
  std::uint64_t work_;
  std::span<const std::uint8_t> selected_edges_;
  const ExceptionResultStageIndex* results_;
  const ForOfEmissionView* iteration_;
  const ForInEmissionView* enumeration_;
};
}  // namespace
std::variant<std::uint64_t, ExpressionFailure> AppendCopyExpressions(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    ExpressionForest& forest, FunctionOwnerId owner, CallableKind callable,
    std::size_t& available, std::uint64_t work, std::span<const std::uint8_t> selected_edges,
    const ExceptionResultStageIndex* results,
    const ForOfEmissionView* iteration, const ForInEmissionView* enumeration) {
  try {
    CopyExpressions builder(graph, evaluation, forest, owner, callable, available, work,
                            selected_edges, results, iteration, enumeration);
    builder.Append();
    return work - builder.Remaining();
  } catch (Error error) { return error; }
}
EdgeExpressions AppendSelectedEdgeCopies(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, ExpressionForest& forest, FunctionOwnerId owner,
    CallableKind callable, std::size_t bundle, std::size_t& available, std::uint64_t& work,
    const ForOfEmissionView* iteration, const ForInEmissionView* enumeration) {
  CopyExpressions copies(graph, evaluation, forest, owner, callable, available, work,
      {}, nullptr, iteration, enumeration);
  const auto result = copies.Normal(bundle);
  work = copies.Remaining();
  return result;
}
}  // namespace abcd::source

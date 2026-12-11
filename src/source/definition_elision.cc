// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "definition_elision.h"
#include "tree_checks.h"
#include "flow_dominance.h"
#include <stdexcept>
namespace abcd::source {
std::variant<StorageInitializations,TreeStructureError> PlanStorageInitializations(
    const RecoveryFlow& flow,const FlowLiveness& live,const FlowInitializations& initialized,
    std::span<const std::optional<SymbolId>> storage,
    analysis::SemanticBudget allowance) {
  try {
    TreeCheckBudget budget(allowance);StorageInitializations result;
    budget.Array(result.stores,flow.statements.size());budget.Array(result.blocked,flow.bindings.size());
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      budget.Step();const auto& definition=flow.definitions[i];const auto target=storage[definition.binding.value];
      if(definition.kind!=FlowDefinitionKind::kUndefined || !live.live_definitions[i] || !target)continue;
      if(!definition.declaration || !initialized.Completed(*target,definition.point))result.blocked[definition.binding.value]=1;
      else result.stores[definition.declaration->value]=*target;
    }
    result.allocated_bytes=budget.Bytes();result.work=budget.Work();return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
std::variant<DefinitionElisions,TreeStructureError> PlanDefinitionElisions(
    const RecoveryFlow& flow,const FlowDemand& demand,analysis::SemanticBudget allowance) {
  try {
    TreeCheckBudget budget(allowance);DefinitionElisions result;
    result.owner = &flow;
    std::vector<std::uint8_t> staged, retained_regions;
    if(flow.original && (!flow.original->exception_stages.empty() || !flow.original->close_exception_stages.empty() ||
        !flow.original->forwarded_exception_stages.empty() ||
        !flow.original->enumeration_steps.assignments.empty() ||
        (flow.original->iterations && !flow.original->iterations->step_assignments.empty()))) {
      budget.Array(staged,flow.bindings.size());budget.Array(retained_regions,flow.discarded.size());
    }
    const auto stage_live = [&](ExprId assignment) {
      budget.Step();RequireTree(assignment.value<flow.original->definitions.size(),TreeStructureError::kOwnership);
      const auto* definition=flow.original->definitions.Find(assignment);
      RequireTree(definition && definition->binding.value<staged.size(),TreeStructureError::kOwnership);
      staged[definition->binding.value]=1;
    };
    if (flow.original) {
      for (const auto& stage : flow.original->exception_stages) stage_live(stage.assignment);
      for (const auto& stage : flow.original->close_exception_stages) stage_live(stage.assignment);
      for (const auto& stage : flow.original->forwarded_exception_stages) stage_live(stage.assignment);
      for (const auto assignment : flow.original->enumeration_steps.assignments) stage_live(assignment);
      if (flow.original->iterations) for (const auto assignment : flow.original->iterations->step_assignments)
        stage_live(assignment);
    }
    // Shared staging is a live proof obligation even when source effect
    // refinement removes a coarse throw edge. Retiring its writes requires
    // retiring that coverage certificate too; ordinary dead-store cleanup
    // cannot leave the immutable original relation pointing at an erased save.
    budget.Array(result.writes,flow.definitions.size());std::size_t count=0;
    std::size_t initial_count=0;
    for(std::size_t i=0;i<flow.definitions.size();++i) {
      budget.Step();const auto& definition=flow.definitions[i];
      if(!staged.empty()&&staged[definition.binding.value]) {
        if(const auto region=flow.events[definition.point.value].discarded)retained_regions[region->value]=1;
        continue;
      }
      if (definition.kind == FlowDefinitionKind::kInitializer && !demand.definitions[i] &&
          definition.effect == FlowWriteEffect::kInert && definition.declaration &&
          definition.binding.value < flow.bindings.size()) {
        const auto region = flow.events[definition.point.value].discarded;
        if (region && flow.discarded[region->value].initializer == definition.binding &&
            flow.bindings[definition.binding.value].exposure == FlowBindingExposure::kPrivate) {
          if (result.initial_values.empty()) budget.Array(result.initial_values, flow.definitions.size());
          result.initial_values[initial_count++] = {*definition.declaration, definition.binding,
              demand.retained[region->value] ? definition.value : std::nullopt};
        }
      }
      if(demand.definitions[i] || definition.effect!=FlowWriteEffect::kInert)continue;
      switch(definition.kind) {
        case FlowDefinitionKind::kAssignment:case FlowDefinitionKind::kUndefinedStore:
          if(const auto site=definition.WriteSite()) {
            auto evaluation=definition.value;
            const auto region=flow.events[definition.point.value].discarded;
            if(!evaluation&&region)evaluation=flow.discarded[region->value].evaluation;
            result.writes[count++]={*site,evaluation};
          }
          break;
        // Lexical completion is a binding obligation, independently of value
        // demand. Updates retain their conversion/read/successful writeback.
        case FlowDefinitionKind::kRestParameter:case FlowDefinitionKind::kParameter:case FlowDefinitionKind::kUndefined:
        case FlowDefinitionKind::kInitializer:case FlowDefinitionKind::kUpdate:
        case FlowDefinitionKind::kCatch:
        case FlowDefinitionKind::kClassInner:
        case FlowDefinitionKind::kFunctionSelf:
        case FlowDefinitionKind::kIterationCopy:break;
      }
    }
    result.initial_values.resize(initial_count);
    result.writes.resize(count);count=0;
    budget.Array(result.statements,flow.discarded.size());
    for(std::size_t i=0;i<flow.discarded.size();++i) {
      budget.Step();if(!demand.retained[i]&&(retained_regions.empty()||!retained_regions[i])&&!flow.discarded[i].initializer)result.statements[count++]=flow.discarded[i].statement;
    }
    result.statements.resize(count);result.allocated_bytes=budget.Bytes();result.work=budget.Work();return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
namespace {
enum class StatementElision : std::uint8_t {
  kNone, kOmitted, kWriteRemoved, kInitializerRetainsEvaluation, kInitializerDropsEvaluation
};
enum class DefinitionElision : std::uint8_t { kNone, kRemoved, kUndefined };

// The dead-value proof leaves every required evaluation in its original
// lexical context. It can erase entire discarded expressions or their writes,
// and can replace an initializer's value with undefined at the same commit.
// For name retirement these are local edits to occurrences, independent of
// CFG numbering, reachability, and the new initialization/exception facts.
struct RetirementOccurrences {
  std::vector<std::uint8_t> removed_regions;
  std::vector<DefinitionElision> definitions;

  RetirementOccurrences(const RecoveryFlow& flow, const DefinitionElisions& edits, TreeCheckBudget& budget) {
    std::vector<StatementElision> statements;
    std::vector<std::uint8_t> writes;
    budget.Array(statements, flow.statements.size());
    for (const auto& write : edits.writes) {
      budget.Step();
      if (const auto* expression = std::get_if<ExprId>(&write.site)) {
        if (writes.empty()) budget.Array(writes, flow.expressions.size());
        RequireTree(expression->value < writes.size(), TreeStructureError::kOwnership);
        writes[expression->value] = 1;
      } else {
        const auto statement = std::get<StmtId>(write.site);
        RequireTree(statement.value < statements.size(), TreeStructureError::kOwnership);
        statements[statement.value] = write.value ? StatementElision::kWriteRemoved : StatementElision::kOmitted;
      }
    }
    for (const auto statement : edits.statements) {
      budget.Step();
      RequireTree(statement.value < statements.size(), TreeStructureError::kOwnership);
      statements[statement.value] = StatementElision::kOmitted;
    }
    for (const auto& initial : edits.initial_values) {
      budget.Step();
      RequireTree(initial.statement.value < statements.size() &&
          statements[initial.statement.value] == StatementElision::kNone, TreeStructureError::kOwnership);
      statements[initial.statement.value] = initial.evaluation
          ? StatementElision::kInitializerRetainsEvaluation : StatementElision::kInitializerDropsEvaluation;
    }

    budget.Array(removed_regions, flow.discarded.size());
    for (std::size_t i = 0; i < flow.discarded.size(); ++i) {
      budget.Step();
      const auto statement = flow.discarded[i].statement;
      RequireTree(statement.value < statements.size(), TreeStructureError::kOwnership);
      const auto edit = statements[statement.value];
      removed_regions[i] = edit == StatementElision::kOmitted || edit == StatementElision::kInitializerDropsEvaluation;
    }

    budget.Array(definitions, flow.definitions.size());
    for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
      budget.Step();
      const auto& definition = flow.definitions[i];
      const auto edit = definition.declaration ? statements[definition.declaration->value] : StatementElision::kNone;
      if (definition.kind == FlowDefinitionKind::kInitializer &&
          (edit == StatementElision::kInitializerRetainsEvaluation || edit == StatementElision::kInitializerDropsEvaluation)) {
        definitions[i] = DefinitionElision::kUndefined;
      } else if (Removes(flow.events[definition.point.value].discarded) ||
          ((definition.kind == FlowDefinitionKind::kAssignment || definition.kind == FlowDefinitionKind::kUndefinedStore) &&
              (definition.write ? (!writes.empty() && writes[definition.write->value])
                                : (edit == StatementElision::kOmitted || edit == StatementElision::kWriteRemoved)))) {
        definitions[i] = DefinitionElision::kRemoved;
      }
    }
    const auto scratch = statements.capacity() * sizeof(StatementElision) + writes.capacity() * sizeof(std::uint8_t);
    std::vector<StatementElision>{}.swap(statements);
    std::vector<std::uint8_t>{}.swap(writes);
    budget.Release(scratch);
  }
  [[nodiscard]] bool Removes(std::optional<DiscardedId> region) const {
    return region && removed_regions[region->value];
  }
};

std::variant<BindingElisions,TreeStructureError> PlanBindingElisions(
    const RecoveryFlow& flow, const FlowDemand& demand, analysis::SemanticBudget allowance,
    const DefinitionElisions* edits) {
  try {
    TreeCheckBudget budget(allowance);BindingElisions result;
    std::optional<RetirementOccurrences> projected;
    if (edits) {
      RequireTree(edits->owner == &flow, TreeStructureError::kOwnership);
      if (!edits->Empty()) projected.emplace(flow, *edits, budget);
    }
    const auto is_removed = [&](std::optional<DiscardedId> region) {
      return projected && projected->Removes(region);
    };
    const auto definition_elision = [&](std::size_t i) {
      return projected ? projected->definitions[i] : DefinitionElision::kNone;
    };
    struct Dependency { SymbolId binding; std::optional<std::size_t> next; };
    std::vector<std::optional<std::size_t>> heads;
    std::vector<Dependency> dependencies;
    std::vector<SymbolId> pending;
    std::vector<std::uint8_t> retained;
    budget.Array(heads,flow.bindings.size());budget.Array(retained,flow.bindings.size());
    budget.Array(pending,flow.bindings.size());budget.Array(dependencies,flow.events.size());
    std::size_t queued=0,edges=0;
    const auto retain=[&](SymbolId binding) {
      if(!retained[binding.value]) {retained[binding.value]=1;pending[queued++]=binding;}
    };
    for(std::size_t i=0;i<flow.bindings.size();++i) {
      budget.Step();if(flow.bindings[i].exposure==FlowBindingExposure::kObservable)
        retain(SymbolId{static_cast<std::uint32_t>(i)});
    }
    // Actual surviving syntax needs lexical names even on unreachable paths.
    // Only an inert initializer may lose its reads with its own unused binding.
    // If its binding survives, those reads form binding-retention dependencies,
    // not value-demand roots. No per-binding CFG/subtree walk is necessary.
    for(const auto& event:flow.events) {
      budget.Step();
      if (is_removed(event.discarded)) continue;
      if(event.read) {
        const auto owner=event.discarded?flow.discarded[event.discarded->value].initializer:std::nullopt;
        if(owner&&!demand.retained[event.discarded->value]) {
          dependencies[edges]={*event.read,heads[owner->value]};heads[owner->value]=edges++;
        } else retain(*event.read);
      }
      if(event.definition && definition_elision(event.definition->value) == DefinitionElision::kNone) {
        const auto& definition=flow.definitions[event.definition->value];
        if(definition.kind==FlowDefinitionKind::kUndefined)continue;
        if(definition.kind==FlowDefinitionKind::kInitializer && event.discarded &&
            flow.discarded[event.discarded->value].initializer==definition.binding)continue;
        // Unmodeled initializer evaluation is not evidence of unused storage.
        retain(definition.binding);
      }
    }
    for(std::size_t at=0;at<queued;++at) {
      budget.Step();const auto binding=pending[at];
      for(auto edge=heads[binding.value];edge;edge=dependencies[*edge].next) {
        budget.Step();retain(dependencies[*edge].binding);
      }
    }
    budget.Array(result.declarations,flow.definitions.size());std::size_t count=0;
    for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
      budget.Step();
      const auto& definition = flow.definitions[i];
      const auto elision = definition_elision(i);
      if (demand.definitions[i] && elision == DefinitionElision::kNone) continue;
      if (!definition.declaration || retained[definition.binding.value] || elision == DefinitionElision::kRemoved) continue;
      if (definition.kind == FlowDefinitionKind::kUndefined || elision == DefinitionElision::kUndefined) {
        const auto region=flow.events[definition.point.value].discarded;
        const auto value = region && !is_removed(region) && demand.retained[region->value]
            ? (elision == DefinitionElision::kUndefined ? definition.value : flow.discarded[region->value].evaluation)
            : std::nullopt;
        result.declarations[count++]={*definition.declaration,value,{}};
      } else if(definition.kind==FlowDefinitionKind::kInitializer) {
        const auto region=flow.events[definition.point.value].discarded;
        RequireTree(region&&flow.discarded[region->value].initializer==definition.binding,
            TreeStructureError::kOwnership);
        const auto value=demand.retained[region->value]?definition.value:std::nullopt;
        result.declarations[count++]={*definition.declaration,value,definition.write};
      }
    }
    result.declarations.resize(count);result.allocated_bytes=budget.Bytes();result.work=budget.Work();return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}  // namespace
std::variant<BindingElisions, TreeStructureError> FindUnusedBindings(
    const RecoveryFlow& flow, const FlowDemand& demand, analysis::SemanticBudget allowance) {
  return PlanBindingElisions(flow, demand, allowance, nullptr);
}
std::variant<BindingElisions, TreeStructureError> FindUnusedBindings(
    const RecoveryFlow& flow, const FlowDemand& demand, const DefinitionElisions& edits,
    analysis::SemanticBudget allowance) {
  return PlanBindingElisions(flow, demand, allowance, &edits);
}
}  // namespace abcd::source

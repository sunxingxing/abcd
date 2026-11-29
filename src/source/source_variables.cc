#include "method_performance.h"
#include "source_variables.h"
#include "binding_storage.h"
#include "original_flow.h"
#include "tree_checks.h"
#include "grouping_plan.h"
#include <new>
#include <stdexcept>
namespace abcd::source {
std::variant<SourceVariables,TreeStructureError> PrepareSourceVariables(
    const FunctionTree& tree,analysis::SemanticBudget allowance,const OriginalFlow* original) {
  const MethodPerformanceScope performance(MethodPhase::kSourceVariables, true);
  TreePrintTrace trace(true);
  TreePrintSiteScope site(TreePrintSite::kVariableProjection);
  TreePrintLocationScope location(tree);
  try {
    TreeCheckBudget budget(allowance);SourceVariables result;result.tree=&tree;result.original=original;
    if(original)CheckOriginalFlow(tree,*original);
    const auto consume=[&]<class T>(std::variant<T,TreeStructureError> planned) {
      if(const auto* error=std::get_if<TreeStructureError>(&planned))throw *error;
      auto facts=std::get<T>(std::move(planned));
      budget.Admit(facts.allocated_bytes,1);budget.Step(facts.work);return facts;
    };
    result.nullish=consume(PlanNullishSyntax(tree,budget.Remaining()));
    const auto nullish_storage=result.nullish.Storage();
    RequireTree(nullish_storage<=result.nullish.allocated_bytes,TreeStructureError::kOwnership);
    budget.Release(result.nullish.allocated_bytes-nullish_storage);
    result.loops=consume(PlanLoopSyntax(tree,budget.Remaining(),&result.nullish));
    auto bindings=PlanBindingInitializers(tree,result.loops,result.nullish,budget.Remaining(),original);
    if(std::holds_alternative<TreeStructureError>(bindings) && !trace.failure.obligation)
      trace.failure.obligation=TreeObligation::kBindings;
    result.bindings=consume(std::move(bindings));
    // The binding planner and its revision facts have been destroyed. Keep
    // its peak admission in Bytes(), but do not retain that scratch for every
    // subsequent family member. Syntax storage remains conservatively charged.
    const auto binding_storage=BindingStorage(result.bindings);
    RequireTree(binding_storage<=result.bindings.allocated_bytes,TreeStructureError::kOwnership);
    budget.Release(result.bindings.allocated_bytes-binding_storage);
    if(original&&!original->object_rests.empty()) {
      VerifyObjectRestSurface(tree,*original,budget);
      budget.Array(result.object_rests,tree.statements.size());budget.Array(result.object_rest_fields,tree.statements.size());
      for(std::uint32_t i=0;i<original->object_rests.size();++i) {budget.Step();const auto& pattern=original->object_rests[i];result.object_rests[pattern.statement.value]=i;for(const auto& field:pattern.fields){budget.Step();result.object_rest_fields[field.statement.value]=1;}}
    }
    result.braces=BuildBracePlan(tree,result.bindings,result.nullish,result.loops,budget);
    // Publish the plan built against these immutable inputs. The comparison
    // verifier rebuilds the same plan for externally supplied proposals.
    result.readable=BuildReadableStatements(tree,result.bindings,result.nullish,result.loops,original,budget);
    result.array_patterns=PlanArrayPatternSurfaces(tree,result.bindings,result.loops,result.readable,budget);
    result.readable_equalities=BuildReadableEqualityTargets(tree,result.bindings.replacements,budget);
    result.retained_bytes=budget.ActiveBytes();
    result.allocated_bytes=budget.Bytes();result.work=budget.Work();return result;
  }catch(TreeStructureError error){trace.failure.cause=error;trace.Propagate();return error;}
  catch(const std::bad_alloc&){ PrintCharge(TreePrintBudgetKind::kHostAllocation,{},0,0);trace.Propagate();return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){ PrintCharge(TreePrintBudgetKind::kCapacityOverflow,{},0,0);trace.Propagate();return TreeStructureError::kResourceLimit;}
}
}

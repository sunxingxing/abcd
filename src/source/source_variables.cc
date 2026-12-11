// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "method_performance.h"
#include "source_variables.h"
#include "binding_storage.h"
#include "original_flow.h"
#include "tree_checks.h"
#include "grouping_plan.h"
#include "generator_invocation_syntax.h"
#include "expression_children.h"
#include "statement_children.h"
#include "statement_expressions.h"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
// Partition by complete source-root ownership of the retained effects. The
// original flow proof and lookup tables are borrowed. No new execution graph
// or copied edge collection is needed for the syntax boundary.
GeneratorInvocationSyntax AnalyzeGeneratorInvocation(const FunctionTree& tree,
    const OriginalFlow& original, TreeCheckBudget& budget) {
    GeneratorInvocationSyntax syntax;
    bool eager = false;
    std::size_t formal_reads = 0;
    const bool native = IsGeneratorCallable(tree.callable);
    VisitGeneratorEvents(tree, original, [&] { budget.Step(); }, [&](bool invocation, bool effect, const auto&) {
      eager |= invocation && effect;
      formal_reads += native && invocation && effect;
    });
    if (!eager) return syntax;
    budget.Array(syntax.formal_reads, formal_reads);
    const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    if (root.label) throw TreeStructureError::kOwnership;
    constexpr auto unknown = std::numeric_limits<std::uint32_t>::max();
    auto& statements = syntax.statement_roots;
    std::vector<std::uint32_t> expressions, properties;
    budget.Array(statements, tree.statements.size()); budget.Array(expressions, tree.expressions.size());
    budget.Array(properties, tree.properties.size());
    std::ranges::fill(statements, unknown); std::ranges::fill(expressions, unknown);
    std::ranges::fill(properties, unknown);
    std::vector<std::variant<ExprId, StmtId>> pending;
    budget.Array(pending, statements.size() + expressions.size());
    for (std::uint32_t i = 0; i < root.child_count; ++i) {
      std::size_t count = 0;
      const auto push = [&](auto id) {
        budget.Step();
        auto& owners = [&]() -> auto& {
          if constexpr (std::is_same_v<decltype(id), ExprId>) return expressions;
          else return statements;
        }();
        auto& owner = owners[id.value];
        if (owner == i) return;
        if (owner != unknown) throw TreeStructureError::kOwnership;
        owner = i;
        pending[count++] = id;
      };
      push(tree.children[root.first_child + i]);
      while (count) std::visit([&](auto id) {
        if constexpr (std::is_same_v<decltype(id), StmtId>) {
          StatementChildren(tree, id, push);
          VisitStatementExpressions(tree.statements[id.value].statement, push);
        } else {
          const auto& expr = tree.expressions[id.value].expression;
          if (const auto* object = std::get_if<ObjectExpr>(&expr))
            for (std::uint32_t p = 0; p < object->properties.count; ++p) {
              budget.Step(); properties[object->properties.first + p] = i;
            }
          VisitExpressionChildren(tree, expr, push);
        }
      }, std::variant<ExprId, StmtId>{pending[--count]});
    }
    std::uint32_t cut = 0, first_resume = root.child_count;
    std::size_t formal = 0;
    VisitGeneratorEvents(tree, original, [&] { budget.Step(); }, [&](bool invocation, bool effect, const auto& node) {
      if (!node) {
        if (invocation && effect) throw TreeStructureError::kOwnership;
        return;
      }
      const auto owner = std::visit([&](auto id) {
        using Id = decltype(id);
        if constexpr (std::is_same_v<Id, ExprId>) return expressions[id.value];
        else if constexpr (std::is_same_v<Id, StmtId>) return statements[id.value];
        else return properties[id.value];
      }, *node);
      if (owner == unknown) {
        if (invocation && effect) throw TreeStructureError::kOwnership;
        return;
      }
      if (invocation && effect && native) {
        const auto* expression = std::get_if<ExprId>(&*node);
        RequireTree(expression, TreeStructureError::kOwnership);
        syntax.formal_reads[formal++] = *expression;
      }
      if (invocation) cut = std::max(cut, owner + 1);
      else first_resume = std::min(first_resume, owner);
    });
    if (!cut || cut > first_resume || formal != formal_reads) throw TreeStructureError::kOwnership;
    syntax.prefix = cut;
    budget.Release(expressions.capacity() * sizeof(expressions[0]) +
        properties.capacity() * sizeof(properties[0]) + pending.capacity() * sizeof(pending[0]));
    return syntax;
}

std::vector<GeneratorFormalProperty> PlanGeneratorFormalProperties(const FunctionTree& tree,
    const BindingInitializers& bindings, GeneratorInvocationSyntax& syntax, TreeCheckBudget& budget) {
    if (!syntax.prefix) return {};
    const auto require = [](bool check) { RequireTree(check, TreeStructureError::kOwnership); };
    require(tree.strictness == Strictness::kStrict);
    auto& reads = syntax.formal_reads;
    std::ranges::sort(reads, [&](ExprId a, ExprId b) { budget.Step(); return a < b; });
    require(std::adjacent_find(reads.begin(), reads.end(), [&](ExprId a, ExprId b) { budget.Step(); return a == b; }) == reads.end());
    const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    std::vector<GeneratorFormalProperty> properties;
    budget.Array(properties, reads.size());
    const auto retained = budget.ActiveBytes();
    std::vector<std::pair<SymbolId, std::size_t>> formals;
    std::vector<SymbolId> bound;
    budget.Array(formals, tree.parameters.size());
    budget.Array(bound, properties.size());
    for (std::size_t i = 0; i < tree.parameters.size(); ++i) {
      budget.Step();
      formals[i] = {bindings.Storage(tree.parameters[i].symbol), i};
    }
    std::ranges::sort(formals, [&](const auto& a, const auto& b) { budget.Step(); return a.first < b.first; });
    require(std::adjacent_find(formals.begin(), formals.end(), [&](const auto& a, const auto& b) {
      budget.Step(); return a.first == b.first;
    }) == formals.end());
    const auto parameter_for = [&](SymbolId binding) -> std::optional<std::size_t> {
      const auto found = std::lower_bound(formals.begin(), formals.end(), binding, [&](const auto& item, SymbolId id) {
        budget.Step(); return item.first < id;
      });
      return found != formals.end() && found->first == binding ? std::optional{found->second} : std::nullopt;
    };
    std::size_t count = 0;
    for (std::uint32_t i = 0; i < syntax.prefix; ++i) {
      budget.Step();
      const auto statement = tree.children[root.first_child + i];
      const auto& node = tree.statements[statement.value].statement;
      require(!bindings.statement_values[statement.value] &&
          !bindings.declaration_values[statement.value] && !bindings.declaration_completions[statement.value]);
      if (bindings.omitted[statement.value]) {
        // The binding plan already moved this empty declaration to its first
        // definition. There is no evaluation to project into the formal list.
        const auto* declaration = std::get_if<DeclarationStmt>(&node);
        require(declaration && !declaration->initializer);
        continue;
      }
      if (const auto* declaration = std::get_if<DeclarationStmt>(&node); declaration && !declaration->initializer) {
        // Root temporaries without an initializer can stay in the body. A
        // parameter property getter cannot read a body-local declaration.
        const auto& symbol = tree.symbols[declaration->symbol.value];
        require(symbol.kind == BindingKind::kCompilerTemporary && symbol.declaration == DeclarationKind::kLet);
        continue;
      }
      SymbolId binding{};
      std::optional<ExprId> initializer;
      if (const auto* decl = std::get_if<DeclarationStmt>(&node)) {
        binding = decl->symbol;
        initializer = decl->initializer;
      } else if (const auto& decl = bindings.statements[statement.value]) {
        const auto* expression = std::get_if<ExpressionStmt>(&node);
        require(expression && expression->expression == decl->assignment);
        const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[decl->assignment.value].expression);
        require(assignment);
        binding = decl->symbol;
        initializer = assignment->value;
      }
      require(initializer && !bindings.replacements[initializer->value]);
      const auto* read = std::get_if<MemberExpr>(&tree.expressions[initializer->value].expression);
      require(read && read->lookup == analysis::PropertyLookup::kObject);
      if (const auto* computed = std::get_if<ComputedKey>(&read->key)) {
        const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[computed->expression.value].expression);
        require(literal && std::holds_alternative<TextId>(*literal) && !bindings.replacements[computed->expression.value]);
      }
      const auto* base = std::get_if<SymbolExpr>(&tree.expressions[read->base.value].expression);
      require(base && !bindings.replacements[read->base.value] && !bindings.ReadLiteral(read->base, base->symbol));
      const auto receiver = bindings.ReadBinding(read->base, base->symbol);
      const auto parameter = parameter_for(receiver);
      require(parameter && !tree.parameters[*parameter].rest && (!count || properties[count - 1].parameter <= *parameter));
      if (!count || properties[count - 1].parameter != *parameter) {
        // A destructured formal no longer spells the whole input. Its last
        // observed use must be among the statements projected to that formal.
        const auto& uses = bindings.scope_uses[receiver.value];
        require(!uses.unlocated && uses.last && syntax.Contains(*uses.last));
      }
      const auto stored = bindings.Storage(binding);
      require(count < properties.size() && tree.symbols[stored.value].scope == tree.body_scope && !parameter_for(stored));
      bound[count] = stored;
      properties[count++] = {*parameter, i, statement, *initializer, binding};
      require(std::ranges::binary_search(reads, *initializer, [&](ExprId a, ExprId b) { budget.Step(); return a < b; }));
    }
    // Each original invocation effect is one field Get. Neither a second
    // evaluation of an effect nor a different effect can be hidden here.
    require(properties.size() == count);
    std::ranges::sort(bound, [&](SymbolId a, SymbolId b) { budget.Step(); return a < b; });
    require(std::adjacent_find(bound.begin(), bound.end(), [&](SymbolId a, SymbolId b) { budget.Step(); return a == b; }) == bound.end());
    for (std::uint32_t i = 0; i < syntax.prefix; ++i) {
      budget.Step(); const auto id = tree.children[root.first_child + i];
      const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[id.value].statement);
      if (!declaration || declaration->initializer || bindings.omitted[id.value]) continue;
      require(!std::ranges::binary_search(bound, bindings.Storage(declaration->symbol), [&](SymbolId a, SymbolId b) {
        budget.Step(); return a < b;
      }));
    }
    budget.Release(budget.ActiveBytes() - retained);
    return properties;
}

void VerifyGeneratorInvocationBindings(const FunctionTree& tree, const BindingInitializers& bindings,
    const GeneratorInvocationSyntax& syntax, TreeCheckBudget& budget) {
    if (!syntax.prefix) return;
    const auto& statements = syntax.statement_roots;
    constexpr auto unknown = std::numeric_limits<std::uint32_t>::max();
    const auto cut = syntax.prefix;
    const auto check_binding = [&](std::size_t at, SymbolId symbol) {
      const auto& use = bindings.scope_uses[bindings.Storage(symbol).value];
      if (statements[at] >= cut && (use.unlocated || (use.first && statements[use.first->value] < cut)))
        throw TreeStructureError::kOwnership;
    };
    for (std::size_t at = 0; at < statements.size(); ++at) {
      budget.Step();
      if (statements[at] == unknown || bindings.omitted[at]) continue;
      if (const auto& initializer = bindings.statements[at]) check_binding(at, initializer->symbol);
      else if (const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[at].statement))
        check_binding(at, declaration->symbol);
    }
}
}  // namespace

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
    const auto bytes = []<class T>(const std::vector<T>& values) {
      return values.capacity() * sizeof(T);
    };
    // Keep the loop syntax, including completion meanings used by emission.
    // Its walks, dependency indexes and work queues have already ended.
    const auto& loops = result.loops;
    const auto loop_storage = bytes(loops.meanings) + bytes(loops.conditions) +
        bytes(loops.transitions) + bytes(loops.tail_starts) + bytes(loops.initializer_roots) +
        bytes(loops.initializers) + bytes(loops.initializer_owners);
    RequireTree(loop_storage <= loops.allocated_bytes, TreeStructureError::kOwnership);
    budget.Release(loops.allocated_bytes - loop_storage);
    GeneratorInvocationSyntax invocation;
    if (tree.generator_invocation_end && IsGeneratorCallable(tree.callable))
      RequireTree(original, TreeStructureError::kOwnership);
    if (tree.generator_invocation_end && original)
      invocation = AnalyzeGeneratorInvocation(tree, *original, budget);
    auto bindings=PlanBindingInitializers(tree,result.loops,result.nullish,budget.Remaining(),original,
        invocation.prefix ? &invocation : nullptr);
    if(std::holds_alternative<TreeStructureError>(bindings) && !trace.failure.obligation)
      trace.failure.obligation=TreeObligation::kBindings;
    result.bindings=consume(std::move(bindings));
    VerifyGeneratorInvocationBindings(tree, result.bindings, invocation, budget);
    result.generator_prefix = invocation.prefix;
    if (tree.generator_invocation_end && IsGeneratorCallable(tree.callable))
      result.generator_formal_properties = PlanGeneratorFormalProperties(tree, result.bindings, invocation, budget);
    budget.Release(invocation.formal_reads.capacity() * sizeof(ExprId));
    std::vector<ExprId>{}.swap(invocation.formal_reads);
    budget.Release(invocation.statement_roots.capacity() * sizeof(std::uint32_t));
    std::vector<std::uint32_t>{}.swap(invocation.statement_roots);
    // The binding planner and its revision facts have been destroyed. Keep
    // its peak admission in Bytes(), but do not retain that scratch for every
    // subsequent family member.
    const auto binding_storage=BindingStorage(result.bindings);
    RequireTree(binding_storage<=result.bindings.allocated_bytes,TreeStructureError::kOwnership);
    budget.Release(result.bindings.allocated_bytes-binding_storage);
    if(original&&!original->object_rests.empty()) {
      VerifyObjectRestSurface(tree,*original,budget);
      budget.Array(result.object_rests, tree.statements.size());
      budget.Array(result.object_rest_elisions, tree.statements.size());
      for (std::uint32_t i = 0; i < original->object_rests.size(); ++i) {
        budget.Step();
        const auto& pattern = original->object_rests[i];
        const auto anchor = pattern.Anchor();
        result.object_rests[anchor.value] = i;
        if (pattern.at_first_read) result.object_rest_elisions[pattern.statement.value] = pattern.expression;
        for (const auto& field : pattern.fields) {
          budget.Step();
          if (field.statement != anchor) result.object_rest_elisions[field.statement.value] = field.expression;
          if (field.fallback && field.fallback->statement != field.statement)
            result.object_rest_elisions[field.fallback->statement.value] = field.fallback->fallback;
          if (field.cell_store && field.cell_store->statement != anchor)
            result.object_rest_elisions[field.cell_store->statement.value] = field.cell_store->assignment;
        }
      }
    }
    result.braces=BuildBracePlan(tree,result.bindings,result.nullish,result.loops,budget);
    // Publish the plan built against these immutable inputs. The comparison
    // verifier rebuilds the same plan for externally supplied proposals.
    const auto before_readable = budget.ActiveBytes();
    result.readable=BuildReadableStatements(tree,result.bindings,result.nullish,result.loops,original,budget);
    const auto& readable = result.readable;
    const auto readable_storage = bytes(readable.guards) + bytes(readable.branches) +
        bytes(readable.plain_breaks) + bytes(readable.omit_labels) + bytes(readable.omit_snapshots) +
        bytes(readable.omit_continues) + bytes(readable.switch_values);
    const auto readable_charge = budget.ActiveBytes() - before_readable;
    RequireTree(readable_storage <= readable_charge, TreeStructureError::kOwnership);
    budget.Release(readable_charge - readable_storage);
    result.array_patterns=PlanArrayPatternSurfaces(tree,result.bindings,result.loops,result.readable,budget,original);
    result.readable_equalities=BuildReadableEqualityTargets(tree,result.bindings.replacements,budget);
    result.retained_bytes=budget.ActiveBytes();
    result.allocated_bytes=budget.Bytes();result.work=budget.Work();return result;
  }catch(TreeStructureError error){trace.failure.cause=error;trace.Propagate();return error;}
  catch(const std::bad_alloc&){ PrintCharge(TreePrintBudgetKind::kHostAllocation,{},0,0);trace.Propagate();return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){ PrintCharge(TreePrintBudgetKind::kCapacityOverflow,{},0,0);trace.Propagate();return TreeStructureError::kResourceLimit;}
}
}

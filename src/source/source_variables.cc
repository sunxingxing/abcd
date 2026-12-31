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
#include "statement_projection.h"
#include "statement_expressions.h"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
void PrepareGuardedCallCompletions(NullishSyntax& syntax, const BindingInitializers& bindings) {
  if (syntax.guarded_call_completions.empty()) return;
  std::vector<std::uint8_t> retained(syntax.effects.size());
  for (std::size_t i = 0; i < syntax.effects.size(); ++i) {
    retained[i] = std::visit([&](const auto& effect) {
      using T = std::decay_t<decltype(effect)>;
      if constexpr (std::is_same_v<T, NullishEffectSequence>) {
        return retained[effect.first.value] != 0 || retained[effect.second.value] != 0;
      } else if constexpr (std::is_same_v<T, NullishExpressionEffect>) {
        return !bindings.omitted[effect.statement.value];
      } else if constexpr (std::is_same_v<T, StmtId>) {
        return !bindings.omitted[effect.value];
      } else {
        return true;
      }
    }, syntax.effects[i]);
  }
  for (auto& completion : syntax.guarded_call_completions) {
    if (completion) completion->needs_activation = retained[completion->skipped.value] || retained[completion->taken.value];
  }
}
// A fresh invocation frame with only private argument and receiver snapshots cannot be
// observed until the first NEXT. Default expressions still execute in the
// native signature. Other effects need the ordinary invocation partition.
bool PrivateGeneratorSetup(const FunctionTree& tree, const OriginalFlow& original) {
  if (tree.strictness != Strictness::kStrict || !original.cells || original.cells->bindings.empty())
    return false;
  std::vector<bool> local(original.operations.size());
  for (const auto& cell : original.cells->bindings) {
    if (!cell.activation) continue;
    const auto& allocation = original.operations[cell.activation->operation.value];
    const auto& origin = original.origins[allocation.origin.value];
    if (origin.original.value_or(origin.pc) < *tree.generator_invocation_end)
      local[cell.activation->operation.value] = true;
  }
  for (std::size_t i = 0; i < original.operations.size(); ++i) {
    const auto& op = original.operations[i];
    if (op.life != analysis::ValueLife::kLive) continue;
    const auto& origin = original.origins[op.origin.value];
    if (origin.original.value_or(origin.pc) >= *tree.generator_invocation_end) continue;
    if (local[i] || GeneratorEntryBinding(tree, op)) continue;
    if (op.normal == analysis::LanguageEffect::kNone && op.before_throw == analysis::LanguageEffect::kNone &&
        op.exceptional == analysis::ExceptionalCompletion::kImpossible) continue;
    const auto& ref = original.cells->references[i];
    if (!ref || ref->kind != CellAccessKind::kStore) return false;
    const auto& cell = original.cells->bindings[ref->cell.value];
    if (!cell.activation || !local[cell.activation->operation.value]) return false;
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[ref->expression.value].expression);
    if (!assignment) return false;
    const auto& value = tree.expressions[assignment->value.value].expression;
    // A strict generator's own receiver is initialized at invocation and
    // cannot change between creation and the first resume.
    if (const auto* receiver = std::get_if<ThisExpr>(&value); receiver && receiver->owner == tree.owner)
      continue;
    const auto* read = std::get_if<SymbolExpr>(&value);
    if (!read || tree.symbols[read->symbol.value].kind != BindingKind::kParameter) return false;
  }
  return true;
}
// Partition by complete source-root ownership of the retained effects. The
// original flow proof and lookup tables are borrowed. No new execution graph
// or copied edge collection is needed for the syntax boundary.
GeneratorInvocationSyntax AnalyzeGeneratorInvocation(const FunctionTree& tree,
    const OriginalFlow& original) {
    GeneratorInvocationSyntax syntax;
    bool eager = false;
    std::size_t formal_reads = 0;
    const bool native = IsGeneratorCallable(tree.callable);
    VisitGeneratorEvents(tree, original, [&](bool invocation, bool effect, const auto&) {
      eager |= invocation && effect;
      formal_reads += native && invocation && effect;
    });
    // The private continuation of an ordinary class method captures its
    // strict receiver and parameters in the invocation wrapper. Its fresh
    // frame has the same non-escape proof as a native generator frame.
    if (!eager || PrivateGeneratorSetup(tree, original)) return syntax;
    syntax.formal_reads.resize(formal_reads);
    const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    if (root.label) throw TreeStructureError::kOwnership;
    constexpr auto unknown = std::numeric_limits<std::uint32_t>::max();
    auto& statements = syntax.statement_roots;
    std::vector<std::uint32_t> expressions, properties;
    statements.resize(tree.statements.size()); expressions.resize(tree.expressions.size());
    properties.resize(tree.properties.size());
    std::ranges::fill(statements, unknown); std::ranges::fill(expressions, unknown);
    std::ranges::fill(properties, unknown);
    std::vector<std::variant<ExprId, StmtId>> pending;
    pending.resize(statements.size() + expressions.size());
    for (std::uint32_t i = 0; i < root.child_count; ++i) {
      std::size_t count = 0;
      const auto push = [&](auto id) {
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
              properties[object->properties.first + p] = i;
            }
          VisitExpressionChildren(tree, expr, push);
        }
      }, std::variant<ExprId, StmtId>{pending[--count]});
    }
    std::uint32_t cut = 0, first_resume = root.child_count;
    std::size_t formal = 0;
    VisitGeneratorEvents(tree, original, [&](bool invocation, bool effect, const auto& node) {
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
    return syntax;
}

std::vector<GeneratorFormalProperty> PlanGeneratorFormalProperties(const FunctionTree& tree,
    const BindingInitializers& bindings, GeneratorInvocationSyntax& syntax) {
    if (!syntax.prefix) return {};
    const auto require = [](bool check) { RequireTree(check, TreeStructureError::kOwnership); };
    require(tree.strictness == Strictness::kStrict);
    auto& reads = syntax.formal_reads;
    std::ranges::sort(reads, [&](ExprId a, ExprId b) { return a < b; });
    require(std::adjacent_find(reads.begin(), reads.end(), [&](ExprId a, ExprId b) { return a == b; }) == reads.end());
    const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    std::vector<GeneratorFormalProperty> properties;
    properties.resize(reads.size());
    std::vector<std::pair<SymbolId, std::size_t>> formals;
    std::vector<SymbolId> bound;
    formals.resize(tree.parameters.size());
    bound.resize(properties.size());
    for (std::size_t i = 0; i < tree.parameters.size(); ++i) {
      formals[i] = {bindings.Storage(tree.parameters[i].symbol), i};
    }
    std::ranges::sort(formals, [&](const auto& a, const auto& b) { return a.first < b.first; });
    require(std::adjacent_find(formals.begin(), formals.end(), [&](const auto& a, const auto& b) {
      return a.first == b.first;
    }) == formals.end());
    const auto parameter_for = [&](SymbolId binding) -> std::optional<std::size_t> {
      const auto found = std::lower_bound(formals.begin(), formals.end(), binding, [&](const auto& item, SymbolId id) {
        return item.first < id;
      });
      return found != formals.end() && found->first == binding ? std::optional{found->second} : std::nullopt;
    };
    std::size_t count = 0;
    for (std::uint32_t i = 0; i < syntax.prefix; ++i) {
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
      require(std::ranges::binary_search(reads, *initializer, [&](ExprId a, ExprId b) { return a < b; }));
    }
    // Each original invocation effect is one field Get. Neither a second
    // evaluation of an effect nor a different effect can be hidden here.
    require(properties.size() == count);
    std::ranges::sort(bound, [&](SymbolId a, SymbolId b) { return a < b; });
    require(std::adjacent_find(bound.begin(), bound.end(), [&](SymbolId a, SymbolId b) { return a == b; }) == bound.end());
    for (std::uint32_t i = 0; i < syntax.prefix; ++i) {
      const auto id = tree.children[root.first_child + i];
      const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[id.value].statement);
      if (!declaration || declaration->initializer || bindings.omitted[id.value]) continue;
      require(!std::ranges::binary_search(bound, bindings.Storage(declaration->symbol), [&](SymbolId a, SymbolId b) {
        return a < b;
      }));
    }
    return properties;
}

void VerifyGeneratorInvocationBindings(const FunctionTree& tree, const BindingInitializers& bindings,
    const GeneratorInvocationSyntax& syntax) {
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
      if (statements[at] == unknown || bindings.omitted[at]) continue;
      if (const auto& initializer = bindings.statements[at]) check_binding(at, initializer->symbol);
      else if (const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[at].statement))
        check_binding(at, declaration->symbol);
    }
}

// A single preparation owns all outputs. Never publish a partial projection or
// carry it across edits to the checked tree or its original-flow evidence.
struct AstPassManager {
  const FunctionTree& tree;
  const OriginalFlow* original;
  TreePrintTrace& trace;
  SourceVariables& result;

  template<class T>
  static T Consume(std::variant<T, TreeStructureError> planned) {
    if (const auto* error = std::get_if<TreeStructureError>(&planned)) throw *error;
    return std::get<T>(std::move(planned));
  }

  void Run() {
    if (original) CheckOriginalFlow(tree, *original);
    ProjectObjectRests();
    PlanSyntax();
    RecoverBindings();
    PlanSurfaces();
  }

  void PlanSyntax() {
    result.nullish=Consume(PlanNullishSyntax(tree));
    result.loops=Consume(PlanLoopSyntax(tree,&result.nullish,
        {result.object_rests, result.object_rest_elisions}));
  }

  // Finalizes guarded calls. Consumers must see the post-binding nullish plan.
  void RecoverBindings() {
    GeneratorInvocationSyntax invocation;
    if (tree.generator_invocation_end && IsGeneratorCallable(tree.callable))
      RequireTree(original, TreeStructureError::kOwnership);
    if (tree.generator_invocation_end && original)
      invocation = AnalyzeGeneratorInvocation(tree, *original);
    auto bindings=PlanBindingInitializers(tree,result.loops,result.nullish,original,
        invocation.prefix ? &invocation : nullptr);
    if(std::holds_alternative<TreeStructureError>(bindings) && !trace.failure.obligation)
      trace.failure.obligation=TreeObligation::kBindings;
    result.bindings=Consume(std::move(bindings));
    PrepareGuardedCallCompletions(result.nullish, result.bindings);
    VerifyGeneratorInvocationBindings(tree, result.bindings, invocation);
    result.generator_prefix = invocation.prefix;
    if (tree.generator_invocation_end && IsGeneratorCallable(tree.callable))
      result.generator_formal_properties = PlanGeneratorFormalProperties(tree, result.bindings, invocation);
    std::vector<ExprId>{}.swap(invocation.formal_reads);
    std::vector<std::uint32_t>{}.swap(invocation.statement_roots);
  }

  void ProjectObjectRests() {
    if(original&&!original->object_rests.empty()) {
      VerifyObjectRestSurface(tree,*original);
      result.object_rests.resize(tree.statements.size());
      result.object_rest_elisions.resize(tree.statements.size());
      for (std::uint32_t i = 0; i < original->object_rests.size(); ++i) {
        const auto& pattern = original->object_rests[i];
        const auto anchor = pattern.Anchor();
        result.object_rests[anchor.value] = i;
        if (pattern.at_first_read) result.object_rest_elisions[pattern.statement.value] = pattern.expression;
        for (const auto& field : pattern.fields) {
          if (field.statement != anchor) result.object_rest_elisions[field.statement.value] = field.expression;
          if (field.fallback && field.fallback->statement != field.statement)
            result.object_rest_elisions[field.fallback->statement.value] = field.fallback->fallback;
          if (field.cell_store && field.cell_store->statement != anchor)
            result.object_rest_elisions[field.cell_store->statement.value] = field.cell_store->assignment;
        }
      }
    }
  }

  // Array patterns depend on readable statement ownership. Equalities depend
  // on the binding replacements, not the emitted spelling of those patterns.
  void PlanSurfaces() {
    {
      const StatementProjection projection{tree,result.bindings,result.nullish,result.loops};
      result.braces=BuildBracePlan(projection);
      result.readable=BuildReadableStatements(projection,original);
    }
    result.array_patterns=PlanArrayPatternSurfaces(tree,result.bindings,result.loops,result.readable,original);
    result.readable_equalities=BuildEqualityProjections(tree,result.bindings.replacements);
  }
};
}  // namespace

std::variant<SourceVariables,TreeStructureError> PrepareSourceVariables(
    const FunctionTree& tree,const OriginalFlow* original) {
  const MethodPerformanceScope performance(MethodPhase::kSourceVariables, true);
  TreePrintTrace trace(true);
  TreePrintSiteScope site(TreePrintSite::kVariableProjection);
  TreePrintLocationScope location(tree);
  try {
    SourceVariables result;result.tree=&tree;result.original=original;
    AstPassManager{tree, original, trace, result}.Run();
    return result;
  }catch(TreeStructureError error){trace.failure.cause=error;trace.Propagate();return error;}
  catch(const std::bad_alloc&){ trace.Propagate();return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){ trace.Propagate();return TreeStructureError::kResourceLimit;}
}
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include <limits>
#include "loop_syntax.h"
#include "expression_grammar.h"
#include "nullish_syntax.h"
#include "statement_children.h"
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
LoopCompletionMeaning Normal() { return {true, true, {}, true}; }
LoopCompletionMeaning Follow(LoopCompletionMeaning left, const LoopCompletionMeaning& right) {
  if (!left.expressible || !right.expressible) return {};
  if (!left.normal) {
    // Unreachable operands can remain in short-circuit syntax. Do not describe
    // their occurrence as effect-free merely because it cannot execute.
    if (!right.literal) left.literal.reset();
    return left;
  }
  if (left.exit && right.exit && (left.exit != right.exit || left.transfer != right.transfer)) return {};
  if (!left.exit) { left.exit = right.exit; left.transfer = right.transfer; }
  left.normal = right.normal;
  if (left.literal && right.literal) left.literal = *left.literal && *right.literal;
  else left.literal.reset();
  return left;
}
struct Visit { StmtId statement; bool finish; };
}
std::variant<LoopSyntax, TreeStructureError> PlanLoopSyntax(
    const FunctionTree& tree, const NullishSyntax* nullish, LoopObjectRestOwners rests) {
  try {
    LoopSyntax result;
    // Both planning passes borrow the same completed table. No published
    // loop decision points into this memory.
    PhaseArena scratch;
    std::pmr::vector<LoopCompletionMeaning> meanings(tree.statements.size(), &scratch);
    const auto count = tree.statements.size();
    RequireTree((rests.anchors.empty() && rests.elisions.empty()) ||
        (rests.anchors.size() == count && rests.elisions.size() == count), TreeStructureError::kRange);
    PackColumns(ColumnSize{result.conditions, count}, ColumnSize{result.transitions, count},
                ColumnSize{result.tail_starts, count}, ColumnSize{result.initializers, count},
                ColumnSize{result.initializer_owners, count});
    std::pmr::vector<std::uint8_t> bound(tree.scopes.size(), &scratch);
    for (const auto& symbol : tree.symbols) {
      RequireTree(symbol.scope.value < bound.size(), TreeStructureError::kScope);
      bound[symbol.scope.value] = 1;
    }
    bool has_condition = false;
    {
      PhaseArena walk;
      std::pmr::vector<std::uint8_t> seen(tree.statements.size(), &walk);
      std::pmr::vector<Visit> pending{&walk};
      // At most one enter and one leave per uniquely owned statement.
      constexpr std::size_t kVisitsPerStatement = 2;
      RequireTree(tree.statements.size() <= std::numeric_limits<std::size_t>::max() / sizeof(Visit) / kVisitsPerStatement,
          TreeStructureError::kResourceLimit);
      const auto max_visits = tree.statements.size() * kVisitsPerStatement;
      pending.reserve(tree.statements.size());
      if (!tree.statements.empty()) pending.push_back({tree.body, false});
      while (!pending.empty()) {
        const auto visit = pending.back();
        pending.pop_back();
        const auto id = visit.statement;
        RequireTree(id.value < tree.statements.size(), TreeStructureError::kRange);
        if (!visit.finish) {
          RequireTree(!seen[id.value], TreeStructureError::kOwnership); seen[id.value] = 1;
          RequireTree(pending.size() < max_visits, TreeStructureError::kOwnership);
          pending.push_back({id, true});
          StatementChildren(tree, id, [&](StmtId child) {
            RequireTree(pending.size() < max_visits, TreeStructureError::kOwnership);
            pending.push_back({child, false});
          });
          continue;
        }
        // An already sealed statement program owns its complete continuation.
        // Do not independently relocate pieces of it into a for-update/header.
        if (!rests.anchors.empty() && (rests.anchors[id.value] || rests.elisions[id.value])) continue;
        if(nullish && !nullish->statement_forms.empty()) {
          const auto owner=nullish->statement_omitted_by[id.value].value_or(id);
          if(nullish->statement_forms[owner.value]!=NullishStatementForm::kExpression)continue;
        }
        const auto& node = tree.statements[id.value].statement;
        auto& meaning = meanings[id.value];
        std::visit([&](const auto& syntax) {
          using T = std::decay_t<decltype(syntax)>;
          if constexpr (std::is_same_v<T, ExpressionStmt>) {
            if (StatementGrammarCategory(tree, syntax.expression) == ExpressionGrammarCategory::kExpression)
              meaning = {true, true, {}, {}};
          }
          else if constexpr (std::is_same_v<T, BreakStmt> || std::is_same_v<T, ContinueStmt>) {
            const auto* transfer = &syntax;
            RequireTree(transfer->target.value < tree.statements.size(), TreeStructureError::kTarget);
            meaning = {true, false, transfer->target, false,
                std::is_same_v<T, ContinueStmt> ? LoopCompletionTransfer::kContinue : LoopCompletionTransfer::kBreak};
          } else if constexpr (std::is_same_v<T, BlockStmt>) {
            const auto* block = &syntax;
            RequireTree(block->scope.value < bound.size(), TreeStructureError::kScope);
            if (block->label || bound[block->scope.value]) return;
            meaning = Normal();
            for (std::uint32_t i = 0; i < block->child_count; ++i) {
              meaning = Follow(meaning, meanings[tree.children[block->first_child + i].value]);
            }
          } else if constexpr (std::is_same_v<T, IfStmt>) {
            const auto* branch = &syntax;
            const auto& yes = meanings[branch->consequent.value];
            const auto no = branch->alternate ? meanings[branch->alternate->value] : Normal();
            if (!yes.expressible || !no.expressible || (yes.exit && no.exit &&
                (yes.exit != no.exit || yes.transfer != no.transfer))) return;
            meaning = {true, yes.normal || no.normal, yes.exit ? yes.exit : no.exit, {},
                yes.exit ? yes.transfer : no.transfer};
          } else if constexpr (std::is_same_v<T, LoopStmt>) {
            const auto* loop = &syntax;
            auto root = loop->body;
            for (;;) {
              const auto& wrapper = std::get<BlockStmt>(tree.statements[root.value].statement);
              if (wrapper.label || bound[wrapper.scope.value]) return;
              if (wrapper.child_count != 1) break;
              const auto inner = tree.children[wrapper.first_child];
              // Preserve an already expressible header. Never descend into
              // an owned projection, handler, branch or multiple-entry block.
              if (meanings[inner.value].expressible ||
                  !std::holds_alternative<BlockStmt>(tree.statements[inner.value].statement)) break;
              if (nullish && !nullish->statement_forms.empty()) {
                const auto owner = nullish->statement_omitted_by[inner.value].value_or(inner);
                if (owner != inner || nullish->statement_forms[owner.value] !=
                    NullishStatementForm::kExpression) return;
              }
              root = inner;
            }
            const auto& body = std::get<BlockStmt>(tree.statements[root.value].statement);
            for (std::uint32_t i = 0; i < body.child_count; ++i) {
              const auto child = tree.children[body.first_child + i];
              const auto& header = meanings[child.value];
              if (header.expressible) {
                if (!header.exit) continue;
                if (header.exit == id && header.transfer == LoopCompletionTransfer::kBreak) result.conditions[id.value] = LoopConditionSyntax{i + 1, {}, root};
                break;
              }
              // A private gate has two completions. Leaving its own label
              // enters the body, normal fallthrough breaks this loop.
              // Both transfer identities stay in the verification graph.
              if (const auto* gate = std::get_if<BlockStmt>(&tree.statements[child.value].statement);
                  gate && gate->label && gate->child_count >= 2 && !bound[gate->scope.value]) {
                if (nullish && !nullish->statement_forms.empty() &&
                    (nullish->statement_omitted_by[child.value] ||
                     nullish->statement_forms[child.value] != NullishStatementForm::kExpression)) break;
                const auto last = gate->first_child + gate->child_count - 1;
                const auto test = tree.children[last-1], stop = tree.children[last];
                const auto& hit = meanings[test.value];
                const auto& miss = meanings[stop.value];
                if (!std::holds_alternative<BreakStmt>(tree.statements[stop.value].statement) ||
                    !miss.expressible || miss.exit != id || miss.transfer != LoopCompletionTransfer::kBreak ||
                    !hit.expressible || hit.exit != child || !hit.normal ||
                    hit.transfer != LoopCompletionTransfer::kBreak) break;
                const auto* predicate = std::get_if<IfStmt>(&tree.statements[test.value].statement);
                if (!predicate) break;
                const auto yes = meanings[predicate->consequent.value].literal;
                const auto no = predicate->alternate ? meanings[predicate->alternate->value].literal
                                                     : std::optional<bool>{true};
                if (!yes || !no || yes == no) break;
                bool linear = true;
                for (auto j = gate->first_child; j < last-1; ++j) {
                  const auto& prefix = meanings[tree.children[j].value];
                  if (!prefix.expressible || !prefix.normal || prefix.exit) { linear = false; break; }
                }
                if (!linear) break;
                result.headers[child.value].exits = true;
                result.headers[child.value].local_gate = true;
                result.headers[test.value].invert_completion = true;
                result.conditions[id.value] = LoopConditionSyntax{i + 1, {}, root};
                break;
              }
              if (const auto* branch = std::get_if<IfStmt>(&tree.statements[child.value].statement); branch &&
                  !(nullish && !nullish->statement_forms.empty() && nullish->statement_forms[child.value]!=NullishStatementForm::kExpression)) {
                const auto& yes = meanings[branch->consequent.value];
                const auto no = branch->alternate ? meanings[branch->alternate->value] : Normal();
                const auto exits = [&](const LoopCompletionMeaning& arm) {
                  return arm.expressible && !arm.normal && arm.exit == id && arm.transfer == LoopCompletionTransfer::kBreak;
                };
                if (exits(yes)) result.conditions[id.value] = LoopConditionSyntax{i + 1, branch->alternate, root};
                else if (exits(no)) result.conditions[id.value] = LoopConditionSyntax{i + 1, branch->consequent, root};
              }
              break;
            }
            has_condition |= result.conditions[id.value].has_value();
          } else if constexpr (std::is_same_v<T, ForOfStmt>) {
            result.syntax_only_iteration = true;
          } else {
            static_assert(std::is_same_v<T, SwitchStmt> || std::is_same_v<T, SwitchCaseStmt> || std::is_same_v<T, ForInStmt> || std::is_same_v<T, DeclarationStmt> || std::is_same_v<T, ReturnStmt> ||
                std::is_same_v<T, ThrowStmt> ||
                std::is_same_v<T, TryStmt> || std::is_same_v<T, DebuggerStmt> || std::is_same_v<T, UnrecoveredStmt>);
          }
        }, node);
        if (meaning.exit || meaning.literal.has_value()) {
          if (result.headers.empty()) result.headers.resize(tree.statements.size());
          result.headers[id.value] = {meaning.exit.has_value(), meaning.literal.has_value(),
                                      meaning.literal.value_or(false)};
        }
      }
    }
    // Transition and initializer programs are consumed only by recovered
    // loop conditions. Without one, there are no entry or update owners.
    if (has_condition) {
      PlanLoopTransitions(tree, result, bound, meanings);
      PlanLoopInitializers(tree, result, bound, meanings);
    }
    return result;
  } catch (TreeStructureError error) { return error;
  } catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit;
  } catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
}

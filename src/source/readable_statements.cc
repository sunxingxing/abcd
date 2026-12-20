// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "readable_statements.h"
#include <algorithm>
#include "discarded_read.h"
#include "tail_completion.h"
#include "original_flow.h"
#include "statement_children.h"
#include "grouping_plan.h"
#include "switch_syntax.h"
#include "cell_access.h"

namespace abcd::source {
namespace {
bool ReplacedStatement(StmtId id, const BindingInitializers& b, const NullishSyntax& n,
               const LoopSyntax& loops) {
  return b.omitted[id.value] || b.statement_values[id.value] ||
      b.declaration_values[id.value] || b.declaration_completions[id.value] ||
      loops.initializer_owners[id.value] || loops.tail_starts[id.value] ||
      (!n.statement_projections.empty() && n.statement_projections[id.value]) || n.Omission(id).has_value();
}
bool Projected(StmtId id, const BindingInitializers& b, const NullishSyntax& n,
               const LoopSyntax& loops) {
  return b.statements[id.value] || ReplacedStatement(id, b, n, loops);
}
// The base is evaluated before any key or stored value. Follow
// only eager base edges, never a conditional arm or a deferred body.
std::optional<ExprId> ReceiverAssignment(const FunctionTree& tree,
    const BindingInitializers& bindings, const NullishSyntax& nullish, StmtId id) {
  const auto& statement = tree.statements[id.value].statement;
  std::optional<ExprId> root;
  if (const auto& init = bindings.statements[id.value])
    root = std::get<AssignmentExpr>(tree.expressions[init->assignment.value].expression).value;
  else if (const auto* declaration = std::get_if<DeclarationStmt>(&statement))
    root = declaration->initializer;
  else if (const auto* effect = std::get_if<ExpressionStmt>(&statement))
    root = effect->expression;
  if (!root) return {};
  auto at = *root;
  // A plain member invocation evaluates the reference base before the
  // computed key, GetValue and arguments. Retain that reference (including
  // this) in the continuation. Never extract an argument or optional call.
  if (const auto* call = std::get_if<CallExpr>(&tree.expressions[at.value].expression)) {
    if (call->reference != CallReference::kMember || bindings.replacements[at.value] ||
        !std::holds_alternative<ExpressionStmt>(statement) || bindings.statements[id.value] ||
        (!nullish.projections.empty() && nullish.projections[at.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[at.value]) ||
        !std::holds_alternative<MemberExpr>(tree.expressions[call->callee.value].expression)) return {};
    at = call->callee;
  }
  while (!bindings.replacements[at.value]) {
    if ((!nullish.projections.empty() && nullish.projections[at.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[at.value])) return {};
    const auto& expression = tree.expressions[at.value].expression;
    if (const auto* member = std::get_if<MemberExpr>(&expression)) {
      if (member->lookup != analysis::PropertyLookup::kObject) return {};
      at = member->base;
    } else if (const auto* store = std::get_if<AssignmentExpr>(&expression)) {
      if (const auto* target = std::get_if<MemberTarget>(&store->target)) {
        if (store->lookup != analysis::PropertyLookup::kObject) return {};
        at = target->base;
      } else {
        if (at != *root && bindings.normal_stores[at.value]) return at;
        return {};
      }
    } else return {};
  }
  return {};
}

void CollectReceiverInitializers(const FunctionTree& tree, const BindingInitializers& bindings,
    const NullishSyntax& nullish, const LoopSyntax& loops, ReadableStatements& out) {
  // Keep the original lexical activation. Nested statements with an outer
  // declaration need a separate lifetime proof before narrowing their scope.
  const auto* body = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
  if (!body || bindings.scope_uses.empty() || !bindings.derived_super_prefixes.empty() ||
      tree.generator_invocation_end || tree.script_scope) return;
  for (const auto id : std::span(tree.children).subspan(body->first_child, body->child_count)) {
    if (ReplacedStatement(id, bindings, nullish, loops) || out.statements[id.value].omit_snapshot) continue;
    const auto assignment = ReceiverAssignment(tree, bindings, nullish, id);
    if (!assignment) continue;
    const auto& store = std::get<AssignmentExpr>(tree.expressions[assignment->value].expression);
    const auto binding = std::get<SymbolTarget>(store.target).symbol;
    const auto& use = bindings.scope_uses[binding.value];
    if (!use.private_temporary || !use.declaration || use.unlocated || use.retired ||
        use.capture_at_or_before_first_use || use.first != id || use.read_at_first ||
        use.writes != BindingScopeUse::Writes::kOne || bindings.Storage(binding) != binding ||
        tree.symbols[binding.value].scope != body->scope ||
        Projected(*use.declaration, bindings, nullish, loops) ||
        bindings.undefined_stores[use.declaration->value]) continue;
    out.receivers.push_back({id, *assignment, binding});
    out.receiver_declarations.push_back(*use.declaration);
  }
  std::ranges::sort(out.receivers, {}, &ReceiverInitializer::statement);
  std::ranges::sort(out.receiver_declarations);
}
// Consume the final MethodAnalysisContext::Recovery projection. In particular,
// spelling equality does not prove either stable storage or inert evaluation.
// Completion summaries are derived only for the final, verified method
// revision. Reuse Recovery's projected bindings and omission columns.
// Tree ownership order is independent of statement IDs and CFG numbering.
struct Completion {
  StmtId parent{};
  std::uint32_t depth = 0;
  bool terminal = false;  // every path returns or throws
  bool captures_break = false;
  bool plain_scope = false;
  bool writes_outer_match = false;
  bool closed = false;    // no normal path at this statement's end
};
struct Continuations {
  using Style = ReadableBranch;
  const FunctionTree& tree;
  const BindingInitializers& bindings;
  const NullishSyntax& nullish;
  const LoopSyntax& loops;
  const std::pmr::vector<std::uint8_t>& bound;
  ReadableStatements& out;
  std::pmr::vector<Completion> facts;
  std::pmr::vector<StmtId> order;
  std::pmr::vector<StmtId> transfers;

  template<class T> const T* Get(StmtId id) const {
    return std::get_if<T>(&tree.statements[id.value].statement);
  }
  bool Clear(StmtId id) const { return !Projected(id, bindings, nullish, loops); }
  ReadableStatement& Row(StmtId id) const { return out.statements[id.value]; }
  bool Hidden(StmtId id) const {
    return bindings.omitted[id.value] && Get<ExpressionStmt>(id);
  }
  bool Simple(StmtId id) const {
    const auto& row = Row(id);
    return row.branch == Style::kKeep && !row.join_previous && !row.join_next && Clear(id);
  }
  void Link(StmtId from, StmtId to) {
    if (out.continuation.empty()) out.continuation.resize(tree.statements.size());
    out.continuation[from.value] = to;
  }
  StmtId At(const BlockStmt& b, std::uint32_t i) const { return tree.children[b.first_child+i]; }
  void Summarize(std::pmr::vector<std::uint32_t>& removed) {
    for (auto pos = order.rbegin(); pos != order.rend(); ++pos) {
      const auto id = *pos;
      auto& f = facts[id.value];
      if (const auto* block = Get<BlockStmt>(id)) {
        f.plain_scope = !bound[block->scope.value] && Clear(id) &&
            tree.scopes[block->scope.value].kind == ScopeKind::kBlock &&
            (tree.native_capture_slots.empty() || tree.native_capture_slots[id.value].empty());
        for (std::uint32_t i=0;i<block->child_count;++i) {
          const auto c = At(*block,i);
          const auto& cf = facts[c.value];
          f.captures_break |= cf.captures_break;
          if (Hidden(c)) continue;
          // A trailing jump after an unconditional return/throw is dead,
          // including when a nested lexical block owns the terminal.
          if (i + 1 == block->child_count && i && !Row(c).omit_break &&
              facts[At(*block, i-1).value].terminal && Clear(id)) {
            const auto* br = Get<BreakStmt>(c);
            if (br && br->label && Get<BlockStmt>(br->target) && Simple(c)) {
              Row(c).omit_break = true;
              ++removed[br->label->value];
              facts[c.value].closed = false;
              continue;
            }
          }
          f.terminal = cf.terminal && !block->label;
          f.closed = cf.closed && !block->label;
        }
      } else if (const auto* b = Get<IfStmt>(id)) {
        const auto& yes = facts[b->consequent.value];
        f.captures_break = yes.captures_break || (b->alternate && facts[b->alternate->value].captures_break);
        if (b->alternate && Clear(id)) {
          const auto& no = facts[b->alternate->value];
          f.closed = yes.closed && no.closed;
          f.terminal = yes.terminal && no.terminal;
        }
      } else if (Get<ReturnStmt>(id) || Get<ThrowStmt>(id)) {
        f.closed = f.terminal = Clear(id);
      } else if (Get<ContinueStmt>(id)) {
        f.closed = Clear(id) && !Row(id).omit_continue;
        f.captures_break = Row(id).plain_break;
      } else if (Get<BreakStmt>(id)) {
        f.closed = Clear(id) && !Row(id).omit_break;
        f.captures_break = true;
      } else if (Get<TryStmt>(id)) {
        // Preserve try/catch/finally as one case body. Only a transfer
        // escaping its children can bind to the new switch.
        f.captures_break = !Clear(id);
        StatementChildren(tree,id,[&](StmtId child) {
          f.captures_break |= facts[child.value].captures_break;
        });
      }
      if (Get<IfStmt>(id)) ++f.depth;
      if (id != tree.body) {
        auto& parent = facts[f.parent.value];
        parent.depth = std::max(parent.depth,f.depth);
      }
    }
  }
  bool LongerThen(StmtId yes, StmtId no) const {
    const auto continues = [&](StmtId id) {
      const auto& b = *Get<BlockStmt>(id);
      for (std::uint32_t i=0; i<b.child_count; ++i) {
        const auto* branch = Get<IfStmt>(At(b,i));
        if (branch) return SingleIf(branch->consequent) ||
            (branch->alternate && SingleIf(*branch->alternate));
      }
      return false;
    };
    return continues(yes) && !continues(no);
  }
  bool SingleIf(StmtId id) const {
    const auto* block = Get<BlockStmt>(id);
    if (!block || block->label || !facts[id.value].plain_scope) return false;
    bool found = false;
    for (std::uint32_t i=0;i<block->child_count;++i) {
      const auto child = At(*block,i);
      if (Hidden(child)) continue;
      if (found || !Get<IfStmt>(child) || !Simple(child)) return false;
      found = true;
    }
    return found;
  }
  // A transparent spine consists solely of empty lexical scopes and
  // unprojected decisions. Crossing a handler, loop or switch is forbidden.
  bool OpenPath(StmtId jump, StmtId target) const {
    auto p = facts[jump.value].parent;
    while (true) {
      if (Get<BlockStmt>(p)) {
        if (!facts[p.value].plain_scope) return false;
      } else if (!Get<IfStmt>(p)) return false;
      const auto style = Row(p).branch;
      if (style != Style::kKeep && style != Style::kDetached && style != Style::kFlat) return false;
      if (p == target) return true;
      if (p == tree.body) return false;
      p = facts[p.value].parent;
    }
  }
  // If all edges to the continuation are explicit, and precisely one
  // enters it, it can be emitted at that transfer. Preserve the original
  // next join if this suffix itself can complete normally.
  void Relocate(StmtId parent, const BlockStmt& b, StmtId id, const BlockStmt& block,
                StmtId jump, std::pmr::vector<std::uint32_t>& uses,
                std::pmr::vector<std::uint32_t>& removed) {
    if (b.child_count < 2 || !b.label || !facts[parent.value].plain_scope ||
        !block.child_count || !Simple(parent) || Row(id).omit_label ||
        !Simple(jump) || Row(jump).omit_break || !OpenPath(jump,id)) return;
    const auto end = At(block,block.child_count-1);
    // In a detached block only child zero remains on this path. Its
    // closed completion was already checked when the suffix moved.
    if (Row(id).branch != Style::kDetached &&
        (!facts[end.value].closed || Row(end).omit_break || !Simple(end))) return;
    const auto tail = At(b,b.child_count-1);
    const bool falls_through = !facts[tail.value].closed || Row(tail).omit_break;
    if (falls_through && (removed[b.label->value] || Row(parent).omit_label)) return;
    if (removed[b.label->value] && !Row(parent).omit_label) {
      // A folded guard in the suffix skips to the end of its original
      // label. Its false edge must not become a fallthrough into the
      // caller of a relocated suffix. Restore that one explicit edge
      // before moving, or keep the original region intact.
      std::optional<StmtId> guard;
      for (std::uint32_t i = 1; i < b.child_count; ++i) {
        const auto child = At(b,i);
        if (Row(child).branch == Style::kGuardSuffix && Get<IfStmt>(child)) {
          guard = child;
          break;
        }
      }
      if (guard) {
        Row(*guard).branch = Style::kKeep;
        --removed[b.label->value];
      }
    }
    if (falls_through) {
      ++uses[b.label->value];
      Row(jump).branch = Style::kRelocateJoin;
    } else Row(jump).branch = Style::kRelocate;
    Link(jump,parent);
    Row(parent).branch = Style::kDetached;
    Row(id).omit_label = true;
    ++removed[block.label->value];
  }

  // Two nested labels describe a sequence of tests with one success
  // continuation. Store the actual predicate outcome only when intervening
  // statements prevent a short-circuit expression. Leaving the lexical
  // block before the shared body preserves distinct bindings on each side.
  void Match(StmtId parent, const BlockStmt& b, StmtId id, const BlockStmt& block,
             const std::pmr::vector<std::uint32_t>& uses,
             std::pmr::vector<std::uint32_t>& removed, std::pmr::vector<StmtId>& tests,
             bool allow_initializer = false) {
    if (!b.label || b.child_count < 2 || block.child_count < 2 ||
        uses[b.label->value] != 1 || removed[b.label->value] || removed[block.label->value] ||
        !Simple(parent) || !Simple(id) || facts[parent.value].writes_outer_match ||
        !tree.native_capture_slots.empty() ||
        !facts[parent.value].plain_scope) return;
    const auto last = At(block,block.child_count-1);
    const auto* leave = Get<BreakStmt>(last);
    if (!leave || leave->target != parent || !Simple(last) || Row(last).omit_break) return;
    tests.clear();
    for (std::uint32_t i=0; i+1<block.child_count; ++i) {
      const auto c = At(block,i);
      const auto* test = Get<IfStmt>(c);
      if (!test || test->alternate || !Simple(c)) continue;
      // An assignment already folded into the predicate may leave an
      // omitted expression before the transfer. Keep every visible effect.
      if (OnlyExit(test->consequent,id)) tests.push_back(c);
    }
    if (tests.size() < 2 || tests.size() != uses[block.label->value] ||
        tests.back() != At(block,block.child_count-2)) return;
    // Each retry gets a separate lexical block ending at its predicate.
    // Scope uses are in statement preorder, not statement ID order. A
    // private projected initializer starts its range here. Its last use
    // must be in this retry, never in a sibling retry or the shared body.
    std::size_t segment = 0;
    for (std::uint32_t i=0; i+1<block.child_count; ++i) {
      const auto c = At(block,i);
      if (segment && (Get<DeclarationStmt>(c) || bindings.statements[c.value])) {
        const auto& init = bindings.statements[c.value];
        if (!allow_initializer || !init || !LocalDeclaration(c)) return;
        const auto& use = bindings.scope_uses[init->symbol.value];
        if (!use.closed_storage || !use.last || use.retired) return;
        // In the final retry only the outer transfer follows the predicate.
        if (*use.last != tests[segment] && *use.last != c &&
            (segment+1 != tests.size() || facts[use.last->value].parent != id ||
             *use.last == last)) return;
      }
      if (c == tests[segment] && ++segment == tests.size()) break;
    }
    out.match_binding = true;
    Row(parent).branch = Style::kMatchScope;
    Row(id).branch = Style::kMatchBody;
    Row(parent).omit_label = Row(id).omit_label = true;
    // Adjacent tests reach the same body. Finish the assignment and
    // open a retry scope only at the end of a short-circuit group.
    bool first_group = true;
    std::size_t next = 0;
    for (std::uint32_t i=0; next<tests.size(); ++i) {
      const auto c = At(block,i);
      if (c != tests[next]) continue;
      auto& row = Row(c);
      ++next;
      row.join_next = next < tests.size() && At(block,i+1) == tests[next];
      if (row.join_next) Row(tests[next]).join_previous = true;
      row.branch = next == tests.size() ? Style::kMatchThen :
          first_group && !row.join_next ? Style::kMatchTest : Style::kMatchNext;
      if (!row.join_next) first_group = false;
    }
    Row(last).omit_break = true;
    removed[block.label->value] = uses[block.label->value];
    ++removed[b.label->value];
  }
  bool Loop(StmtId id) const {
    return Get<LoopStmt>(id) || Get<ForInStmt>(id) || Get<ForOfStmt>(id);
  }
  // A break out of the last loop and its enclosing block has the same
  // iterator-close boundary. Never shorten across a second break target.
  bool LocalLoop(StmtId jump, StmtId loop) const {
    if (!Loop(loop) || !Simple(loop) || !Simple(jump) || Row(jump).omit_break) return false;
    for (auto item = jump; facts[item.value].parent != loop;) {
      const auto p = facts[item.value].parent;
      if (p == tree.body) return false;
      const auto* branch = Get<IfStmt>(p);
      if (!branch && !Get<BlockStmt>(p)) return false;
      if (!Simple(p)) {
        // Dropping an empty arm preserves the break target of the retained
        // arm. A dispatch or any other rewritten owner is still a barrier.
        const auto& row = Row(p);
        if (!branch || !Clear(p) || row.join_next || row.join_previous ||
            !((row.branch == Style::kInvert && branch->alternate == item) ||
              (row.branch == Style::kDropElse && branch->consequent == item))) return false;
      }
      item = p;
    }
    return true;
  }
  bool LoopPair(StmtId parent, const BlockStmt& b, StmtId id, const BlockStmt& block,
                StmtId jump, std::pmr::vector<std::uint32_t>& uses,
                std::pmr::vector<std::uint32_t>& removed) {
    if (!b.label || b.child_count < 2 || block.child_count < 2 || !Simple(id) ||
        uses[b.label->value] != 1 || removed[b.label->value] ||
        !facts[parent.value].plain_scope || !facts[id.value].plain_scope ||
        !tree.native_capture_slots.empty()) return false;
    const auto last = At(block,block.child_count-1);
    const auto* leave = Get<BreakStmt>(last);
    const auto loop = At(block,0);
    if (!leave || leave->target != parent || !Simple(last) || Row(last).omit_break ||
        facts[parent.value].writes_outer_match || !LocalLoop(jump,loop)) return false;
    // Plans are selected outermost first. Do not introduce a nested
    // matched binding between this write and its lexical owner.
    for (auto p = facts[jump.value].parent; p != loop; p = facts[p.value].parent)
      facts[p.value].writes_outer_match = true;
    out.match_binding = true;
    Row(parent).branch = Style::kMatchScope;
    Row(id).branch = Style::kMatchBody;
    // Without a miss body there is no negative guard to open.
    if (block.child_count > 2) Row(loop).branch = Style::kMatchLoop;
    Row(jump).branch = Style::kMatchBreak;
    Row(last).omit_break = true;
    ++removed[block.label->value];
    ++removed[b.label->value];
    return true;
  }
  // Both edges to the suffix are the terminal transfers of one decision.
  // Move the suffix after that decision, outside both lexical arms. The
  // ordinary relocation proof still checks the enclosing spine, terminal
  // fallthrough and the next outer continuation.
  void JoinArms(StmtId parent, const BlockStmt& b, StmtId target, const BlockStmt& block,
                StmtId source, std::pmr::vector<std::uint32_t>& uses,
                std::pmr::vector<std::uint32_t>& removed) {
    if (source == tree.body) return;
    const auto owner = facts[facts[source.value].parent.value].parent;
    const auto* branch = Get<IfStmt>(owner);
    if (!branch || !branch->alternate || !Simple(owner) ||
        !Get<BlockStmt>(facts[owner.value].parent)) return;
    const auto transfer = [&](StmtId arm) -> std::optional<StmtId> {
      const auto* list = Get<BlockStmt>(arm);
      if (!list || list->label || !list->child_count || !Simple(arm)) return {};
      const auto id = At(*list,list->child_count-1);
      const auto* jump = Get<BreakStmt>(id);
      if (!jump || jump->target != target || jump->label != block.label ||
          !Simple(id) || Row(id).omit_break) return {};
      return id;
    };
    const auto yes = transfer(branch->consequent);
    const auto no = transfer(*branch->alternate);
    if (!yes || !no) return;
    Relocate(parent,b,target,block,owner,uses,removed);
    auto& style = Row(owner).branch;
    if (style != Style::kRelocate && style != Style::kRelocateJoin) return;
    style = style == Style::kRelocate ? Style::kJoinedArms : Style::kJoinedArmsExit;
    Row(*yes).omit_break = true;
    Row(*no).omit_break = true;
    ++removed[block.label->value];
  }
  // A relocated suffix can end at the same label as the other branch.
  // Trace actual printed continuations, including the synthetic exit of
  // the final suffix. No edits until every incoming edge is accounted for.
  void JoinMovedArms(StmtId target, StmtId source, std::pmr::vector<StmtId>& path,
                     std::pmr::vector<std::uint32_t>& uses,
                     std::pmr::vector<std::uint32_t>& removed) {
    if (source == tree.body || Row(target).branch != Style::kDetached) return;
    const auto& block = *Get<BlockStmt>(target);
    const auto key = block.label->value;
    const auto parent = facts[target.value].parent;
    const auto* list = Get<BlockStmt>(parent);
    if (!list || !list->child_count || At(*list,0) != target || !Simple(parent) ||
        removed[key] || uses[key] < 2) return;
    const auto first = facts[facts[source.value].parent.value].parent;
    auto current = first;
    path.clear();
    for (;;) {
      const auto* test = Get<IfStmt>(current);
      if (!test || !test->alternate || !Simple(current) ||
          !Get<BlockStmt>(facts[current.value].parent)) return;
      const auto arm = [&](StmtId id) -> std::optional<StmtId> {
        const auto* b = Get<BlockStmt>(id);
        if (!b || b->label || b->child_count != 1 || !Simple(id) ||
            !facts[id.value].plain_scope) return {};
        return At(*b,0);
      };
      const auto yes = arm(test->consequent);
      const auto no = arm(*test->alternate);
      if (!yes || !no) return;
      const bool invert = Simple(*yes);
      const auto direct = invert ? *yes : *no;
      const auto move = invert ? *no : *yes;
      const auto* jump = Get<BreakStmt>(direct);
      if (!jump || jump->target != target || jump->label != block.label ||
          !Simple(direct) || Row(direct).omit_break) return;
      path.push_back(direct);
      if (path.size() >= uses[key]) return;
      const auto style = Row(move).branch;
      if (style != Style::kRelocate && style != Style::kRelocateJoin) return;
      const auto next = out.continuation[move.value];
      if (style == Style::kRelocateJoin) {
        if (next != target || path.size()+1 != uses[key]) return;
        Relocate(parent,*list,target,block,first,uses,removed);
        auto& root = Row(first).branch;
        if (root != Style::kRelocate && root != Style::kRelocateJoin) return;
        root = root == Style::kRelocate ? Style::kJoinedArms : Style::kJoinedArmsExit;
        Row(move).branch = Style::kRelocate;
        auto previous = first;
        for (const auto edge : path) {
          Row(edge).omit_break = true;
          const auto body = facts[edge.value].parent;
          const auto owner = facts[body.value].parent;
          if (owner != first) {
            Row(owner).branch = Get<IfStmt>(owner)->consequent == body ? Style::kInvert : Style::kDropElse;
            // No prefix between these two predicates: short-circuit
            // them in order. Any intervening statement keeps the block.
            const auto& suffix = *Get<BlockStmt>(facts[owner.value].parent);
            if (suffix.child_count == 2) {
              Row(previous).join_next = true;
              Row(owner).join_previous = true;
            }
          }
          previous = owner;
        }
        removed[key] = uses[key];
        return;
      }
      const auto& suffix = *Get<BlockStmt>(next);
      current = At(suffix,suffix.child_count-1);
    }
  }
  void Exits(std::pmr::vector<std::uint32_t>& uses,
             std::pmr::vector<std::uint32_t>& removed, std::pmr::vector<StmtId>& tests,
             std::pmr::vector<StmtId>& source) {
    if (uses.empty()) return;
    for (auto id : transfers)
      if (const auto* jump = Get<BreakStmt>(id); jump && jump->label)
        source.at(jump->label->value) = id;
    for (auto parent : order) {
      const auto* b = Get<BlockStmt>(parent);
      if (!b || !b->child_count || !Simple(parent)) continue;
      const auto id = At(*b,0);
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || block->label->value >= uses.size()) continue;
      const auto label = block->label->value;
      if (removed[label]) continue;
      if (uses[label] == 2) JoinArms(parent,*b,id,*block,source[label],uses,removed);
      if (uses[label] > 1 && !removed[label]) Match(parent,*b,id,*block,uses,removed,tests);
      if (uses[label] == 1 && source[label] != tree.body &&
          !LoopPair(parent,*b,id,*block,source[label],uses,removed))
        Relocate(parent,*b,id,*block,source[label],uses,removed);
    }
    if (!out.continuation.empty()) for (auto target : tree.labels) {
      const auto* b = Get<BlockStmt>(target);
      if (b && b->label && Row(target).branch == Style::kDetached)
        JoinMovedArms(target,source[b->label->value],tests,uses,removed);
    }
    for (auto id : transfers) {
      const auto* jump = Get<BreakStmt>(id);
      if (!jump || !jump->label || !Simple(id) || Row(id).omit_break) continue;
      const auto target = jump->target;
      const auto* b = Get<BlockStmt>(target);
      if (!b || !b->child_count || !Simple(target)) continue;
      if (LocalLoop(id,At(*b,b->child_count-1))) {
        Row(id).branch = Style::kLoopExit;
        ++removed[jump->label->value];
      }
    }
  }
  // A detached list has two distinct ends: child zero stays inside
  // its label, but the suffix completes at the original transfer site.
  // Reconstruct only normal tail edges after all moves have settled.
  // Never follow a synthetic join, which still has an explicit transfer.
  void MovedTails(std::pmr::vector<std::uint32_t>& removed) {
    if (out.continuation.empty()) return;
    std::pmr::vector<StmtId> site(order.get_allocator());
    for (auto edge : transfers) {
      if (Row(edge).branch != Style::kRelocate) continue;
      if (site.empty()) site.resize(tree.statements.size(),tree.body);
      site[out.continuation[edge.value].value] = edge;
    }
    if (site.empty()) return;
    for (auto edge : transfers) {
      const auto* jump = Get<BreakStmt>(edge);
      if (!jump || !jump->label || !Simple(edge) || Row(edge).omit_break ||
          Row(edge).plain_break || !Get<BlockStmt>(jump->target)) continue;
      auto item = edge;
      bool moved = false;
      while (item != jump->target && item != tree.body) {
        const auto parent = facts[item.value].parent;
        const auto style = Row(parent).branch;
        if (!Clear(parent)) break;
        if (const auto* block = Get<BlockStmt>(parent)) {
          if (style == Style::kDetached) {
            if (item != At(*block,0)) {
              if (item != At(*block,block->child_count-1) || site[parent.value] == tree.body) break;
              item = site[parent.value];
              moved = true;
              continue;
            }
          } else if ((style != Style::kFlat && !Simple(parent)) ||
                     item != At(*block,block->child_count-1)) break;
        } else if (const auto* test = Get<IfStmt>(parent)) {
          if (!(Simple(parent) || (style == Style::kEndThen && test->alternate == item) ||
                (style == Style::kEndElse && test->consequent == item) ||
                (style == Style::kDropElse && test->consequent == item) ||
                (style == Style::kInvert && test->alternate == item))) break;
        } else break;
        item = parent;
      }
      if (!moved || item != jump->target) continue;
      const auto arm = facts[edge.value].parent;
      const auto* body = Get<BlockStmt>(arm);
      if (!body) continue;
      if (body->child_count == 1) {
        const auto owner = facts[arm.value].parent;
        const auto* test = Get<IfStmt>(owner);
        if (!test || !test->alternate || !Simple(owner) || body->label ||
            !facts[arm.value].plain_scope) continue;
        Row(owner).branch = test->consequent == arm ? Style::kInvert : Style::kDropElse;
      }
      Row(edge).omit_break = true;
      ++removed[jump->label->value];
    }
  }

  bool ExitTo(StmtId jump, StmtId target) const {
    const auto* edge = Get<BreakStmt>(jump);
    return edge && edge->target == target && edge->label == Get<BlockStmt>(target)->label &&
        Simple(jump) && !Row(jump).omit_break && !Row(jump).plain_break;
  }
  bool OnlyExit(StmtId arm, StmtId target) const {
    const auto* body = Get<BlockStmt>(arm);
    if (!body || body->label || !body->child_count || !Simple(arm) ||
        !facts[arm.value].plain_scope) return false;
    for (unsigned i=0; i+1<body->child_count; ++i)
      if (!Hidden(At(*body,i))) return false;
    return ExitTo(At(*body,body->child_count-1),target);
  }
  struct Choice {
    Style branch;
    Style tail = Style::kKeep;
    bool both_exit = false;
  };
  // A nested decision may enter the enclosing suffix by leaving its
  // own block, or execute its local effects and then skip that suffix.
  // The inner label must have exactly one entry to its continuation.
  std::optional<Choice> NestedChoice(StmtId id, StmtId owner,
                                     const std::pmr::vector<std::uint32_t>& uses) const {
    const auto* block = Get<BlockStmt>(id);
    if (!block || !block->label || block->child_count < 2 || !Simple(id) ||
        !facts[id.value].plain_scope || uses[block->label->value] != 1) return {};
    const auto head = At(*block,0);
    const auto* test = Get<IfStmt>(head);
    const auto& row = Row(head);
    if (!test || !Clear(head) || row.join_next || row.join_previous) return {};
    // A child label may already have folded its empty arm into a guard.
    // Keep its original exit polarity when consuming it in a wider choice.
    const bool inverted = row.branch == Style::kInvert || row.exit_in_alternate;
    if (row.branch != Style::kGuardSuffix &&
        (test->alternate ? (!inverted && row.branch != Style::kDropElse)
                         : row.branch != Style::kKeep)) return {};
    if (!OnlyExit(inverted ? *test->alternate : test->consequent,id)) return {};
    bool effects = false;
    for (unsigned i=1; i+1<block->child_count; ++i) {
      const auto child = At(*block,i);
      if (Hidden(child)) continue;
      if (!Simple(child)) return {};
      effects = true;
    }
    const auto last = At(*block,block->child_count-1);
    if (ExitTo(last,owner)) return Choice{effects ? Style::kChoiceElse : Style::kChoiceGate};
    const auto* second = Get<IfStmt>(last);
    if (!second || !Clear(last) || Row(last).join_previous || Row(last).join_next) return {};
    // Guards may already have lifted the other arm after a return.
    // Both original arms are checked below before replacing that layout.
    const auto layout = Row(last).branch;
    if (layout != Style::kKeep && layout != Style::kEndThen && layout != Style::kEndElse) return {};
    if (!second->alternate) {
      if (effects || test->alternate || !OnlyExit(second->consequent,owner)) return {};
      return Choice{Style::kGuardSuffix};
    }
    // If both tails leave the owner, move the common suffix to the
    // outer else. Remove only the final transfers, never their effects.
    const auto exits = [&](StmtId arm) {
      const auto* body = Get<BlockStmt>(arm);
      return body && !body->label && body->child_count && Simple(arm) &&
          ExitTo(At(*body,body->child_count-1),owner);
    };
    if (layout == Style::kKeep && exits(second->consequent) && exits(*second->alternate)) {
      const bool yes = OnlyExit(second->consequent,owner);
      const bool no = OnlyExit(*second->alternate,owner);
      if (yes && no) return {};
      return Choice{Style::kChoiceElse,yes ? Style::kInvert : no ? Style::kDropElse : Style::kKeep,true};
    }
    // One arm bypasses the suffix, the other must still transfer control.
    // Preserve that arm verbatim, including effects before its transfer.
    const auto terminal = [&](StmtId arm) {
      const auto* body = Get<BlockStmt>(arm);
      if (!body || body->label || !body->child_count || !Simple(arm)) return false;
      const auto end = At(*body,body->child_count-1);
      if (!Simple(end) || Row(end).omit_break || Row(end).omit_continue) return false;
      if (const auto* edge = Get<BreakStmt>(end)) return edge->target != owner && edge->target != id;
      return Get<ReturnStmt>(end) || Get<ThrowStmt>(end) || Get<ContinueStmt>(end);
    };
    if (OnlyExit(*second->alternate,owner) && terminal(second->consequent))
      return Choice{Style::kChoiceElse,Style::kDropElse};
    if (OnlyExit(second->consequent,owner) && terminal(*second->alternate))
      return Choice{Style::kChoiceElse,Style::kInvert};
    return {};
  }
  // A branch finishing at the end of this very block bypasses precisely
  // the remaining siblings. Keep any prefix effects inside that arm and
  // make the rest its alternative. Only split a lexical scope if the
  // binding projection proves the moved declarations private to the suffix.
  using AlternativeList = std::pmr::vector<std::pair<StmtId, Choice>>;
  void Alternatives(const std::pmr::vector<std::uint32_t>& uses,
                    std::pmr::vector<std::uint32_t>& removed,
                    AlternativeList& tests, bool nested) {
    for (auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || !Simple(id) || !facts[id.value].plain_scope ||
          block->child_count < 2) continue;
      const auto key = block->label->value;
      if (removed[key] >= uses[key]) continue;
      tests.clear();
      std::size_t extra_exits = 0;
      const auto collect = [&](StmtId child) {
        if (nested && Get<BlockStmt>(child)) {
          if (auto choice = NestedChoice(child,id,uses)) {
            tests.emplace_back(child,*choice);
            extra_exits += choice->both_exit;
          }
          return;
        }
        const auto* branch = Get<IfStmt>(child);
        if (!branch) return;
        const auto& row = Row(child);
        const bool inverted = row.branch == Style::kInvert;
        if (branch->alternate) {
          // Reuse the empty-arm proof, without reopening joined predicates
          // or claiming candidates before switch recovery has finished.
          if (!nested || (!inverted && row.branch != Style::kDropElse) ||
              row.join_previous || row.join_next || !Clear(child)) return;
        } else if (!Simple(child)) return;
        const auto arm = inverted ? *branch->alternate : branch->consequent;
        const auto* body = Get<BlockStmt>(arm);
        if (!body || body->label || !Simple(arm) || !body->child_count ||
            !facts[arm.value].plain_scope) return;
        if (ExitTo(At(*body,body->child_count-1),id))
          tests.emplace_back(child,Choice{Style::kKeep});
      };
      bool safe = true;
      for (unsigned i = 0; i < block->child_count; ++i) {
        const auto child = At(*block,i);
        const auto style = Row(child).branch;
        // Existing prefix guards enclose all following choices.
        if ((style == Style::kGuardSuffix && (!nested || !tests.empty())) ||
            style == Style::kExitTail ||
            style == Style::kGuardTail || style == Style::kMatchLoop ||
            style == Style::kMatchBody || style == Style::kCaseTail ||
            (!tests.empty() && !LocalDeclaration(child))) { safe = false; break; }
        if (i+1 < block->child_count) collect(child);
      }
      // A choice ending in a direct exit bypasses the owner's suffix.
      // Earlier exits in that same arm therefore skip only its local tail.
      // Use the pending choices as a worklist and commit all levels together.
      for (std::size_t pos=0; safe && pos<tests.size() &&
           tests.size()+extra_exits+removed[key]<uses[key]; ++pos) {
        const auto [test,choice] = tests[pos];
        if (choice.branch != Style::kChoiceElse) continue;
        const auto& inner = *Get<BlockStmt>(test);
        if (!ExitTo(At(inner,inner.child_count-1),id)) continue;
        const auto before = tests.size();
        auto end = inner.child_count-1;
        while (end>1 && Hidden(At(inner,end-1))) --end;
        for (unsigned i=1; i<end; ++i) {
          const auto child = At(inner,i);
          if (tests.size()!=before && !LocalDeclaration(child)) { safe=false; break; }
          if (i+1<end) collect(child);
        }
      }
      if (!safe || tests.empty() || tests.size() + extra_exits + removed[key] != uses[key] ||
          tests.size() + facts[id.value].depth > 10) continue;
      for (auto [test,choice] : tests) {
        if (const auto* inner = Get<BlockStmt>(test)) {
          const auto head = At(*inner,0);
          const auto style = choice.branch;
          const auto last = At(*inner,inner->child_count-1);
          Row(test).branch = style;
          removed[inner->label->value] = uses[inner->label->value];
          if (style == Style::kGuardSuffix) {
            // The suffix runs when P takes the inner exit, or when P and Q
            // both fall through. Short circuiting keeps the order P || !Q.
            Row(head).branch = Style::kDisjunct;
            auto& second = Row(last);
            second.branch = Style::kNegatedDisjunct;
            second.join_previous = true;
            continue;
          }
          SetChoicePredicate(head,style);
          if (choice.both_exit) {
            const auto& tail = *Get<IfStmt>(last);
            for (const auto arm : {tail.consequent,*tail.alternate}) {
              const auto& body = *Get<BlockStmt>(arm);
              Row(At(body,body.child_count-1)).omit_break = true;
            }
          }
          if (Get<BreakStmt>(last)) Row(last).omit_break = true;
          else Row(last).branch = choice.tail;
          continue;
        }
        const auto& branch = *Get<IfStmt>(test);
        auto& row = Row(test);
        row.exit_in_alternate = row.branch == Style::kInvert;
        const auto arm = row.exit_in_alternate ? *branch.alternate : branch.consequent;
        if (OnlyExit(arm,id)) row.branch = Style::kGuardSuffix;
        else {
          const auto& body = *Get<BlockStmt>(arm);
          row.branch = Style::kElseSuffix;
          Row(At(body,body.child_count-1)).omit_break = true;
        }
      }
      removed[key] = uses[key];
    }
  }

  // A search loop with explicit success transfers and a fallback after
  // exhaustion needs one outcome, regardless of how many arms succeed.
  // Admit only transfers to the same destination from the innermost loop.
  void SearchLoops(const std::pmr::vector<std::uint32_t>& uses,
                   std::pmr::vector<std::uint32_t>& removed) {
    if (!tree.native_capture_slots.empty()) return;
    // Bucket eligible edges by destination without rescanning all
    // transfers per loop. An ineligible reference prevents publication.
    std::pmr::vector<unsigned> hits(order.get_allocator());
    for (auto jump : transfers) {
      const auto* br = Get<BreakStmt>(jump);
      if (!br || !br->label || !Simple(jump) || Row(jump).omit_break ||
          Row(jump).plain_break || removed[br->label->value]) continue;
      const auto id = br->target;
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || !Simple(id) || !facts[id.value].plain_scope ||
          facts[id.value].writes_outer_match || block->child_count < 2) continue;
      const auto loop = At(*block,0);
      if (Get<LoopStmt>(loop) || !LocalLoop(jump,loop)) continue;
      if (hits.empty()) hits.resize(uses.size());
      const auto key = br->label->value;
      if (++hits[key] != uses[key]) continue;
      bool safe = true, fallback = false;
      for (unsigned i=1; i<block->child_count; ++i) {
        const auto child = At(*block,i);
        if (Hidden(child) || (Get<BreakStmt>(child) && Row(child).omit_break)) continue;
        if (!Get<ExpressionStmt>(child) || !Simple(child)) { safe=false; break; }
        fallback = true;
      }
      if (!safe || !fallback) continue;
      out.match_binding = true;
      Row(id).branch = Style::kMatchScope;
      Row(loop).branch = Style::kMatchLoop;
      removed[key] = hits[key];
    }
    if (hits.empty()) return;
    for (auto edge : transfers) {
      const auto* br = Get<BreakStmt>(edge);
      if (br && br->label && hits[br->label->value] == uses[br->label->value] &&
          Row(br->target).branch == Style::kMatchScope) Row(edge).branch = Style::kMatchBreak;
    }
  }
  // Copy only lexical-independent constants. The original return keeps
  // its source extent for paths that reach the common continuation.
  Style ReturnStyle(StmtId end) const {
    const auto* ret = Get<ReturnStmt>(end);
    if (!ret || ret->implicit_receiver || !Simple(end) ||
        !bindings.frame_resets_return.empty() || !bindings.frame_transfers_return.empty())
      return Style::kKeep;
    if (!ret->value)
      return facts[end.value].parent == tree.body && tree.callable == CallableKind::kFunction
          ? Style::kKeep : Style::kReturn;
    const auto expr = *ret->value;
    if (bindings.replacements[expr.value] ||
        (!nullish.projections.empty() && nullish.projections[expr.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[expr.value]))
      return Style::kKeep;
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[expr.value].expression);
    if (!literal) return Style::kKeep;
    if (const auto* value = std::get_if<BooleanLiteral>(literal))
      return value->value ? Style::kReturnTrue : Style::kReturnFalse;
    if (std::holds_alternative<NullLiteral>(*literal)) return Style::kReturnNull;
    return Style::kKeep;
  }
  // Inspect only transfers. Their parent links identify the exact return
  // site without marking/unmarking every statement of the method.
  void ReturnExits(std::pmr::vector<std::uint32_t>& removed) {
    for (auto id : transfers) {
      const auto* jump = Get<BreakStmt>(id);
      if (!jump || !jump->label || Row(id).omit_break || !Simple(id)) continue;
      const auto target = jump->target;
      const auto* block = Get<BlockStmt>(target);
      if (!block || !block->label || !Simple(target)) continue;
      const auto parent = facts[target.value].parent;
      const auto* b = Get<BlockStmt>(parent);
      if (!b || b->child_count < 2 || !Simple(parent) || At(*b,b->child_count-2) != target) continue;
      const auto style = ReturnStyle(At(*b,b->child_count-1));
      if (style == Style::kKeep) continue;
      // A previously detached suffix moves the jump with its lexical
      // context. Its original target and literal continuation still apply.
      // Never cross a handler, loop, switch or initializer projection.
      auto p = facts[id.value].parent;
      while (p != target && p != tree.body && (Get<BlockStmt>(p) || Get<IfStmt>(p)) &&
             (Simple(p) || Row(p).branch == Style::kDetached)) p = facts[p.value].parent;
      if (p != target) continue;
      Row(id).branch = style;
      ++removed[jump->label->value];
    }
  }
  // A single guard can jump to a terminal suffix even when its parent
  // has a lexical prefix. Neither arm may reach the other. Keep the suffix
  // in the same protected region and never cross a binding introduction.
  void TerminalGuards(const std::pmr::vector<std::uint32_t>& uses) {
    for (auto guard : order) {
      if (Row(guard).branch != Style::kGuardSuffix || !Get<IfStmt>(guard)) continue;
      const auto id = facts[guard.value].parent;
      const auto& block = *Get<BlockStmt>(id);
      if (id == tree.body || !Simple(id) || !facts[id.value].plain_scope ||
          uses[block.label->value] != 1 || facts[id.value].depth < 2 ||
          !facts[At(block,block.child_count-1).value].closed) continue;
      const auto parent = facts[id.value].parent;
      const auto* list = Get<BlockStmt>(parent);
      if (!list || !Simple(parent) || parent == tree.body || !facts[parent.value].depth ||
          !tree.native_capture_slots.empty()) continue;
      const auto tail = At(*list,list->child_count-1);
      if (!facts[tail.value].terminal || !Simple(tail)) continue;
      auto j = list->child_count;
      while (j) {
        const auto c = At(*list,--j);
        if (c == id) break;
        if (!Hidden(c) && (!Simple(c) || !(Get<ReturnStmt>(c) || Get<ThrowStmt>(c) ||
            Get<ExpressionStmt>(c)))) break;
      }
      if (At(*list,j) != id) continue;
      Row(guard).branch = Style::kGuardTransfer;
      Row(id).branch = Style::kExitTail;
      Link(guard,parent);
    }
  }
  // Prefer a direct next decision over an action that merely contains
  // another conditional. Otherwise a dispatch ladder nests under each
  // action's inverse guard. Examine each single-entry suffix at most once.
  unsigned MovedDecision(const BlockStmt& b) const {
    if (b.child_count != 1) return false;
    const auto jump = At(b,0);
    if (Row(jump).branch != Style::kRelocate && Row(jump).branch != Style::kRelocateJoin) return false;
    const auto& owner = *Get<BlockStmt>(out.continuation[jump.value]);
    bool first = true;
    for (std::uint32_t j=1; j<owner.child_count; ++j) {
      const auto c = At(owner,j);
      if (Hidden(c)) continue;
      if (Get<IfStmt>(c)) return first ? 2U : 1U;
      if (facts[c.value].depth > 1) return 1;
      first = false;
    }
    return 0;
  }
  // Invert a terminal arm and move its short terminal continuation into
  // the guard. Both sets of statements keep their order and lexical owners.
  void TailGuard(StmtId id, const BlockStmt& block) {
    if (id == tree.body || block.child_count < 2 || Row(id).branch == Style::kDetached ||
        Row(id).branch == Style::kExitTail ||
        !facts[At(block,block.child_count-1).value].terminal ||
        !tree.native_capture_slots.empty()) return;
    std::uint32_t suffix_depth = 0;
    for (std::uint32_t i=block.child_count-1; i>0; --i) {
      const auto suffix = At(block,i);
      if (!Hidden(suffix) && ((!Simple(suffix) && !Get<ExpressionStmt>(suffix)) || bindings.statements[suffix.value] || Get<DeclarationStmt>(suffix) ||
          Get<BlockStmt>(suffix) || Get<LoopStmt>(suffix) || Get<TryStmt>(suffix))) break;
      suffix_depth = std::max(suffix_depth,facts[suffix.value].depth);
      const auto prev = At(block,i-1);
      const auto* b = Get<IfStmt>(prev);
      if (!b || b->alternate || !Simple(prev) || !Simple(b->consequent) ||
          !facts[b->consequent.value].closed || !Get<BlockStmt>(b->consequent) ||
          facts[b->consequent.value].depth <= suffix_depth) continue;
      const auto& body = *Get<BlockStmt>(b->consequent);
      if (body.child_count <= 1 && !SingleIf(b->consequent)) return;
      Row(prev).branch = Style::kGuardTail;
      Link(prev,id);
      if (facts[b->consequent.value].plain_scope) Row(b->consequent).branch = Style::kFlat;
      return;
    }
  }
  // Reuse the committed projection's statement identities. In a transparent
  // block a direct transfer skips exactly the suffix after its condition.
  // No lexical declarations, loop updates or handlers may be split.
  bool LocalDeclaration(StmtId id) const {
    const auto& init=bindings.statements[id.value];
    if (!init) return !Get<DeclarationStmt>(id) || bindings.omitted[id.value];
    if (bindings.scope_uses.empty()) return false;
    const auto& use=bindings.scope_uses[init->symbol.value];
    return use.private_temporary && !use.unlocated && !use.capture_at_or_before_first_use &&
        use.first==id && !use.read_at_first && bindings.Storage(init->symbol)==init->symbol;
  }
  void JoinGuards(const std::pmr::vector<std::uint32_t>& uses,
                  std::pmr::vector<std::uint32_t>& removed,
                  std::pmr::vector<StmtId>& tests) {
    for (const auto id : tree.labels) {
      const auto* b = Get<BlockStmt>(id);
      if (!b || !b->label || !b->child_count || !Simple(id)) continue;
      const auto key = b->label->value;
      if (removed[key] >= uses[key] || !facts[id.value].plain_scope) continue;
      tests.clear();
      bool split = false;
      for (std::uint32_t i=0; i<b->child_count; ++i) {
        const auto c = At(*b,i);
        if (Row(c).branch == Style::kGuardSuffix && Get<BlockStmt>(c)) { split=true; break; }
        if (!tests.empty() && !LocalDeclaration(c)) {
          split=true; break;
        }
        const auto* branch = Get<IfStmt>(c);
        if (!branch || branch->alternate || !Simple(c)) continue;
        const auto* arm = Get<BlockStmt>(branch->consequent);
        if (!arm || arm->label || arm->child_count!=1 || !facts[branch->consequent.value].plain_scope) continue;
        const auto jump = At(*arm,0);
        const auto* br = Get<BreakStmt>(jump);
        if (br && br->target==id && Simple(jump) && !Row(jump).omit_break &&
            i+1<b->child_count) tests.push_back(c);
      }
      if (split || tests.empty() || tests.size()+removed[key]!=uses[key] ||
          tests.size()+facts[id.value].depth>6) continue;
      // Consecutive guards share one short-circuit predicate. Only
      // omitted expression origins may occur between the actual tests.
      std::optional<StmtId> previous;
      std::size_t index=0;
      for (std::uint32_t i=0; i<b->child_count && index<tests.size(); ++i) {
        const auto test=At(*b,i);
        if (Hidden(test)) continue;
        if (test!=tests[index]) { previous.reset(); continue; }
        Row(test).branch=Style::kGuardSuffix;
        if (previous) {
          Row(*previous).join_next=true;
          Row(test).join_previous=true;
        }
        previous=test;
        ++index;
      }
      removed[key]=uses[key];
    }
  }

  void SetChoicePredicate(StmtId head, Style style) {
    auto& predicate = Row(head);
    const bool inverted = predicate.branch == Style::kInvert || predicate.exit_in_alternate;
    predicate.branch = inverted != (style == Style::kChoiceElse)
        ? Style::kChoiceInverse : Style::kChoiceTest;
    predicate.exit_in_alternate = false;
  }
  // For a two-way join the inner block either transfers to its end or
  // completes at the sole jump past the outer suffix. Record that outcome
  // once, outside the original scope, without duplicating the suffix.
  void SharedJoins(const std::pmr::vector<std::uint32_t>& uses,
                   std::pmr::vector<std::uint32_t>& removed,
                   std::pmr::vector<StmtId>& tests) {
    if (!tree.native_capture_slots.empty()) return;
    for (auto parent : tree.labels) {
      const auto* b=Get<BlockStmt>(parent);
      if (!b || !b->label || b->child_count<2 || !Simple(parent) ||
          !facts[parent.value].plain_scope || facts[parent.value].writes_outer_match ||
          uses[b->label->value]!=1 || removed[b->label->value]) continue;
      const auto id=At(*b,0);
      const auto* inner=Get<BlockStmt>(id);
      if (!inner || !inner->label || !inner->child_count || !Simple(id) ||
          Loop(At(*inner,0))) continue;
      const auto last=At(*inner,inner->child_count-1);
      const auto* br=Get<BreakStmt>(last);
      if (!br || br->target!=parent || !Simple(last) || Row(last).omit_break) continue;
      bool safe=true;
      for (std::uint32_t i=1;i<b->child_count;++i) {
        const auto c=At(*b,i);
        if (!LocalDeclaration(c) || Row(c).branch==Style::kGuardSuffix) safe=false;
      }
      if (!safe) continue;
      // A single decision already separates the two arms. Consume it
      // before introducing a match variable that would hide the choice
      // from the later nested alternative pass.
      if (const auto choice = NestedChoice(id,parent,uses)) {
        Row(id).branch = choice->branch;
        SetChoicePredicate(At(*inner,0),choice->branch);
        Row(last).omit_break = true;
        removed[inner->label->value] = uses[inner->label->value];
        ++removed[b->label->value];
        continue;
      }
      // Prefer a natural guard over splitting an initializer into a retry.
      if (!removed[inner->label->value] && uses[inner->label->value] > 1) {
        Match(parent,*b,id,*inner,uses,removed,tests,true);
        if (removed[b->label->value]) continue;
      }
      Row(parent).branch=Style::kMatchScope;
      Row(id).branch=Style::kMatchLoop;
      Row(last).branch=Style::kSkipJoin;
      out.match_binding=true;
      ++removed[b->label->value];
    }
  }
  // Exact normal successor of each printed region. Separate barriers at
  // handlers, loops and projected statements prevent crossing their exits.
  // A detached suffix runs at its original transfer, never after child 0.
  // Thread an exit through a terminal successor only when all intervening
  // lexical scopes are transparent. A loop, handler, projected case or
  // detached suffix can change the meaning of an abrupt completion.
  Style DirectCompletion(StmtId jump, StmtId target, StmtId after) const {
    if (!Simple(after) || !Simple(target) || !tree.native_capture_slots.empty()) return Style::kKeep;
    const auto* stop = Get<BreakStmt>(after);
    const auto* advance = Get<ContinueStmt>(after);
    const auto* ret = Get<ReturnStmt>(after);
    if (!stop && !advance && !ret) return Style::kKeep;
    const auto parent = facts[after.value].parent;
    if (!Get<BlockStmt>(parent) || !Simple(parent)) return Style::kKeep;
    if (stop && (stop->label || Row(after).omit_break || !Loop(stop->target))) return Style::kKeep;
    if (advance && (advance->label || Row(after).omit_continue || Row(after).plain_break ||
                    !Loop(advance->target))) return Style::kKeep;
    if (ret && (!ret->value || ret->implicit_receiver || !bindings.derived_super_prefixes.empty() ||
        !bindings.frame_resets_return.empty() || !bindings.frame_transfers_return.empty())) return Style::kKeep;
    auto p = facts[jump.value].parent;
    while (p != parent) {
      if (p == tree.body || !Simple(p) || (!Get<BlockStmt>(p) && !Get<IfStmt>(p)) ||
          (ret && Get<BlockStmt>(p) && !facts[p.value].plain_scope)) return Style::kKeep;
      p = facts[p.value].parent;
    }
    if (stop) return Style::kLoopExit;
    if (advance) return Style::kContinue;
    // Read exactly the same storage. Do not duplicate a getter, cell,
    // parameter transport or a substituted initializer expression.
    const auto expr = *ret->value;
    const auto* read = std::get_if<SymbolExpr>(&tree.expressions[expr.value].expression);
    if (!read || read->loading != analysis::ModuleLoading::kOrdinary ||
        bindings.replacements[expr.value] || bindings.literals.empty() ||
        bindings.evaluations[expr.value] != ExpressionEvaluation::kInert ||
        bindings.ReadLiteral(expr,read->symbol) ||
        bindings.ReadBinding(expr,read->symbol) != read->symbol ||
        bindings.Storage(read->symbol) != read->symbol ||
        (!nullish.projections.empty() && nullish.projections[expr.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[expr.value]))
      return Style::kKeep;
    const auto& symbol = tree.symbols[read->symbol.value];
    if (symbol.kind != BindingKind::kCompilerTemporary || symbol.scope != tree.body_scope)
      return Style::kKeep;
    return Style::kReturnLocal;
  }
  void NormalExits(const std::pmr::vector<std::uint32_t>& uses,
                   std::pmr::vector<std::uint32_t>& removed,
                   AlternativeList& tests, std::pmr::vector<StmtId>& tail_loop) {
    std::pmr::vector<StmtId> next(tree.statements.size(),tree.body,order.get_allocator());
    for (auto id:order) {
      const auto style=Row(id).branch;
      if (const auto* block=Get<BlockStmt>(id)) {
        // The relocation pass no longer needs its source index. Reuse
        // each label's slot for its last reachable loop, if any.
        if (block->label) tail_loop[block->label->value] = tree.body;
        auto after=style==Style::kDetached ? id : next[id.value];
        if (!Clear(id) || style==Style::kMatchScope || style==Style::kExitTail ||
            style==Style::kMatchBody || style==Style::kMatchLoop) after=id;
        for (auto i=block->child_count;i>0;--i) {
          const auto child=At(*block,i-1);
          if (style==Style::kDetached && i==1) after=next[id.value];
          next[child.value]=after;
          if (Hidden(child)) continue;
          // A direct jump to a block with the very same successor will
          // disappear below. Do not let it mask the preceding tail edge.
          const auto* jump = Get<BreakStmt>(child);
          if (jump && jump->label && Simple(child) && !Row(child).plain_break &&
              Get<BlockStmt>(jump->target) && next[jump->target.value] == after) continue;
          if (block->label && after == next[id.value] && Loop(child) && Simple(id))
            tail_loop[block->label->value] = child;
          after=child;
        }
      } else if (const auto* b=Get<IfStmt>(id)) {
        const bool regular=Clear(id) && (style==Style::kKeep || style==Style::kFlipChain ||
            style==Style::kDropElse || style==Style::kInvert);
        next[b->consequent.value]=regular || style==Style::kEndElse ? next[id.value] : id;
        if (b->alternate)
          next[b->alternate->value]=regular || style==Style::kEndThen ? next[id.value] : id;
      } else if (const auto* br=Get<BreakStmt>(id); br && br->label) {
        if (style==Style::kRelocateJoin) {
          const auto target=out.continuation[id.value];
          if (next[id.value]==next[target.value]) {
            Row(id).branch=Style::kRelocate;
            ++removed[Get<BlockStmt>(target)->label->value];
          }
          continue;
        }
        if (!Simple(id) || Row(id).omit_break || !Get<BlockStmt>(br->target)) continue;
        const auto after=next[br->target.value];
        const auto tail = tail_loop[br->label->value];
        const auto loop = tail == tree.body ? next[id.value] : tail;
        if (Loop(loop) && next[loop.value] == after && Simple(br->target) &&
            LocalLoop(id,loop)) {
          // A final iteration transfer can cross several transparent
          // labels. LocalLoop excludes intervening loops and switches.
          Row(id).branch = Style::kLoopExit;
          ++removed[br->label->value];
          continue;
        }
        const auto p=facts[id.value].parent;
        const auto owner=facts[p.value].parent;
        if (Get<IfStmt>(owner) && !Simple(owner)) {
          // The guard's abrupt arm skips a lifted single decision. When the
          // target is already the common continuation, retain the decision
          // in its original conditional arm and remove the empty arm.
          const auto rewrite=Row(owner).branch;
          const auto& branch=*Get<IfStmt>(owner);
          const auto* arm=Get<BlockStmt>(p);
          if (!arm || arm->child_count!=1 || after!=next[owner.value] ||
              !branch.alternate || !facts[p.value].plain_scope ||
              !((rewrite==Style::kEndThen && p==branch.consequent) ||
                (rewrite==Style::kEndElse && p==*branch.alternate))) continue;
          const auto other=p==branch.consequent ? *branch.alternate : branch.consequent;
          const auto* body=Get<BlockStmt>(other);
          if (!body || body->child_count!=1) continue;
          const auto move=At(*body,0);
          if (Row(move).branch!=Style::kRelocate && Row(move).branch!=Style::kRelocateJoin) continue;
          const auto& list=*Get<BlockStmt>(out.continuation[move.value]);
          const auto tail=At(list,list.child_count-1);
          const auto* condition=Get<IfStmt>(tail);
          if (!condition || condition->alternate || !Simple(tail) || facts[tail.value].depth!=1) continue;
          const auto* action=Get<BlockStmt>(condition->consequent);
          if (!action || action->child_count!=1 || !Simple(At(*action,0))) continue;
          Row(owner).branch=p==branch.consequent ? Style::kInvert : Style::kDropElse;
          Row(id).omit_break=true;
          ++removed[br->label->value];
          continue;
        }
        if (next[id.value]==after) {
          Row(id).omit_break=true;
        } else {
          auto result = ReturnStyle(after);
          if (result == Style::kKeep) result = DirectCompletion(id,br->target,after);
          if (result == Style::kKeep) continue;
          auto ancestor=p;
          while (ancestor!=br->target && ancestor!=tree.body &&
                 (Get<BlockStmt>(ancestor) || Get<IfStmt>(ancestor)) && Clear(ancestor))
            ancestor=facts[ancestor.value].parent;
          if (ancestor!=br->target) continue;
          Row(id).branch=result;
          if (result == Style::kReturnLocal) Link(id,after);
        }
        ++removed[br->label->value];
      } else if (Get<TryStmt>(id) || Loop(id) || Get<SwitchStmt>(id) || Get<SwitchCaseStmt>(id)) {
        const auto* protect=Get<TryStmt>(id);
        // A normal completion is not caught. Without finally, a tail
        // jump in either arm has exactly the try statement's successor.
        const auto after=protect && !protect->finalizer && Clear(id) ? next[id.value] : id;
        StatementChildren(tree,id,[&](StmtId child) { next[child.value]=after; });
      }
    }
    // Prefer an ordinary else over introducing a synthetic match flag.
    Alternatives(uses, removed, tests, false);
    if (!tree.native_capture_slots.empty()) return;
    // If a single path reaching a join skips its suffix, preserve just
    // the outcome of that path. Never turn an intervening effect into a
    // fallthrough, or place a flag write under another match binding.
    for (auto jump:transfers) {
      const auto* br=Get<BreakStmt>(jump);
      if (!br || !br->label || !Simple(jump) || Row(jump).omit_break ||
          uses[br->label->value]!=1 || removed[br->label->value]) continue;
      const auto target=br->target;
      const auto* block=Get<BlockStmt>(target);
      if (!block || !Simple(target) || !facts[target.value].plain_scope ||
          facts[target.value].writes_outer_match || facts[target.value].depth>5) continue;
      auto region=jump;
      while (facts[region.value].parent!=target && region!=tree.body) {
        const auto p=facts[region.value].parent;
        if (!Simple(p) || !(Get<BlockStmt>(p) || Get<IfStmt>(p) ||
            (Get<TryStmt>(p) && !Get<TryStmt>(p)->finalizer))) break;
        region=p;
      }
      if (region==jump || region==tree.body || (Get<BlockStmt>(region) && Get<BlockStmt>(region)->label) ||
          facts[region.value].parent!=target ||
          next[region.value]!=next[jump.value] || next[region.value]==next[target.value]) continue;
      bool safe=true;
      for (std::uint32_t j=0;j<block->child_count;++j) {
        const auto c=At(*block,j);
        if (!LocalDeclaration(c) || Row(c).branch==Style::kGuardSuffix ||
            Row(c).branch==Style::kExitTail || Row(c).branch==Style::kGuardTail) safe=false;
      }
      if (!safe) continue;
      for (auto p=facts[jump.value].parent;p!=target;p=facts[p.value].parent)
        facts[p.value].writes_outer_match=true;
      out.match_binding=true;
      Row(target).branch=Style::kMatchScope;
      Row(region).branch=Style::kMatchLoop;
      Row(jump).branch=Style::kSkipJoin;
      ++removed[br->label->value];
    }
  }
  // A tail decision ladder often assigns one result and reads it at
  // the common return. Make the shallow arms return immediately. Keep
  // the original assignment (including its name inference and captures)
  // and leave the original return as the final path's source witness.
  void TailResults() {
    const auto* body = Get<BlockStmt>(tree.body);
    if (!body || body->child_count < 2 || facts[tree.body.value].depth < 5 ||
        !tree.native_capture_slots.empty() || !bindings.derived_super_prefixes.empty() ||
        !bindings.frame_resets_return.empty() || !bindings.frame_transfers_return.empty()) return;
    const auto end = At(*body,body->child_count-1);
    const auto* ret = Get<ReturnStmt>(end);
    if (!ret || !ret->value || ret->implicit_receiver || !Simple(end)) return;
    const auto expr = *ret->value;
    const auto* read = std::get_if<SymbolExpr>(&tree.expressions[expr.value].expression);
    if (!read || read->loading != analysis::ModuleLoading::kOrdinary ||
        bindings.replacements[expr.value] || bindings.literals.empty() ||
        bindings.ReadLiteral(expr,read->symbol) ||
        bindings.ReadBinding(expr,read->symbol) != read->symbol ||
        bindings.Storage(read->symbol) != read->symbol ||
        (!nullish.projections.empty() && nullish.projections[expr.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[expr.value])) return;
    const auto& symbol = tree.symbols[read->symbol.value];
    if (symbol.scope != body->scope || symbol.kind != BindingKind::kCompilerTemporary) return;
    auto id = At(*body,body->child_count-2);
    if (facts[id.value].depth < 5) return;
    while (Simple(id)) {
      const auto* branch = Get<IfStmt>(id);
      if (!branch || !branch->alternate) return;
      const bool invert = facts[branch->consequent.value].depth > facts[branch->alternate->value].depth;
      const auto leaf = invert ? *branch->alternate : branch->consequent;
      const auto rest = invert ? branch->consequent : *branch->alternate;
      const auto* arm = Get<BlockStmt>(leaf);
      const auto* list = Get<BlockStmt>(rest);
      if (!arm || !list || arm->label || list->label || !Simple(leaf) || !Simple(rest) ||
          !facts[leaf.value].plain_scope || !facts[rest.value].plain_scope ||
          arm->child_count != 1 || !list->child_count || facts[rest.value].depth < 2 ||
          SingleIf(rest)) return;
      const auto store = At(*arm,0);
      const auto* effect = Get<ExpressionStmt>(store);
      if (!effect || !Simple(store) || bindings.replacements[effect->expression.value]) return;
      const auto* assign = std::get_if<AssignmentExpr>(&tree.expressions[effect->expression.value].expression);
      const auto* target = assign ? std::get_if<SymbolTarget>(&assign->target) : nullptr;
      if (!target || target->symbol != read->symbol) return;
      Row(store).branch = Style::kReturnStored;
      Row(id).branch = invert ? Style::kEndElse : Style::kEndThen;
      Row(rest).branch = Style::kFlat;
      id = At(*list,list->child_count-1);
    }
  }
  // Follow only the last arm of the actual body. A miss must reach
  // precisely the implicit return or the next iteration, without crossing
  // a protected region, a projected update, or a detached continuation.
  void TailDecisions(StmtId id, Style transfer, std::uint32_t first = 0,
                     std::optional<std::uint32_t> update = {}) {
    if (update) {
      if (loops.tail_starts[id.value] != update || Row(id).branch != Style::kKeep ||
          bindings.omitted[id.value] || loops.initializer_owners[id.value] ||
          (!nullish.statement_projections.empty() && nullish.statement_projections[id.value]) ||
          nullish.Omission(id)) return;
    } else if (!Simple(id)) return;
    bool root = id == tree.body;
    while (const auto* list = Get<BlockStmt>(id)) {
      if (list->label || !list->child_count || facts[id.value].depth < 3) return;
      auto end = update.value_or(list->child_count);
      if (root) {
        const auto completion = ImplicitTailCompletion(tree);
        if (!completion || !Simple(completion->statement)) return;
        --end;
        root = false;
      }
      while (end > first && Hidden(At(*list,end-1))) --end;
      if (end <= first) return;
      first = 0;
      update.reset();
      const auto test = At(*list,end-1);
      const auto* branch = Get<IfStmt>(test);
      if (!branch || !Clear(test)) return;
      auto& row = Row(test);
      const bool inverted = row.branch == Style::kInvert;
      if (row.join_next || row.join_previous ||
          (branch->alternate ? !inverted && row.branch != Style::kDropElse
                             : row.branch != Style::kKeep)) return;
      const auto arm = inverted ? *branch->alternate : branch->consequent;
      const auto* body = Get<BlockStmt>(arm);
      if (!body || body->label || !Simple(arm) || facts[arm.value].depth < 2) return;
      row.branch = transfer;
      row.exit_in_alternate = inverted;
      if (facts[arm.value].plain_scope &&
          std::ranges::none_of(std::span(tree.children).subspan(body->first_child,body->child_count),
              [&](StmtId c) {
                if (Get<DeclarationStmt>(c)) return true;
                const auto& init = bindings.statements[c.value];
                // Previously declared private storage can widen back into
                // its original function, never beyond that owner.
                return init && (tree.symbols[init->symbol.value].scope != tree.body_scope ||
                    !LocalDeclaration(c) || !bindings.scope_uses[init->symbol.value].closed_storage);
              }))
        Row(arm).branch = Style::kFlat;
      id = arm;
    }
  }
  void CompletionGuards() {
    if (facts[tree.body.value].depth < 5 || !tree.native_capture_slots.empty()) return;
    if (!IsGeneratorCallable(tree.callable) && tree.callable != CallableKind::kBaseConstructor &&
        tree.callable != CallableKind::kDerivedConstructor)
      TailDecisions(tree.body,Style::kFallthroughReturn);
    for (auto id : order) {
      if (facts[id.value].depth < 3 || !Loop(id) || !Simple(id)) continue;
      if (const auto* loop = Get<LoopStmt>(id)) {
        // The verified for-update still executes on continue. Inspect
        // only the exact printed body between header and update.
        const auto* syntax = loops.conditions.empty() || !loops.conditions[id.value]
            ? nullptr : &*loops.conditions[id.value];
        const auto body = syntax && syntax->body ? *syntax->body : loop->body;
        const auto first = syntax && !syntax->body ? syntax->header_count : 0U;
        std::optional<std::uint32_t> update;
        if (!loops.transitions.empty() && loops.transitions[id.value]) {
          const auto& transition = *loops.transitions[id.value];
          if (!syntax || transition.block != body) continue;
          update = transition.first;
        }
        TailDecisions(body,Style::kNextIteration,first,update);
      } else if (const auto* loop = Get<ForInStmt>(id)) TailDecisions(loop->body,Style::kNextIteration);
      else if (const auto* loop = Get<ForOfStmt>(id); loop->lowering == ForOfLowering::kLanguage)
        TailDecisions(loop->body,Style::kNextIteration);
    }
  }
  void Guards() {
    for (const auto id : order) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->child_count || (!Simple(id) && Row(id).branch != Style::kFlat &&
          Row(id).branch != Style::kDetached && Row(id).branch != Style::kExitTail)) continue;
      const auto last = At(*block,block->child_count-1);
      if (!block->label && block->child_count > 1 && (Get<ReturnStmt>(last) || Get<ThrowStmt>(last)) &&
          Simple(last) && (!Get<ReturnStmt>(last) || !Get<ReturnStmt>(last)->implicit_receiver)) {
        const auto prev = At(*block,block->child_count-2);
        const auto* b = Get<IfStmt>(prev);
        if (b && !b->alternate && Simple(prev) && Simple(b->consequent) &&
            facts[b->consequent.value].terminal && Get<BlockStmt>(b->consequent)) {
          Row(prev).branch = Style::kGuardReturn;
          Row(last).branch = Style::kMoved;
          Link(prev,last);
          if (facts[b->consequent.value].plain_scope)
            Row(b->consequent).branch = Style::kFlat;
        }
      }
      TailGuard(id,*block);
      for (std::uint32_t i=0;i<block->child_count;++i) {
        const auto c = At(*block,i);
        const auto* b = Get<IfStmt>(c);
        if (!b || !b->alternate || !Simple(c)) continue;
        const auto yes = b->consequent, no = *b->alternate;
        const auto* y = Get<BlockStmt>(yes);
        const auto* n = Get<BlockStmt>(no);
        if (!y || !n || !Simple(yes) || !Simple(no) || y->label || n->label) continue;
        // A relocated transfer still cannot fall through. Keep the
        // other arm as a guard so a sequence of transfers stays linear.
        const bool closed = facts[yes.value].closed && facts[no.value].closed;
        const auto moved_yes = closed ? MovedDecision(*y) : 0U;
        const auto moved_no = closed ? MovedDecision(*n) : 0U;
        if (moved_yes && moved_yes >= moved_no) {
          Row(c).branch = Style::kEndElse;
          if (facts[yes.value].plain_scope) Row(yes).branch = Style::kFlat;
        } else if (moved_no) {
          Row(c).branch = Style::kEndThen;
          if (facts[no.value].plain_scope) Row(no).branch = Style::kFlat;
        } else if (facts[no.value].closed && facts[yes.value].depth > facts[no.value].depth &&
                   facts[yes.value].depth >= 2 && !SingleIf(yes)) {
          Row(c).branch = Style::kEndElse;
          if (facts[yes.value].plain_scope) Row(yes).branch = Style::kFlat;
        } else if (facts[yes.value].closed && facts[no.value].depth > facts[yes.value].depth &&
                   facts[no.value].depth >= 2 && !SingleIf(no)) {
          Row(c).branch = Style::kEndThen;
          if (facts[no.value].plain_scope) Row(no).branch = Style::kFlat;
        } else if (SingleIf(yes) && (!SingleIf(no) || LongerThen(yes,no)))
          Row(c).branch = Style::kFlipChain;
        else if (block->child_count > 1 && facts[yes.value].terminal && !facts[no.value].terminal && !SingleIf(no) && n->child_count)
          Row(c).branch = Style::kEndThen;
        else if (block->child_count > 1 && facts[no.value].terminal && !facts[yes.value].terminal && y->child_count)
          Row(c).branch = Style::kEndElse;
      }
    }
  }
};

struct StructuredBranches {
  const FunctionTree& tree;
  const BindingInitializers& bindings;
  const NullishSyntax& nullish;
  const LoopSyntax& loops;
  const std::pmr::vector<std::uint8_t>& bound;
  std::vector<ReadableStatement>& plan;
  Continuations& control;

  bool Clear(StmtId id) const { return !Projected(id, bindings, nullish, loops); }
  const BlockStmt* Wrapper(StmtId id) const {
    const auto* b = std::get_if<BlockStmt>(&tree.statements[id.value].statement);
    if (!b || b->label || b->child_count != 1 || bound[b->scope.value] ||
        tree.scopes[b->scope.value].kind != ScopeKind::kBlock || !Clear(id) ||
        (!tree.native_capture_slots.empty() && !tree.native_capture_slots[id.value].empty())) return nullptr;
    return b;
  }
  const IfStmt* Branch(StmtId id) const {
    const auto* branch = std::get_if<IfStmt>(&tree.statements[id.value].statement);
    return branch && Clear(id) ? branch : nullptr;
  }
  bool Native(ExprId id) const {
    return !bindings.replacements[id.value] &&
        (nullish.projections.empty() || !nullish.projections[id.value]) &&
        (nullish.expression_prefixes.empty() || !nullish.expression_prefixes[id.value]);
  }
  // An OR of strict comparisons maps to consecutive case labels. Only
  // the first leaf can initialize the selector. All other leaves must
  // observe that same storage with no intervening effects.
  mutable std::pmr::vector<ExprId> alternatives;
  std::optional<SymbolId> Selector(const IfStmt& branch, bool head = false, bool negative = false) const {
    auto id = branch.condition;
    if (negative || !std::holds_alternative<LogicalExpr>(tree.expressions[id.value].expression))
      return Comparison(id,head,negative);
    alternatives.clear();
    std::optional<SymbolId> key;
    for (;;) {
      while (const auto* either = std::get_if<LogicalExpr>(&tree.expressions[id.value].expression)) {
        if (either->operation != TreeLogical::kOr || !Native(id)) return {};
        alternatives.push_back(either->right);
        id = either->left;
      }
      const auto current = Comparison(id,head && !key,false);
      if (!current || (key && current != key)) return {};
      key = current;
      if (alternatives.empty()) return key;
      id = alternatives.back();
      alternatives.pop_back();
    }
  }
  // Inspect a single verified forwarding edge, retaining the original
  // operand in the printer so its evaluation and source span stay in place.
  // The selector itself must never be forwarded by this rule.
  template<class T>
  std::optional<ExprId> CaseOperand(ExprId id) const {
    if ((!bindings.transports.empty() && bindings.transports[id.value]) ||
        (!nullish.projections.empty() && nullish.projections[id.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[id.value])) return {};
    const auto replacement = bindings.replacements[id.value];
    if (!replacement) return id;
    if (!std::holds_alternative<SymbolExpr>(tree.expressions[id.value].expression) ||
        !Native(*replacement) ||
        (!bindings.transports.empty() && bindings.transports[replacement->value]) ||
        !std::holds_alternative<T>(tree.expressions[replacement->value].expression)) return {};
    return replacement;
  }
  std::optional<SymbolId> Comparison(ExprId id, bool head, bool negative,
                                     bool selector_on_right = false) const {
    auto op = negative ? analysis::BinaryOperator::kStrictNotEqual : analysis::BinaryOperator::kStrictEqual;
    if (const auto* negation = std::get_if<UnaryExpr>(&tree.expressions[id.value].expression)) {
      if (negative || !Native(id) || negation->operation != TreeUnary::kNot) return {};
      id = negation->operand;
      op = analysis::BinaryOperator::kStrictNotEqual;
    }
    const auto* cmp = std::get_if<BinaryExpr>(&tree.expressions[id.value].expression);
    if (!cmp || cmp->operation != op || !Native(id)) return {};
    // Only a plain inert read of closed storage can move ahead of
    // a getter. Never move an assignment or an observable selector.
    BinaryExpr oriented;
    if (selector_on_right) {
      oriented = {cmp->operation,cmp->right,cmp->left};
      cmp = &oriented;
    }
    if (!Native(cmp->left)) return {};
    const auto operand = CaseOperand<MemberExpr>(cmp->right);
    if (!operand) return {};
    const auto& left = tree.expressions[cmp->left.value].expression;
    SymbolId binding;
    if (const auto* read = std::get_if<SymbolExpr>(&left)) {
      if (read->loading != analysis::ModuleLoading::kOrdinary ||
          bindings.evaluations[cmp->left.value] != ExpressionEvaluation::kInert ||
          bindings.literals.empty() || bindings.ReadLiteral(cmp->left, read->symbol)) return {};
      binding = bindings.ReadBinding(cmp->left, read->symbol);
    } else {
      // An initial store is retained exactly once in the discriminant.
      // Every later comparison must be a plain read of this storage.
      const auto* store = std::get_if<AssignmentExpr>(&left);
      const auto* target = store ? std::get_if<SymbolTarget>(&store->target) : nullptr;
      if (!head || !target) return {};
      binding = bindings.Storage(target->symbol);
    }
    const auto kind = tree.symbols[binding.value].kind;
    if (kind != BindingKind::kLocal && kind != BindingKind::kParameter &&
        kind != BindingKind::kCompilerTemporary) return {};
    const auto& right = tree.expressions[operand->value].expression;
    if (std::holds_alternative<TreeLiteral>(right)) return binding;
    const auto* constant = std::get_if<SymbolExpr>(&right);
    if (constant && constant->loading == analysis::ModuleLoading::kOrdinary &&
        !bindings.literals.empty() && bindings.ReadLiteral(cmp->right,constant->symbol) &&
        bindings.evaluations[cmp->right.value] == ExpressionEvaluation::kInert) return binding;

    // A named case may run a getter. Preserve each lookup at its original
    // position, and require the selector to be inaccessible to the getter.
    // A private temporary may have its initial write in the discriminant.
    // Restrict keys to names and proven constants. Each factory lookup
    // remains a separate case expression, evaluated only on a miss.
    if (bindings.scope_uses.empty() || bindings.Storage(binding) != binding) return {};
    if (const auto* read = std::get_if<SymbolExpr>(&left); read && read->symbol != binding) return {};
    const auto& use = bindings.scope_uses[binding.value];
    if (!use.closed_storage || use.unlocated || use.retired ||
        (use.writes != BindingScopeUse::Writes::kNone &&
         !(use.private_temporary && use.writes == BindingScopeUse::Writes::kOne))) return {};
    auto base = *operand;
    while (const auto* member = std::get_if<MemberExpr>(&tree.expressions[base.value].expression)) {
      const auto receiver = CaseOperand<CallExpr>(member->base);
      if (!receiver) return {};
      if (const auto* computed = std::get_if<ComputedKey>(&member->key)) {
        const auto key = computed->expression;
        if (!Native(key) || (!bindings.transports.empty() && bindings.transports[key.value])) return {};
        const auto& value = tree.expressions[key.value].expression;
        if (!std::holds_alternative<TreeLiteral>(value)) {
          const auto* read = std::get_if<SymbolExpr>(&value);
          if (!read || read->loading != analysis::ModuleLoading::kOrdinary ||
              bindings.literals.empty() || !bindings.ReadLiteral(key,read->symbol) ||
              bindings.evaluations[key.value] != ExpressionEvaluation::kInert) return {};
        }
      }
      base = *receiver;
    }
    if (const auto* call = std::get_if<CallExpr>(&tree.expressions[base.value].expression)) {
      if (base == *operand || call->reference != CallReference::kValue || call->arguments.count ||
          call->array_arguments || !Native(call->callee)) return {};
      base = call->callee;
    }
    const auto& root = tree.expressions[base.value].expression;
    if (const auto* name = std::get_if<GlobalNameExpr>(&root)) {
      if (name->value || name->operation != analysis::GlobalOp::kReadName) return {};
    } else if (!std::holds_alternative<SymbolExpr>(root) && !std::holds_alternative<ThisExpr>(root)) {
      return {};
    }
    return binding;
  }
  // Restrict the grammar so no existing unlabelled transfer can bind to
  // the introduced switch. Keep every case's lexical block.
  enum class Arm { kUnsafe, kFallsThrough, kTerminal };
  Arm Classify(StmtId id) const {
    const auto* b = std::get_if<BlockStmt>(&tree.statements[id.value].statement);
    if (!b || b->label || !Clear(id)) return Arm::kUnsafe;
    if (!control.facts.empty()) {
      const auto& f = control.facts[id.value];
      if (f.captures_break) return Arm::kUnsafe;
      return f.closed ? Arm::kTerminal : Arm::kFallsThrough;
    }
    for (std::uint32_t j = 0; j < b->child_count; ++j) {
      const auto child = tree.children[b->first_child + j];
      const auto& node = tree.statements[child.value].statement;
      if (std::holds_alternative<ExpressionStmt>(node) && bindings.omitted[child.value]) continue;
      if (!Clear(child)) return Arm::kUnsafe;
      if (j + 1 == b->child_count && (std::holds_alternative<ReturnStmt>(node) ||
          std::holds_alternative<ThrowStmt>(node))) return Arm::kTerminal;
      if (!std::holds_alternative<ExpressionStmt>(node)) return Arm::kUnsafe;
    }
    return Arm::kFallsThrough;
  }
  // Only explicit labelled transfers may cross a new switch. A previously
  // shortened break would silently acquire a different destination.
  const BreakStmt* Transfer(StmtId id) const {
    const auto* jump = control.Get<BreakStmt>(id);
    const auto& row = plan[id.value];
    return jump && jump->label && control.Simple(id) && !row.omit_break &&
           !row.plain_break ? jump : nullptr;
  }
  // Follow the already proven single-entry continuation, not the numeric
  // order of statements. An intervening effect or scope ends the dispatch.
  std::optional<StmtId> MissEdge(StmtId arm) const {
    const auto* wrapper = Wrapper(arm);
    if (!wrapper || plan[arm.value].branch != ReadableBranch::kFlat) return {};
    const auto link = control.At(*wrapper,0);
    if (plan[link.value].branch != ReadableBranch::kRelocate) return {};
    const auto target = control.out.continuation[link.value];
    const auto* block = control.Get<BlockStmt>(target);
    if (!block || block->child_count < 2 || !control.facts[target.value].plain_scope ||
        plan[target.value].branch != ReadableBranch::kDetached) return {};
    for (unsigned i = 1; i+1 < block->child_count; ++i)
      if (!control.Hidden(control.At(*block,i))) return {};
    return control.At(*block,block->child_count-1);
  }
  std::optional<StmtId> JumpOnly(StmtId body) const {
    const auto* b = control.Get<BlockStmt>(body);
    if (!b || b->label || !b->child_count || !control.facts[body.value].plain_scope ||
        !control.Simple(body)) return {};
    for (unsigned i = 0; i + 1 < b->child_count; ++i)
      if (!control.Hidden(control.At(*b,i))) return {};
    const auto last = control.At(*b,b->child_count-1);
    return Transfer(last) ? std::optional{last} : std::nullopt;
  }
  void TransferCases(StmtId head, std::pmr::vector<StmtId>& run) const {
    using Style = ReadableBranch;
    auto id = head;
    std::optional<SymbolId> key;
    run.clear();
    while (plan[id.value].branch == Style::kEndThen) {
      const auto* test = Branch(id);
      if (!test || !test->alternate || !JumpOnly(test->consequent)) break;
      const auto current = Selector(*test,run.empty());
      if (!current || (key && current != key)) break;
      key = current;
      run.push_back(id);
      const auto next = MissEdge(*test->alternate);
      if (!next) break;
      id = *next;
    }
    if (run.size() < 3) return;
    std::optional<StmtId> previous;
    for (std::size_t i = 0; i < run.size(); ++i) {
      const auto item = run[i];
      const auto body = Branch(item)->consequent;
      const auto jump = *JumpOnly(body);
      auto& row = plan[item.value];
      row.branch = Style::kTransferCase;
      row.join_previous = item != head;
      row.next_case = item != run.back();
      if (previous && Transfer(*previous)->target == Transfer(jump)->target)
        plan[run[i-1].value].grouped_case = true;
      plan[body.value].branch = Style::kInlineTransfer;
      previous = jump;
    }
  }

  // Equality of the printed text would not prove equality of a store.
  // Only combine the same local slot and the same primitive Boolean.
  std::optional<std::pair<SymbolId,bool>> BooleanStore(StmtId id) const {
    const auto* effect = control.Get<ExpressionStmt>(id);
    if (!effect || !control.Simple(id) || !Native(effect->expression)) return {};
    const auto* write = std::get_if<AssignmentExpr>(&tree.expressions[effect->expression.value].expression);
    if (!write || !Native(write->value)) return {};
    const auto* target = std::get_if<SymbolTarget>(&write->target);
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[write->value.value].expression);
    const auto* value = literal ? std::get_if<BooleanLiteral>(literal) : nullptr;
    if (!target || !value || bindings.Storage(target->symbol) != target->symbol) return {};
    const auto kind = tree.symbols[target->symbol.value].kind;
    if (kind != BindingKind::kLocal && kind != BindingKind::kCompilerTemporary) return {};
    return std::pair{target->symbol,value->value};
  }
  // A local skip on inequality followed by a transfer is one case, even
  // when the input tree represents each comparison in a separate block.
  // Keep the original case scope and require an explicit terminal edge.
  void GuardCases(StmtId owner, const BlockStmt& list, std::pmr::vector<StmtId>& run,
                  const std::pmr::vector<std::uint32_t>& uses,
                  std::pmr::vector<std::uint32_t>& removed) const {
    using Style = ReadableBranch;
    if (!list.label || list.child_count < 3 || !Clear(owner) ||
        (plan[owner.value].branch != Style::kKeep &&
         plan[owner.value].branch != Style::kDetached)) return;
    // Child zero of a detached region is printed elsewhere. It can never
    // share a lexical switch with the rest of this list.
    const bool detached = plan[owner.value].branch == Style::kDetached;
    for (unsigned i = detached ? 1U : 0U; i + 2 < list.child_count; ++i) {
      std::optional<SymbolId> key;
      run.clear();
      auto j = i;
      for (; j < list.child_count; ++j) {
        const auto id = control.At(list,j);
        const auto* b = control.Get<BlockStmt>(id);
        if (!b || !b->label || b->child_count < 2 || !control.Simple(id) ||
            !control.facts[id.value].plain_scope || uses[b->label->value] != 1 ||
            removed[b->label->value] != 1) break;
        const auto guard = control.At(*b,0);
        const auto* test = Branch(guard);
        const auto& row = plan[guard.value];
        if (!test || test->alternate || row.branch != Style::kGuardSuffix ||
            row.join_next || row.join_previous) break;
        const auto current = Selector(*test,run.empty(),true);
        if (!current || (key && key != current)) break;
        const auto jump = control.At(*b,b->child_count-1);
        const auto* edge = control.Get<BreakStmt>(jump);
        if (!Transfer(jump) && !(j + 1 == list.child_count && edge &&
            edge->target == owner && control.Simple(jump) && plan[jump.value].omit_break)) break;
        bool safe = true;
        for (unsigned k = 1; k + 1 < b->child_count; ++k) {
          const auto child = control.At(*b,k);
          if (control.facts[child.value].captures_break ||
              (!control.Hidden(child) && !control.Simple(child))) { safe = false; break; }
        }
        if (!safe) break;
        key = current;
        run.push_back(id);
      }
      if (run.empty()) continue;
      i = j-1;
      // The last inequality owns the default. Its matching edge executes
      // only the remaining effects. Do not capture a loop break or move a
      // declaration under a new lexical scope.
      bool tail = false;
      if (j + 1 < list.child_count && control.facts[owner.value].plain_scope &&
          control.Simple(owner)) {
        const auto last = control.At(list,j);
        const auto* test = Branch(last);
        if (test && !test->alternate && control.Simple(last) && Selector(*test,false,true) == key) {
          const auto* arm = Wrapper(test->consequent);
          if (arm) {
            const auto edge = control.At(*arm,0);
            tail = Transfer(edge) != nullptr;
            if (plan[edge.value].branch == Style::kRelocateJoin) {
              const auto target = control.out.continuation[edge.value];
              const auto* suffix = control.Get<BlockStmt>(target);
              tail = suffix && plan[target.value].branch == Style::kDetached;
              for (unsigned k = 1; tail && k < suffix->child_count; ++k) {
                const auto child = control.At(*suffix,k);
                tail = control.Get<ExpressionStmt>(child) && control.Simple(child);
              }
            }
          }
          for (unsigned k = j+1; tail && k < list.child_count; ++k) {
            const auto child = control.At(list,k);
            tail = control.Get<ExpressionStmt>(child) && control.Simple(child);
          }
        }
      }
      // Include preceding equality guards with exactly the same selector.
      // Only a direct labelled transfer is admissible as their entire arm.
      auto first = j - static_cast<unsigned>(run.size());
      while (first > (detached ? 1U : 0U)) {
        const auto before = control.At(list,first-1);
        const auto* test = Branch(before);
        if (!test || test->alternate || !control.Simple(before) ||
            !JumpOnly(test->consequent) || Selector(*test) != key ||
            Selector(*Branch(control.At(*control.Get<BlockStmt>(run.front()),0)),false,true) != key)
          break;
        --first;
      }
      if (j - first + tail < 3) continue;
      const auto guard_start = j - static_cast<unsigned>(run.size());
      for (auto pos = first; pos < guard_start; ++pos) {
        const auto before = control.At(list,pos);
        auto& row = plan[before.value];
        row.branch = pos == first ? Style::kDispatch : Style::kCase;
        row.next_case = true;
        if (pos + 1 < guard_start) {
          const auto lhs = *JumpOnly(Branch(before)->consequent);
          const auto rhs = *JumpOnly(Branch(control.At(list,pos+1))->consequent);
          row.grouped_case = Transfer(lhs)->target == Transfer(rhs)->target;
        }
      }
      if (tail) {
        const auto last = control.At(list,j);
        plan[last.value].branch = Style::kCaseTail;
        control.Link(last,owner);
      }
      std::optional<StmtId> previous;
      std::optional<std::pair<SymbolId,bool>> store;
      for (auto item : run) {
        const auto& b = *control.Get<BlockStmt>(item);
        const auto guard = control.At(b,0);
        auto& row = plan[item.value];
        row.branch = Style::kGuardCase;
        row.next_case = tail || item != run.back();
        plan[guard.value].branch = Style::kCaseKey;
        plan[guard.value].join_previous = item != run.front() || first != guard_start;
        const auto jump = control.At(b,b.child_count-1);
        const auto* edge = control.Get<BreakStmt>(jump);
        if ((tail || j == list.child_count) && edge->target == owner && !plan[jump.value].omit_break) {
          plan[jump.value].plain_break = true;
          ++removed[list.label->value];
        }
        // A preceding case may have a non-empty prefix. Preserve those
        // effects and fall through only to a case containing the shared
        // store and transfer alone, never into another prefix.
        const auto current = b.child_count >= 3 && edge->target == owner
            ? BooleanStore(control.At(b,b.child_count-2)) : std::nullopt;
        if (previous && b.child_count == 3 && current && store == current)
          plan[previous->value].grouped_case = true;
        previous = item;
        store = current;
      }
      if (tail && store && j+2 == list.child_count && BooleanStore(control.At(list,j+1)) == store)
        plan[run.back().value].grouped_case = true;
    }
  }
  // Orient both arms together. A negated comparison with no alternate
  // can only be handled by the separate terminal default rule.
  bool ReversedCase(const IfStmt& branch) const {
    if (!branch.alternate) return false;
    const auto& test = tree.expressions[branch.condition.value].expression;
    if (const auto* cmp = std::get_if<BinaryExpr>(&test))
      return cmp->operation == analysis::BinaryOperator::kStrictNotEqual;
    const auto* negation = std::get_if<UnaryExpr>(&test);
    if (!negation || negation->operation != TreeUnary::kNot || !Native(branch.condition)) return false;
    const auto* cmp = std::get_if<BinaryExpr>(&tree.expressions[negation->operand.value].expression);
    return cmp && cmp->operation == analysis::BinaryOperator::kStrictEqual;
  }
  bool SelectorOnRight(const IfStmt& branch) const {
    auto id = branch.condition;
    if (const auto* negation = std::get_if<UnaryExpr>(&tree.expressions[id.value].expression))
      id = negation->operand;
    const auto* cmp = std::get_if<BinaryExpr>(&tree.expressions[id.value].expression);
    return cmp && std::holds_alternative<MemberExpr>(tree.expressions[cmp->left.value].expression) &&
        std::holds_alternative<SymbolExpr>(tree.expressions[cmp->right.value].expression);
  }
  std::optional<SymbolId> CaseKey(const IfStmt& branch, bool head) const {
    const bool swapped = SelectorOnRight(branch);
    if (!ReversedCase(branch))
      return swapped ? Comparison(branch.condition,head,false,true) : Selector(branch,head);
    const auto& test = tree.expressions[branch.condition.value].expression;
    if (const auto* negation = std::get_if<UnaryExpr>(&test))
      return Comparison(negation->operand,head,false,swapped);
    return Comparison(branch.condition,head,true,swapped);
  }
  IfStmt CaseArms(const IfStmt& branch) const {
    if (ReversedCase(branch)) return {branch.condition,*branch.alternate,branch.consequent};
    return branch;
  }
  void Dispatch(const BlockStmt& block, std::uint32_t first, StmtId head,
                std::pmr::vector<StmtId>& run) const {
    const auto* branch = Branch(head);
    if (!branch || plan[head.value].dispatch_rejected ||
        (!branch->alternate && block.child_count - first < 3)) return;
    const auto key = CaseKey(*branch,true);
    if (!key) return;
    run.clear();
    auto id = head;
    const auto* list = &block;
    std::size_t boundary = 0;
    bool nested = false, negative = false;
    for (;;) {
      // Entering the next alternate consumes its entire wrapper. A
      // statement after a nested if/else belongs only to that wrapper,
      // never to earlier cases. Keep the whole suffix in the default.
      if (nested && branch->alternate && first + 1 != list->child_count) break;
      const auto arms = CaseArms(*branch);
      const auto arm = Classify(arms.consequent);
      if (arm == Arm::kUnsafe || (!branch->alternate && arm != Arm::kTerminal &&
          !(nested && first + 1 == list->child_count))) break;
      run.push_back(id);
      if (arms.alternate) {
        const auto* wrapper = control.Get<BlockStmt>(*arms.alternate);
        if (!wrapper || wrapper->label || control.facts.empty() ||
            !control.facts[arms.alternate->value].plain_scope) break;
        boundary = run.size();
        list = wrapper;
        nested = true;
        first = 0;
      } else {
        ++first;
      }
      while (first < list->child_count && control.Hidden(control.At(*list,first))) ++first;
      if (first == list->child_count) break;
      id = control.At(*list,first);
      branch = Branch(id);
      if (!branch) break;
      if (CaseKey(*branch,false) != key) {
        // The final inequality is the default path. Its matching value
        // must skip that body just like all preceding empty arms.
        if (nested && first + 1 == list->child_count && !branch->alternate && Selector(*branch, false, true) == key &&
            Classify(branch->consequent) != Arm::kUnsafe) {
          negative = true;
          run.push_back(id);
        }
        break;
      }
    }
    // A nested alternate may contain several consecutive guards. Only
    // flatten it if the whole statement list belongs to this dispatch.
    if (nested && !negative && first < list->child_count && run.size() > boundary &&
        !std::get<IfStmt>(tree.statements[run.back().value].statement).alternate) {
      // Retain this alternate as the default, including its unmatched suffix.
      run.resize(boundary);
    }
    if (run.size() < 3) return;
    const auto last = CaseArms(*Branch(run.back()));
    if (last.alternate && Classify(*last.alternate) == Arm::kUnsafe) {
      // Leave the last predicate outside a sibling run. A nested else
      // cannot be cut off without also retaining its continuation.
      // Every suffix has the same unsafe default. Do not rescan it.
      while (!run.empty() && std::get<IfStmt>(tree.statements[run.back().value].statement).alternate) {
        plan[run.back().value].dispatch_rejected = true;
        run.pop_back();
      }
      if (run.size() < 3) return;
    }
    for (std::size_t i = 0; i < run.size(); ++i) {
      const auto item = run[i];
      auto& row = plan[item.value];
      row.branch = item == head ? ReadableBranch::kDispatch : ReadableBranch::kCase;
      row.next_case = item != run.back();
      const auto& source = *Branch(item);
      row.case_in_alternate = ReversedCase(source);
      row.selector_on_right = SelectorOnRight(source);
      const auto branch_node = CaseArms(source);
      if (row.next_case && branch_node.alternate)
        plan[branch_node.alternate->value].branch = ReadableBranch::kCaseList;
      row.default_test = negative && !row.next_case;
      const auto body = branch_node.consequent;
      const auto vacant = [&](StmtId block_id) {
        const auto& arm = std::get<BlockStmt>(tree.statements[block_id.value].statement);
        return !arm.child_count && !bound[arm.scope.value] &&
            (tree.native_capture_slots.empty() || tree.native_capture_slots[block_id.value].empty());
      };
      row.grouped_case = row.next_case && vacant(body) &&
          ((negative && i + 2 == run.size()) ||
           vacant(CaseArms(*Branch(run[i+1])).consequent));
      row.stop_case = !row.default_test && !row.grouped_case && Classify(body) == Arm::kFallsThrough;
      const auto& arm = *control.Get<BlockStmt>(body);
      if (row.stop_case && arm.child_count == 1 && !control.facts.empty() &&
          control.facts[body.value].plain_scope) {
        const auto item = control.At(arm,0);
        const auto* effect = control.Get<ExpressionStmt>(item);
        const auto* store = effect && control.Simple(item) && Native(effect->expression)
            ? std::get_if<AssignmentExpr>(&tree.expressions[effect->expression.value].expression) : nullptr;
        row.flat_case = store && std::holds_alternative<MemberTarget>(store->target) &&
            !std::holds_alternative<ClassExpr>(tree.expressions[store->value.value].expression);
      }
    }
  }
  bool LocalExit(StmtId id, StmtId target) const {
    const auto* jump = std::get_if<BreakStmt>(&tree.statements[id.value].statement);
    return jump && jump->target == target && jump->label && Clear(id);
  }
  bool Transparent(StmtId id, const BlockStmt& b) const {
    return b.label && !bound[b.scope.value] && Clear(id) &&
        (tree.native_capture_slots.empty() || tree.native_capture_slots[id.value].empty());
  }
  // outer: { inner: { if (p) break inner; ...; break outer; } S }
  // evaluates S exactly when a predicate succeeds. No intervening effects,
  // scope entries, alternate arms or protected transfers may be bypassed.
  void Disjunction(StmtId outer, StmtId id, const BlockStmt& b,
                   std::pmr::vector<std::uint32_t>& removed) const {
    if (b.child_count < 2 || !Transparent(id, b)) return;
    const auto end = b.first_child + b.child_count - 1;
    const auto last = tree.children[end];
    if (!LocalExit(last, outer)) return;
    // Omitted expression statements are still visited by BlockCursor for
    // origin mapping. Their retained evaluations live in the predicates.
    const auto omitted = [&](StmtId child) {
      return bindings.omitted[child.value] &&
          std::holds_alternative<ExpressionStmt>(tree.statements[child.value].statement);
    };
    for (auto j = b.first_child; j < end; ++j) {
      if (omitted(tree.children[j])) continue;
      const auto* branch = Branch(tree.children[j]);
      if (!branch || branch->alternate) return;
      const auto* arm = Wrapper(branch->consequent);
      if (!arm || !LocalExit(tree.children[arm->first_child], id)) return;
    }
    std::uint32_t terms = 0;
    for (auto j = b.first_child; j < end; ++j) {
      if (omitted(tree.children[j])) continue;
      auto& test = plan[tree.children[j].value];
      test.branch = ReadableBranch::kDisjunct;
      test.join_previous = terms != 0;
      ++terms;
    }
    if (!terms) return;
    plan[id.value].branch = ReadableBranch::kGuardSuffix;
    plan[last.value].omit_break = true;
    removed.at(b.label->value) += terms;
    ++removed.at(std::get<BreakStmt>(tree.statements[last.value].statement).label->value);
  }
  void Fold(StmtId id, const BlockStmt& block, std::pmr::vector<StmtId>& run,
            std::pmr::vector<std::uint32_t>& removed) const {
    if (!Clear(id) || plan[id.value].branch == ReadableBranch::kGuardSuffix ||
        plan[id.value].branch == ReadableBranch::kCaseList) return;
    const bool guards = Transparent(id, block);
    // Several independent guards would nest every intervening effect
    // under another if and make indentation quadratic in the block size.
    // Keep the shared exit unless a single guard owns the suffix.
    std::optional<StmtId> guard;
    bool shared = false;
    for (std::uint32_t j = 0; j < block.child_count; ++j) {
      const auto child = tree.children[block.first_child + j];
      if (guards && !j && block.child_count > 1) {
        if (const auto* inner = std::get_if<BlockStmt>(&tree.statements[child.value].statement))
          Disjunction(id, child, *inner, removed);
      }
      const auto* branch = Branch(child);
      if (!branch || plan[child.value].branch != ReadableBranch::kKeep) continue;
      if (branch->alternate || j + 1 < block.child_count) Dispatch(block, j, child, run);
      if (branch->alternate || plan[child.value].branch != ReadableBranch::kKeep) continue;
      const auto* body = Wrapper(branch->consequent);
      if (!body) {
        if (!control.facts.empty() && control.SingleIf(branch->consequent)) {
          const auto& list = *control.Get<BlockStmt>(branch->consequent);
          for (std::uint32_t k=0; k<list.child_count; ++k) {
            const auto inner = control.At(list,k);
            const auto* next = Branch(inner);
            if (next && !next->alternate) {
              plan[child.value].join_next = true;
              plan[inner.value].join_previous = true;
            }
          }
        }
        continue;
      }
      const auto inner = tree.children[body->first_child];
      if (const auto* next = Branch(inner); next && !next->alternate) {
        plan[child.value].join_next = true;
        plan[inner.value].join_previous = true;
      }
      // The guard originally skipped precisely the rest of this block.
      // Never move lexical declarations or split a scope containing captures.
      const auto* exit = std::get_if<BreakStmt>(&tree.statements[inner.value].statement);
      if (guards && exit && exit->label == block.label && exit->target == id &&
          j + 1 < block.child_count && Clear(inner)) {
        shared = guard.has_value();
        guard = child;
      }
    }
    if (guard && !shared && plan[tree.children[block.first_child].value].branch != ReadableBranch::kGuardSuffix) {
      plan[guard->value].branch = ReadableBranch::kGuardSuffix;
      ++removed[block.label->value];
    }
  }
};
}
ReadableStatements BuildReadableStatements(const FunctionTree& tree,
    const BindingInitializers& bindings, const NullishSyntax& nullish,
    const LoopSyntax& loops, const OriginalFlow* original) {
  switch(kReadablePrinterPolicy){case PrinterPolicy::kReadableV1:break;}
  ReadableStatements out;
  const auto count = tree.statements.size();
  out.statements.resize(count);
  PhaseArena scratch;
  std::pmr::vector<std::uint32_t> reads{&scratch}, writes{&scratch};
  std::pmr::vector<std::uint8_t> captured{&scratch};
  // Only a switch with an adjacent snapshot needs the symbol census.
  // All such switches share the same immutable tree and capture facts.
  std::optional<SourceCells> cells;
  const auto prepare_switch = [&] {
    if (cells) return;
    reads.resize(tree.symbols.size());writes.resize(tree.symbols.size());
    captured.resize(tree.symbols.size());
    for(const auto symbol:tree.closure_captures){captured.at(symbol.value)=1;}
    for(const auto& e:tree.expressions){
      if(const auto* ref=std::get_if<SymbolExpr>(&e.expression))++reads.at(ref->symbol.value);
      if(const auto* assignment=std::get_if<AssignmentExpr>(&e.expression))
        if(const auto* target=std::get_if<SymbolTarget>(&assignment->target))++writes.at(target->symbol.value);
      if(const auto* update=std::get_if<UpdateExpr>(&e.expression))++writes.at(update->symbol.value);
    }
    for (const auto& s : tree.statements) {
      if (const auto* d = std::get_if<DeclarationStmt>(&s.statement); d && d->initializer)
        ++writes.at(d->symbol.value);
    }
    cells = AnalyzeSourceCells(tree);
  };
  std::pmr::vector<std::uint8_t> bound{&scratch}, guarded{&scratch}, empty{&scratch};
  std::pmr::vector<std::uint32_t> label_uses{&scratch}, removed_uses{&scratch};
  bound.resize(tree.scopes.size());
  empty.resize(count);label_uses.resize(tree.labels.size());
  removed_uses.resize(tree.labels.size());
  for(const auto& s:tree.symbols){bound.at(s.scope.value)=1;}
  if(tree.capture_scope)bound.at(tree.capture_scope->value)=1;
  // Build the guard index only when an adjacent read and write have
  // already passed the storage, projection and loading checks.
  const auto has_guard = [&](ExprId expression) {
    if (!original) return false;
    if (!guarded.empty()) return guarded[expression.value] != 0;
    guarded.resize(tree.expressions.size());
    // OriginalActionRegion is the independently checked raw read+HoleGuard
    // composition. A coincident identifier spelling is never guard evidence.
    for(const auto& r:original->action_regions){
      if(r.expression.value<guarded.size() && r.entry!=r.exit &&
          r.reference && r.reference->value<tree.symbols.size() &&
          FindOriginalActionRegion(*original,r.entry)==&r) {
        const auto* ref=std::get_if<SymbolExpr>(&tree.expressions[r.expression.value].expression);
        if(ref&&ref->symbol==r.reference)guarded[r.expression.value]=1;
      }
    }
    for(const auto& operation:original->operations) {
      if(!operation.evidence.Read().initialized_guard)continue;
      const auto& proof=*operation.evidence.Read().initialized_guard;
      const auto result=FindOriginalResult(*original,proof.load);
      if(!result || result->value!=proof.value || result->expression.value>=guarded.size())continue;
      // An initialized-cell guard is a verified non-Hole fact, not an absent
      // certificate. Retain the raw read/guard identity even when the VM guard
      // has already become a nonexecuting source anchor.
      const auto* read=std::get_if<SymbolExpr>(&tree.expressions[result->expression.value].expression);
      if(read && original->cells && proof.load.value<original->cells->references.size()) {
        const auto& ref=original->cells->references[proof.load.value];
        if(ref && ref->kind==CellAccessKind::kLoad && ref->expression==result->expression &&
            ref->cell.value<original->cells->bindings.size() &&
            original->cells->bindings[ref->cell.value].binding==read->symbol)guarded[result->expression.value]=1;
      }
    }
    return guarded[expression.value] != 0;
  };
  // Tail continues: walk each loop body's tail through blocks and unprojected
  // if-branches only (never into try/switch/labels of other statements).
  // Iterative; each statement is visited from at most one loop tail.
  std::pmr::vector<StmtId> tails{&scratch};
  std::size_t decisions = 0;
  for(std::size_t i=0;i<count;++i){
    const auto& node=tree.statements[i].statement;
    decisions += std::holds_alternative<IfStmt>(node);
    std::optional<StmtId> body;
    if(const auto* l=std::get_if<LoopStmt>(&node))body=l->body;
    else if(const auto* f=std::get_if<ForInStmt>(&node))body=f->body;
    else if(const auto* f=std::get_if<ForOfStmt>(&node))body=f->body;
    if(!body)continue;
    if (tails.empty()) tails.resize(count);
    const StmtId loop{static_cast<std::uint32_t>(i)};
    std::size_t size=0;tails[size++]=*body;
    while(size){const auto at=tails[--size];
      if(Projected(at,bindings,nullish,loops))continue;
      const auto& tail=tree.statements[at.value].statement;
      if(const auto* c=std::get_if<ContinueStmt>(&tail)){
        if(c->target!=loop)continue;
        if(!bindings.frame_resets_before.empty()) {
          if(std::ranges::binary_search(bindings.frame_resets_before,at))continue;
        }
        out.statements[at.value].omit_continue=1;
      }
      else if(const auto* block=std::get_if<BlockStmt>(&tail)){
        if(block->child_count)tails[size++]=tree.children[block->first_child+block->child_count-1];
      } else if(const auto* branch=std::get_if<IfStmt>(&tail)){
        tails[size++]=branch->consequent;
        if(branch->alternate){RequireTree(size<tails.size(),TreeStructureError::kOwnership);tails[size++]=*branch->alternate;}
      }
    }
  }
  for(std::size_t i=0;i<count;++i){
    const auto id=StmtId{static_cast<std::uint32_t>(i)};
    const auto* b=std::get_if<BlockStmt>(&tree.statements[i].statement);
    if(b&&!b->label&&!bound[b->scope.value] &&
        tree.scopes[b->scope.value].kind==ScopeKind::kBlock && !Projected(id,bindings,nullish,loops)) {
      bool clear=true;
      for(std::uint32_t j=0;j<b->child_count;++j){
        const auto child=tree.children[b->first_child+j];
        clear &= bindings.omitted[child.value] || out.statements[child.value].omit_continue ||
            DiscardedInvocationRead(tree,child).has_value();
      }
      empty[i]=clear;
    }
    const auto* block=std::get_if<BlockStmt>(&tree.statements[i].statement);
    if(!block)continue;
    for(std::uint32_t j=0;j<block->child_count;++j){
      const auto child=tree.children[block->first_child+j];
      // Only a discarded literal has no observable identity. Keep script
      // completion, frame checkpoints and other statement projections intact.
      if (!tree.script_scope && bindings.frame_markers.empty() &&
          bindings.frame_resets_before.empty() && bindings.frame_transfers_before.empty() &&
          bindings.frame_resets_after.empty() && !bindings.statements[child.value] &&
          !bindings.omitted[child.value] && !loops.initializer_owners[child.value] &&
          !loops.tail_starts[child.value] && !nullish.Omission(child) &&
          (nullish.statement_projections.empty() || !nullish.statement_projections[child.value])) {
        auto discarded = bindings.statement_values[child.value];
        if (!discarded) {
          if (const auto* effect = std::get_if<ExpressionStmt>(&tree.statements[child.value].statement))
            discarded = effect->expression;
        }
        if (discarded) {
          while (bindings.replacements[discarded->value])
            discarded = bindings.replacements[discarded->value];
          const auto& value = tree.expressions[discarded->value].expression;
          const auto* literal = std::get_if<ObjectExpr>(&value);
          const bool empty_object = std::holds_alternative<EmptyObjectExpr>(value) ||
              (literal && literal->kind == AggregateKind::kObject && !literal->properties.count);
          if (empty_object && !bindings.transports[discarded->value])
            out.statements[child.value].omit_snapshot = 1;
        }
      }
      // A switch's repeated cache reads print once. Forward only its sole
      // adjacent private definition; captured/observable/name-inferred values
      // and every additional read/write keep the original snapshot.
      if(j && std::holds_alternative<SwitchStmt>(tree.statements[child.value].statement)) {
        const auto& sw=std::get<SwitchStmt>(tree.statements[child.value].statement);
        if (sw.predicate_cases) continue;
        const auto syntax=VerifySwitchSyntax(tree,sw);
        const auto previous=tree.children[block->first_child+j-1];
        std::optional<ExprId> value;std::optional<SymbolId> target;
        if(const auto* d=std::get_if<DeclarationStmt>(&tree.statements[previous.value].statement)){
          value=d->initializer;target=d->symbol;
        } else if(const auto* st=std::get_if<ExpressionStmt>(&tree.statements[previous.value].statement))
          if(const auto* a=std::get_if<AssignmentExpr>(&tree.expressions[st->expression.value].expression))
            if(const auto* t=std::get_if<SymbolTarget>(&a->target)){value=a->value;target=t->symbol;}
        const auto& cases=std::get<BlockStmt>(tree.statements[sw.body.value].statement);
        std::uint32_t uses=0;
        for(std::uint32_t c=0;c<cases.child_count;++c){
          const auto& clause=std::get<SwitchCaseStmt>(tree.statements[tree.children[cases.first_child+c].value].statement);
          if(clause.condition)++uses;
        }
        if (!value || target != syntax.cache) continue;
        prepare_switch();
        if(cells->captures_complete &&
            cells->access[syntax.cache.value]==CellVisibility::kClosed && !captured[syntax.cache.value] &&
            tree.symbols[syntax.cache.value].kind==BindingKind::kCompilerTemporary &&
            bindings.Storage(syntax.cache)==syntax.cache && bindings.ReadBinding(syntax.cache)==syntax.cache &&
            reads[syntax.cache.value]==uses && writes[syntax.cache.value]==1 &&
            !Projected(child,bindings,nullish,loops) && !bindings.omitted[previous.value] &&
            !bindings.statement_values[previous.value] && !bindings.declaration_values[previous.value] &&
            !bindings.declaration_completions[previous.value] && !loops.initializer_owners[previous.value] &&
            !loops.tail_starts[previous.value] &&
            !std::holds_alternative<FunctionExpr>(tree.expressions[value->value].expression) &&
            !std::holds_alternative<ClassExpr>(tree.expressions[value->value].expression)) {
          if (out.switch_values.empty()) out.switch_values.resize(count);
          out.switch_values[child.value]=value;out.statements[previous.value].omit_snapshot=1;
        }
      }
      const auto* expr=std::get_if<ExpressionStmt>(&tree.statements[child.value].statement);
      if(!expr)continue;
      const auto* read=std::get_if<SymbolExpr>(&tree.expressions[expr->expression.value].expression);
      if(!read)continue;
      out.statements[child.value].guard=ReadableGuard::kNoCertificate;
      // A lazy module GetValue can execute dependency code, not just a TDZ
      // check. A native write cannot replace that independent observation.
      if(read->loading!=analysis::ModuleLoading::kOrdinary)continue;
      if(j+1==block->child_count)continue;
      const auto next=tree.children[block->first_child+j+1];
      const auto* statement=std::get_if<ExpressionStmt>(&tree.statements[next.value].statement);
      if(!statement)continue;
      const auto* assignment=std::get_if<AssignmentExpr>(&tree.expressions[statement->expression.value].expression);
      const auto* update=std::get_if<UpdateExpr>(&tree.expressions[statement->expression.value].expression);
      std::optional<SymbolId> target;
      if(assignment) {
        if(const auto* symbol=std::get_if<SymbolTarget>(&assignment->target))target=symbol->symbol;
      } else if(update)target=update->symbol;
      if(!target)continue;
      out.statements[child.value].guard=ReadableGuard::kBinding;
      // Compare actual projected storage/reference identity, never just names.
      if(bindings.ReadBinding(expr->expression,read->symbol)!=bindings.Storage(*target))continue;
      out.statements[child.value].guard=ReadableGuard::kProjection;
      if(Projected(child,bindings,nullish,loops)||Projected(next,bindings,nullish,loops)||
          bindings.replacements[expr->expression.value] ||
          bindings.replacements[statement->expression.value] ||
          (!bindings.read_literals.empty() && bindings.read_literals[expr->expression.value]) ||
          (!bindings.literals.empty() && bindings.literals[read->symbol.value]))continue;
      out.statements[child.value].guard=ReadableGuard::kNoCertificate;
      if(!has_guard(expr->expression))continue;
      out.statements[child.value].guard=ReadableGuard::kRhsEffect;
      // Whole projected RHS summary includes every child, hook, throw and
      // suspension. PutValue's TDZ test moves only across an inert evaluation.
      if(assignment && bindings.evaluations[assignment->value.value]!=ExpressionEvaluation::kInert)continue;
      // Native update GetValue is its first action, before ToNumeric and
      // PutValue. The same binding's TDZ check therefore does not move at all.
      out.statements[child.value].guard=ReadableGuard::kRemove;
    }
  }
  const bool plain_frame = !tree.script_scope &&
      bindings.frame_markers.empty() && bindings.frame_resets_before.empty() &&
      bindings.frame_transfers_before.empty() && bindings.frame_resets_after.empty() &&
      bindings.frame_predicate_resets.empty();
  const bool structured = plain_frame && !tree.generator_invocation_end;
  const bool generator_dispatch = plain_frame && tree.generator_invocation_end &&
      IsGeneratorCallable(tree.callable) && decisions >= 3;
  Continuations control{tree, bindings, nullish, loops, bound, out,
      std::pmr::vector<Completion>{&scratch}, std::pmr::vector<StmtId>{&scratch},
      std::pmr::vector<StmtId>{&scratch}};
  const bool regions = structured && (decisions >= 3 || !tree.labels.empty());
  if (regions) {
    control.facts.resize(count);
    control.order.reserve(count);
    control.transfers.reserve(tree.labels.size());
  }
  StructuredBranches branches{tree, bindings, nullish, loops, bound, out.statements, control,
      std::pmr::vector<ExprId>{&scratch}};
  std::pmr::vector<StmtId> run{&scratch};
  struct Visit {StmtId id;std::optional<StmtId> breakable; StmtId fallthrough;};
  const bool ark_retained_cleanup = original && original->iterations && !original->iterations->retained_returns.empty();
  // Reuse the emptied tail walk's stack as the optional context column.
  // Its end index cannot denote a statement, and ordinary methods leave it idle.
  const StmtId no_iteration{static_cast<std::uint32_t>(count)};
  std::pmr::vector<Visit> stack{&scratch};stack.resize(count);std::size_t size=0;
  if(count) {
    if (ark_retained_cleanup) {
      if (tails.empty()) tails.resize(count);
      tails[0] = no_iteration;
    }
    stack[size++]={tree.body,{},no_iteration};
  }
  while(size){
    const auto at=stack[--size];const auto& node=tree.statements[at.id.value].statement;
    const auto* list = std::get_if<BlockStmt>(&node);
    if (regions) control.order.push_back(at.id);
    else if (structured && list) branches.Fold(at.id, *list, run, removed_uses);
    else if (generator_dispatch && list && branches.Clear(at.id)) {
      // Native generators print a single body. Only consume adjacent
      // terminating tests, without relocating statements across suspension
      // points or touching the raw invocation/continuation split.
      for (std::uint32_t i=0; i+2<list->child_count; ++i) {
        const auto child = control.At(*list,i);
        if (control.Simple(child) && control.Get<IfStmt>(child))
          branches.Dispatch(*list,i,child,run);
      }
    }
    const auto tail_iteration = ark_retained_cleanup && tails[size] != no_iteration
        ? std::optional{tails[size]} : std::nullopt;
    if(const auto* b=std::get_if<IfStmt>(&node);!regions&&b&&b->alternate&&out.statements[at.id.value].branch==ReadableBranch::kKeep&&!Projected(at.id,bindings,nullish,loops)){
      if(empty[b->alternate->value])out.statements[at.id.value].branch=ReadableBranch::kDropElse;
      else if(empty[b->consequent.value])out.statements[at.id.value].branch=ReadableBranch::kInvert;
    }
    if(const auto* exit=std::get_if<BreakStmt>(&node);exit&&exit->label){
      if (regions) control.transfers.push_back(at.id);
      ++label_uses.at(exit->label->value);
      if (exit->target == at.fallthrough && branches.Clear(at.id)) {
        out.statements[at.id.value].omit_break = true;
        ++removed_uses.at(exit->label->value);
      }
      if(at.breakable==exit->target && std::holds_alternative<SwitchStmt>(tree.statements[exit->target.value].statement)){
        out.statements[at.id.value].plain_break=1;++removed_uses.at(exit->label->value);
      }
    }
    if(const auto* exit=std::get_if<ContinueStmt>(&node);exit&&exit->label) {
      ++label_uses.at(exit->label->value);
      if (tail_iteration == exit->target && at.breakable != tail_iteration &&
          !Projected(at.id, bindings, nullish, loops)) {
        out.statements[at.id.value].plain_break = 1;
        ++removed_uses.at(exit->label->value);
      }
    }
    const auto* ordinary_loop = std::get_if<LoopStmt>(&node);
    const auto* iterator = std::get_if<ForOfStmt>(&node);
    const bool other_breakable = std::holds_alternative<SwitchStmt>(node) ||
        std::holds_alternative<ForInStmt>(node);
    const auto owner = ordinary_loop || iterator || other_breakable ? std::optional{at.id} : at.breakable;
    auto tail = tail_iteration;
    std::optional<StmtId> last;
    // Ark can inline an iterator close on a labelled continue across an
    // ordinary loop. At the outer iteration's normal tail, breaking that
    // single inner loop reaches the same next step without an iterator exit.
    if (iterator) {
      tail = ark_retained_cleanup && !Projected(at.id, bindings, nullish, loops)
          ? std::optional{at.id} : std::nullopt;
    } else if (tail) {
      const bool awaiting_loop = at.breakable == tail;
      const auto* protection = std::get_if<TryStmt>(&node);
      if (other_breakable || (ordinary_loop && !awaiting_loop) ||
          (protection && protection->finalizer) || Projected(at.id, bindings, nullish, loops)) {
        tail.reset();
      } else if (awaiting_loop && !ordinary_loop && !std::holds_alternative<IfStmt>(node) && !protection) {
        const auto* block = std::get_if<BlockStmt>(&node);
        if (block && !block->label && block->child_count)
          last = tree.children[block->first_child + block->child_count - 1];
        else tail.reset();
      }
    }
    StatementChildren(tree, at.id, [&](StmtId child) {
      RequireTree(size < stack.size(), TreeStructureError::kOwnership);
      if (ark_retained_cleanup)
        tails[size] = !last || last == child ? tail.value_or(no_iteration) : no_iteration;
      auto fallthrough = no_iteration;
      if (structured && !tree.labels.empty() &&
          (list || std::holds_alternative<IfStmt>(node)) && branches.Clear(at.id)) {
        if (!list) fallthrough = at.fallthrough;
        else if (child == tree.children[list->first_child + list->child_count - 1])
          fallthrough = list->label ? at.id : at.fallthrough;
      }
      // Even in a resumable body a direct final break to this very block
      // crosses no suspension or cleanup. Never elide a frame write site.
      if (!structured && list && list->label && !tree.script_scope &&
          (!tree.generator_invocation_end || IsGeneratorCallable(tree.callable)) &&
          child == control.At(*list, list->child_count - 1) && branches.Clear(at.id) &&
          !std::ranges::binary_search(bindings.frame_markers, child) &&
          !std::ranges::binary_search(bindings.frame_resets_before, child) &&
          !std::ranges::binary_search(bindings.frame_transfers_before, child) &&
          !std::ranges::binary_search(bindings.frame_resets_after, child) &&
          !std::ranges::binary_search(bindings.frame_resets_after, at.id))
        fallthrough = at.id;
      if (regions) control.facts[child.value].parent = at.id;
      stack[size++] = {child, owner, fallthrough};
    });
  }
  if (regions) {
    control.Summarize(removed_uses);
    for (const auto id : control.order)
      if (const auto* list = control.Get<BlockStmt>(id)) branches.Fold(id, *list, run, removed_uses);
    // A guard that leaves other transfers to its label alive saves no
    // scope. Keep its short jump rather than indent a deep continuation.
    if (!label_uses.empty()) for (auto id : control.order) {
      if (control.Row(id).branch != ReadableBranch::kGuardSuffix || !control.Get<IfStmt>(id)) continue;
      const auto parent = control.facts[id.value].parent;
      const auto label = control.Get<BlockStmt>(parent)->label->value;
      if (removed_uses[label] < label_uses[label] && control.facts[parent.value].depth >= 3) {
        control.Row(id).branch = ReadableBranch::kKeep;
        --removed_uses[label];
      }
    }
    std::pmr::vector<StmtId> label_sites(label_uses.size(),tree.body,&scratch);
    control.Exits(label_uses,removed_uses,run,label_sites);
    if (!label_uses.empty()) control.ReturnExits(removed_uses);
    if (!label_uses.empty()) control.TerminalGuards(label_uses);
    if (!label_uses.empty()) {
      control.JoinGuards(label_uses,removed_uses,run);
      control.SharedJoins(label_uses,removed_uses,run);
    }
    if (!ark_retained_cleanup) control.TailResults();
    control.Guards();
    for (const auto id : control.order) {
      const auto* b = control.Get<IfStmt>(id);
      if (!b || !b->alternate || !control.Simple(id)) continue;
      if (empty[b->alternate->value]) control.Row(id).branch = ReadableBranch::kDropElse;
      else if (empty[b->consequent.value]) control.Row(id).branch = ReadableBranch::kInvert;
    }
    if (!label_uses.empty()) {
      Continuations::AlternativeList alternatives(run.get_allocator());
      control.NormalExits(label_uses,removed_uses,alternatives,label_sites);
      // Visit the relocated source before its enclosing continuation.
      for (auto it = control.order.rbegin(); it != control.order.rend(); ++it) {
        const auto id = *it;
        if (control.Row(id).branch == ReadableBranch::kEndThen)
          branches.TransferCases(id,run);
        if (const auto* list = control.Get<BlockStmt>(id))
          branches.GuardCases(id,*list,run,label_uses,removed_uses);
      }
      // Leave dispatch chains intact until GuardCases has selected switches.
      control.Alternatives(label_uses,removed_uses,alternatives,true);
      control.SearchLoops(label_uses,removed_uses);
      control.MovedTails(removed_uses);
    }
    if (!ark_retained_cleanup) control.CompletionGuards();
  }
  if (!label_uses.empty()) for(std::size_t i=0;i<count;++i){
    if (const auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement); block && block->label && block->label->value < label_uses.size())
      out.statements[i].omit_label = removed_uses[block->label->value] &&
          label_uses[block->label->value] == removed_uses[block->label->value];
    if (regions && out.statements[i].omit_label && control.facts[i].plain_scope &&
        out.statements[i].branch == ReadableBranch::kKeep) {
      const auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement);
      // A leading guard owns the inline block form. Later guards close
      // themselves in the list cursor and need no extra enclosing braces.
      if (block && block->child_count &&
          control.Row(control.At(*block,0)).branch != ReadableBranch::kGuardSuffix &&
          (control.Get<BlockStmt>(control.facts[i].parent) ||
           std::ranges::none_of(std::span(tree.children).subspan(block->first_child,block->child_count),
               [&](StmtId child) { return out.statements[child.value].branch == ReadableBranch::kGuardSuffix; })))
        out.statements[i].branch = ReadableBranch::kFlat;
    }
    if(const auto* sw=std::get_if<SwitchStmt>(&tree.statements[i].statement);sw&&sw->label)
      out.statements[i].omit_label=label_uses[sw->label->value]==removed_uses[sw->label->value];
    if (ark_retained_cleanup) {
      if (const auto* loop = std::get_if<ForOfStmt>(&tree.statements[i].statement); loop && loop->label)
        out.statements[i].omit_label = removed_uses[loop->label->value] != 0 &&
            label_uses[loop->label->value] == removed_uses[loop->label->value];
    }
  }
  if (!label_uses.empty()) for(std::size_t i=0;i<count;++i){
    if(const auto* b=std::get_if<BreakStmt>(&tree.statements[i].statement);b&&b->label&&out.statements[i].plain_break)
      out.statements[i].plain_break=label_uses[b->label->value]==removed_uses[b->label->value];
  }
  CollectReceiverInitializers(tree, bindings, nullish, loops, out);
  return out;
}
bool VerifyReadableStatements(const FunctionTree& t,const BindingInitializers& b,
    const NullishSyntax& n,const LoopSyntax& l,const OriginalFlow* original,
    const ReadableStatements& plan){
  return plan==BuildReadableStatements(t,b,n,l,original);
}
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "predicate_projection.h"
#include "../phase_arena.h"
#include "readable_statements.h"
#include <algorithm>
#include "discarded_read.h"
#include "tail_completion.h"
#include "original_flow.h"
#include "statement_children.h"
#include "statement_projection.h"
#include "grouping_plan.h"
#include "switch_syntax.h"
#include "predicate_facts.h"
#include "cell_access.h"

namespace abcd::source {
namespace {
// The nearest physical owner of an unlabelled break is unchanged when
// the entire statement is nested inside a recovered switch case.
bool OwnsBreak(const TreeStatement& node) {
  return std::holds_alternative<LoopStmt>(node) || std::holds_alternative<ForOfStmt>(node) ||
      std::holds_alternative<ForInStmt>(node) || std::holds_alternative<SwitchStmt>(node);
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
  // kKeep means no synthetic edge, kDetached a live labelled edge.
  // Otherwise this is the final replacement for that one edge.
  ReadableBranch suffix_completion = ReadableBranch::kKeep;
  bool copied_read = false;  // this return's exact local read was reproduced
  bool projected_declaration = false;  // an assignment now introduces a binding
  bool closed : 1 = false;    // no normal path at this statement's end
  bool tail_known : 1 = false;
  bool tail_pending : 1 = false;
  bool tail_scanned : 1 = false;
  bool at_tail : 1 = false;
  bool loop_breakable : 1 = false;  // nearest lexical break owner is a loop
  bool retired_boundary : 1 = false;  // frozen for the nested guard census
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
  bool protected_transfers;
  // Reused only for non-transparent lexical paths. Never copy the operands.
  std::pmr::vector<ExprId> terminal_operands{order.get_allocator().resource()};
  std::pmr::vector<SymbolId> terminal_reads{order.get_allocator().resource()};

  template<class T> const T* Get(StmtId id) const {
    return std::get_if<T>(&tree.statements[id.value].statement);
  }
  bool Clear(StmtId id) const { return !Projected(id, bindings, nullish, loops); }
  ReadableStatement& Row(StmtId id) const { return out.statements[id.value]; }
  // A projected optional call can own a contiguous suffix of its
  // enclosing list as well as both raw branches. Its retained transfer
  // runs after the call on every normal path. Only the unprojected
  // lexical successor can prove that this transfer is redundant.
  void ProgramTail(const BlockStmt& list, StmtId last, StmtId successor) {
    if (nullish.statement_transfers.empty() || nullish.statement_omitted_by.empty()) return;
    const auto root = nullish.statement_omitted_by[last.value].value_or(last);
    const auto transfer = nullish.statement_transfers[root.value];
    if (!transfer || nullish.statement_omitted_by[root.value] ||
        nullish.statement_omitted_by[transfer->value] != root ||
        nullish.statement_forms[root.value] != NullishStatementForm::kProgram ||
        !nullish.statement_projections[root.value] ||
        (!nullish.guarded_call_completions.empty() && nullish.guarded_call_completions[root.value])) return;
    const auto* jump = Get<BreakStmt>(*transfer);
    if (!jump || !jump->label || jump->target != successor || !Get<BlockStmt>(successor)) return;
    // Require the owner in this list. A projected descendant of a
    // different block cannot inherit its surrounding program's exit.
    for (auto i = list.child_count; i; --i) {
      const auto child = At(list,i-1);
      if (child == root) {
        Row(*transfer).omit_break = true;
        return;
      }
      if (nullish.statement_omitted_by[child.value] != root &&
          !BoundaryOnlyExpression(tree,bindings,nullish,loops,child)) return;
    }
  }

  bool RetiredProgramEdge(StmtId edge, const BreakStmt& jump) const {
    if (nullish.statement_omitted_by.empty() || nullish.statement_transfers.empty()) return false;
    const auto owner = nullish.statement_omitted_by[edge.value];
    if (!owner) return false;
    const auto selected = nullish.statement_transfers[owner->value];
    if (!selected || !Row(*selected).omit_break) return false;
    const auto* representative = Get<BreakStmt>(*selected);
    return representative && representative->target == jump.target && representative->label == jump.label;
  }

  bool Hidden(StmtId id) const {
    return BindingElidesExpression(tree, bindings, id);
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
          f.projected_declaration |= bindings.statements[c.value].has_value();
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
      // Use the same decision depth before and after guard folding so
      // an enclosing early return does not turn back into a nested arm.
      if (const auto* branch = Get<IfStmt>(id)) f.depth += 1 + branch->folded_guards;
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
  enum class PathUse { kRelocate, kSharedGuards, kLoopAction };
  bool OpenPath(StmtId jump, StmtId target, PathUse use) const {
    auto p = facts[jump.value].parent;
    while (true) {
      if (const auto* block = Get<BlockStmt>(p)) {
        if (!facts[p.value].plain_scope ||
            (use != PathUse::kRelocate && (facts[p.value].projected_declaration || tree.capture_scope == block->scope)))
          return false;
        if (use == PathUse::kLoopAction && ((block->label && p != target) ||
            (p != target && StructuralScope(tree,p))))
          return false;
      } else if (!Get<IfStmt>(p)) return false;
      if (use == PathUse::kLoopAction && !Simple(p)) return false;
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
                std::pmr::vector<std::uint32_t>& removed, std::span<const StmtId> guards = {}) {
    if (b.child_count < 2 || !b.label || !facts[parent.value].plain_scope ||
        !block.child_count || !Simple(parent) || Row(id).omit_label ||
        !Simple(jump) || Row(jump).omit_break || !OpenPath(jump,id,guards.empty() ? PathUse::kRelocate : PathUse::kSharedGuards)) return;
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
    if (!guards.empty()) {
      CommitSharedGuards(guards);
      removed[block.label->value] = uses[block.label->value];
    } else ++removed[block.label->value];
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
    // projected initializer or original local starts its range here.
    // The last use must stay in this retry. An original declaration
    // additionally needs its own block and complete capture evidence.
    std::size_t segment = 0;
    for (std::uint32_t i=0; i+1<block.child_count; ++i) {
      const auto c = At(block,i);
      if (segment && (Get<DeclarationStmt>(c) || bindings.statements[c.value])) {
        const auto& init = bindings.statements[c.value];
        if (!allow_initializer || !GuardDeclaration(c,block.scope)) return;
        if (!init && bindings.omitted[c.value]) return;
        const auto symbol = init ? init->symbol : Get<DeclarationStmt>(c)->symbol;
        const auto& use = bindings.scope_uses[symbol.value];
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
  enum class LoopTransfer { kBreak, kEnclosingBreak, kRecordMatch, kPropagate };
  bool LocalLoop(StmtId jump, StmtId loop, LoopTransfer transfer, StmtId* leaf = nullptr) const {
    // For discovery, loop denotes the outer label boundary. Stop before
    // that boundary even if a more distant loop has the same successor.
    const bool discover = transfer == LoopTransfer::kEnclosingBreak;
    if ((!discover && !Loop(loop)) || !Simple(loop) || !Simple(jump) || Row(jump).omit_break)
      return false;
    bool crossed = false;
    if (leaf) *leaf = loop;
    for (auto item = jump; facts[item.value].parent != loop;) {
      const auto p = facts[item.value].parent;
      if (p == tree.body) return false;
      if (discover && Loop(p)) {
        if (!leaf || !Simple(p)) return false;
        *leaf = p;
        return true;
      }
      const auto* branch = Get<IfStmt>(p);
      if (transfer == LoopTransfer::kPropagate && EnumerationBody(p)) {
        // Insert the propagation check at the inner loop's own list
        // cursor, before any following sibling. A close exception caught
        // between levels could leave a stale outcome, so reject that path.
        const auto parent = facts[p.value].parent;
        if (!protected_transfers || !EnumerationBody(loop) || !Get<BlockStmt>(parent) ||
            !Simple(parent) || !Simple(p)) return false;
        if (!crossed && leaf) *leaf = p;
        crossed = true;
      } else if (!branch && !Get<BlockStmt>(p)) {
        // Both breaks leave the same protected regions before the loop
        // closes. A match write, however, would survive a finally that
        // overrides the transfer (for instance by continuing the loop).
        const auto* protection = Get<TryStmt>(p);
        if (!protection || !protected_transfers || crossed ||
            (protection->finalizer && !discover && transfer != LoopTransfer::kBreak)) return false;
      }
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
    return !discover;
  }
  // Compare the loop's exhaustion edge, not the successor of the jump.
  // The latter can be an arbitrary effect in the rest of the loop body.
  bool SameLoopCompletion(StmtId jump, StmtId target, std::span<const StmtId> next) const {
    if (!protected_transfers || !facts[jump.value].loop_breakable) return false;
    StmtId loop{};
    if (!LocalLoop(jump,target,LoopTransfer::kEnclosingBreak,&loop) ||
        next[loop.value] != next[target.value])
      return false;
    // Both paths must leave the same scopes. Do not infer equivalence
    // from a shared sentinel inside a relocated or protected region.
    for (auto p = facts[loop.value].parent; p != target; p = facts[p.value].parent) {
      if (p == tree.body || !Simple(p)) return false;
      if (Get<BlockStmt>(p) || Get<IfStmt>(p)) continue;
      const auto* protect = Get<TryStmt>(p);
      if (!protect || protect->finalizer) return false;
    }
    return true;
  }
  void PublishSearchPath(StmtId edge, StmtId loop, bool selection) {
    for (auto p = facts[edge.value].parent; p != loop; p = facts[p.value].parent) {
      facts[p.value].writes_outer_match = true;
      if (EnumerationBody(p))
        Row(p).branch = selection ? Style::kPropagateSelection : Style::kPropagateMatch;
    }
  }
  // An uninitialized selection represents exhaustion. Only non-nullish
  // primitive literals can be selected before iterator close. The original
  // destination is assigned once, after close, even if it is captured.
  bool LiteralSelection(const AssignmentExpr* fallback, StmtId hit) const {
    const auto* choice = LocalStore(hit);
    if (!SameDestination(fallback,choice)) return false;
    const auto* value = std::get_if<TreeLiteral>(&tree.expressions[fallback->value.value].expression);
    const auto* selected = std::get_if<TreeLiteral>(&tree.expressions[choice->value.value].expression);
    return value && selected && value->index() == selected->index() &&
        (std::holds_alternative<TextId>(*value) || std::holds_alternative<IntegerLiteral>(*value) ||
         std::holds_alternative<BooleanLiteral>(*value));
  }
  // Most search exits have one source. Build a compact reverse index
  // only if a candidate actually needs all the sources of a shared hit.
  struct IncomingExits {
    std::pmr::vector<std::size_t> offsets;
    std::pmr::vector<StmtId> edges;
  };
  std::span<const StmtId> HitEdges(std::uint32_t key, const std::pmr::vector<StmtId>& source,
                                   const std::pmr::vector<std::uint32_t>& uses,
                                   IncomingExits& index) const {
    if (uses[key] == 1) return {&source[key],1};
    return IndexedEdges(key,uses.size(),index);
  }
  std::span<const StmtId> IndexedEdges(std::uint32_t key, std::size_t label_count,
                                       IncomingExits& index) const {
    if (index.offsets.empty()) {
      index.offsets.resize(label_count+1);
      index.edges.resize(transfers.size());
      for (auto edge : transfers) ++index.offsets[Get<BreakStmt>(edge)->label->value];
      // Inclusive ends become starts as the edge array fills backwards.
      for (std::size_t i=1; i<index.offsets.size(); ++i)
        index.offsets[i] += index.offsets[i-1];
      for (auto edge : transfers)
        index.edges[--index.offsets[Get<BreakStmt>(edge)->label->value]] = edge;
    }
    return std::span<const StmtId>(index.edges).subspan(index.offsets[key],
        index.offsets[key+1]-index.offsets[key]);
  }
  // Check the entire incoming slice before publishing any transfer.
  // Only sibling tests in a common innermost loop can be joined.
  std::optional<StmtId> SearchLeaf(StmtId target, StmtId loop,
                                   std::span<const StmtId> edges, std::uint32_t expected) const {
    if (edges.empty() || edges.size() != expected) return {};
    auto leaf = loop;
    for (auto edge : edges) {
      StmtId inner{};
      if (!ExitTo(edge,target) || !LocalLoop(edge,loop,LoopTransfer::kPropagate,&inner)) return {};
      if (edge == edges.front()) leaf = inner;
      else if (leaf != inner) leaf = loop;
    }
    return leaf;
  }
  // L1: { L0: { for (...) { ... } miss; return x; }
  //       x = v; return x; } x = v; return x;
  // All hits close the same iterators before reaching one identical
  // completion. Keep the outer copy in place, outside the search scope.
  bool SharedSearchReturn(StmtId inner, const BlockStmt& block,
                          const std::pmr::vector<StmtId>& source,
                          const std::pmr::vector<std::uint32_t>& uses,
                          std::pmr::vector<std::uint32_t>& removed,
                          std::pmr::vector<StmtId>& labels, IncomingExits& incoming) {
    if (!protected_transfers || !block.label || block.child_count < 2 || block.child_count > 3 ||
        !facts[inner.value].plain_scope || facts[inner.value].writes_outer_match ||
        !Simple(inner) || tree.ark_async_generator_return || !bindings.derived_super_prefixes.empty() ||
        !bindings.frame_resets_return.empty() || !bindings.frame_transfers_return.empty()) return false;
    const auto loop = At(block,0);
    if (!EnumerationBody(loop) || !Simple(loop)) return false;
    const auto miss = At(block,block.child_count-1);
    const auto* ret = Get<ReturnStmt>(miss);
    if (!ret || !ret->value || ret->implicit_receiver || ret->without_await || !Simple(miss) ||
        (block.child_count == 3 && (!Simple(At(block,1)) || !Get<ExpressionStmt>(At(block,1)))))
      return false;

    labels.clear();
    labels.push_back(inner);
    auto child = inner;
    while (child != tree.body) {
      const auto owner = facts[child.value].parent;
      const auto* list = Get<BlockStmt>(owner);
      if (!list || !list->label || !Simple(owner) || !facts[owner.value].plain_scope ||
          facts[owner.value].writes_outer_match || !uses[list->label->value] ||
          removed[list->label->value] || list->child_count < 2 || list->child_count > 3 ||
          At(*list,0) != child || owner == tree.body) break;
      const auto parent = facts[owner.value].parent;
      const auto* outer = Get<BlockStmt>(parent);
      const auto n = list->child_count;
      if (!outer || !Simple(parent) || outer->child_count < n ||
          At(*outer,outer->child_count-n) != owner) break;
      const auto left = At(*list,n-1);
      const auto right = At(*outer,outer->child_count-1);
      const auto* a = Get<ReturnStmt>(left);
      const auto* b = Get<ReturnStmt>(right);
      if (!a || !b || !a->value || !b->value || a->implicit_receiver || b->implicit_receiver ||
          a->without_await || b->without_await || !Simple(left) || !Simple(right) ||
          !OriginalOperand(*a->value) || !OriginalOperand(*b->value)) break;
      if (n == 2) {
        const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[a->value->value].expression);
        const auto* other = std::get_if<TreeLiteral>(&tree.expressions[b->value->value].expression);
        if (!literal || !other || *literal != *other) break;
      } else {
        const auto store = At(*list,1);
        if (!SameStore(store,At(*outer,outer->child_count-2))) break;
        const auto slot = std::get<SymbolTarget>(LocalStore(store)->target).symbol;
        if (!ReadsStoredResult(*a->value,slot) || !ReadsStoredResult(*b->value,slot)) break;
      }
      labels.push_back(owner);
      child = owner;
    }
    if (labels.size() < 2) return false;
    for (auto label : labels) {
      const auto key = Get<BlockStmt>(label)->label->value;
      const auto edges = HitEdges(key,source,uses,incoming);
      if (!SearchLeaf(label,loop,edges,uses[key])) return false;
    }
    for (auto label : labels) {
      const auto& list = *Get<BlockStmt>(label);
      const auto key = list.label->value;
      for (auto edge : HitEdges(key,source,uses,incoming)) {
        PublishSearchPath(edge,loop,false);
        Row(edge).branch = Style::kMatchBreak;
      }
      if (label != inner) {
        Row(label).branch = Style::kFlat;
        Row(At(list,list.child_count-1)).branch = Style::kDeadReturn;
        if (list.child_count == 3) Row(At(list,1)).branch = Style::kSharedStore;
      }
      removed[key] = uses[key];
    }
    out.match_binding = true;
    Row(inner).branch = Style::kMatchScope;
    Row(loop).branch = Style::kMatchLoop;
    // In adjacent single-statement arms the published match writes
    // refer to the same lexical flag and the same immediate loop.
    SearchTestPairs(loop,[&](StmtId edge) -> std::optional<StmtId> {
      if (Row(edge).branch == Style::kMatchBreak && !Row(edge).omit_break) return inner;
      return {};
    },true);
    return true;
  }
  // Each label owns one or more hit edges. Its parent owns the store
  // reached on that hit. The innermost list owns the exhaustion store.
  bool SharedSearchResult(StmtId owner, const BlockStmt& outer, StmtId id,
                          const std::pmr::vector<StmtId>& source,
                          const std::pmr::vector<std::uint32_t>& uses,
                          std::pmr::vector<std::uint32_t>& removed,
                          std::pmr::vector<StmtId>& labels, IncomingExits& incoming) {
    if (!outer.label || outer.child_count != 2 || !protected_transfers ||
        !uses[outer.label->value] || removed[outer.label->value] ||
        facts[owner.value].writes_outer_match || !facts[owner.value].plain_scope) return false;
    const auto count = uses[outer.label->value];
    labels.clear();
    auto loop = id;
    while (labels.size() < count) {
      const auto* list = Get<BlockStmt>(loop);
      if (!list || !list->label || list->child_count != 3 || !Simple(loop) ||
          !uses[list->label->value] || removed[list->label->value] ||
          !facts[loop.value].plain_scope || !ExitTo(At(*list,2),owner)) return false;
      labels.push_back(loop);
      loop = At(*list,0);
    }
    if (!EnumerationBody(loop)) return false;
    const auto miss = At(*Get<BlockStmt>(labels.back()),1);
    if (!Simple(miss) || !Get<ExpressionStmt>(miss)) return false;
    const auto hit_store = [&](StmtId label) {
      return At(*Get<BlockStmt>(facts[label.value].parent),1);
    };
    const auto retained = At(outer,1);
    // A single destination may still have multiple incoming hits. Claim
    // the pair before return folding splits its exhaustion continuation.
    // Leave single-edge pairs to LoopPair.
    if (count == 1 && (uses[Get<BlockStmt>(id)->label->value] < 2 ||
                       !Simple(retained) || !Get<ExpressionStmt>(retained))) return false;
    bool shared = true;
    std::size_t repeated = 0;
    for (auto label : labels) {
      const auto key = Get<BlockStmt>(label)->label->value;
      const auto edges = HitEdges(key,source,uses,incoming);
      if (!SearchLeaf(label,loop,edges,uses[key])) return false;
      repeated += edges.size()-1;
      if (label != id && shared) shared = SameStore(hit_store(label),retained,loop);
    }
    if (!shared) {
      const auto* fallback = LocalStore(miss);
      for (auto label : labels)
        if (!LiteralSelection(fallback,hit_store(label))) return false;
    }

    // All transfers to owner have been accounted for by the chain's
    // final jumps. This makes membership an O(1) test without a new map.
    const auto outcome = [&](StmtId edge) -> std::optional<StmtId> {
      const auto* jump = Get<BreakStmt>(edge);
      const auto* block = jump ? Get<BlockStmt>(jump->target) : nullptr;
      if (!block || !block->label || block->child_count != 3 ||
          !ExitTo(At(*block,2),owner) || !ExitTo(edge,jump->target)) return {};
      return shared ? owner : jump->target;
    };
    // A moved literal must have a single destination span. For a group
    // of N tests, N-1 adjacent pairs prove exactly one surviving arm.
    if (!shared && repeated && SearchTestPairs(loop,outcome,false) != repeated) return false;
    if (shared || repeated) SearchTestPairs(loop,outcome,true);
    // Commit only after every hit, miss and common exit has a witness.
    for (auto label : labels) {
      const auto& block = *Get<BlockStmt>(label);
      const auto key = block.label->value;
      const auto store = hit_store(label);
      for (auto edge : HitEdges(key,source,uses,incoming)) {
        PublishSearchPath(edge,loop,!shared);
        if (!shared) Link(edge,store);
        Row(edge).branch = shared ? Style::kMatchBreak : Style::kSelectLiteral;
      }
      if (!shared) Row(store).branch = Style::kSelectedStore;
      else if (label != id) Row(store).branch = Style::kSharedStore;
      Row(label).branch = Style::kFlat;
      Row(At(block,2)).omit_break = true;
      removed[key] = uses[key];
    }
    out.match_binding = true;
    if (shared) {
      Row(owner).branch = Style::kMatchScope;
      Row(id).branch = Style::kSearchElse;
      Row(loop).branch = Style::kSearchMiss;
    } else {
      Row(owner).branch = Style::kSelectionScope;
      Row(miss).branch = Style::kSelectionStore;
    }
    removed[outer.label->value] = count;
    return true;
  }
  bool LoopPair(StmtId parent, const BlockStmt& b, StmtId id, const BlockStmt& block,
                StmtId jump, const std::pmr::vector<StmtId>& source,
                const std::pmr::vector<std::uint32_t>& uses,
                std::pmr::vector<std::uint32_t>& removed) {
    if (!b.label || b.child_count < 2 || block.child_count < 2 || !Simple(id) ||
        removed[b.label->value] || facts[parent.value].writes_outer_match ||
        !facts[parent.value].plain_scope || !facts[id.value].plain_scope ||
        !tree.native_capture_slots.empty()) return false;
    const auto last = At(block,block.child_count-1);
    const auto* leave = Get<BreakStmt>(last);
    const auto loop = At(block,0);
    if (!leave || !leave->label || !Loop(loop) || !ExitTo(jump,id)) return false;
    const auto key = b.label->value;
    const bool same = leave->target == parent;
    if (!same) {
      if (!protected_transfers || uses[key] != 1) return false;
      // The miss may jump through one more label. It has the same
      // successor only when the entire search is that label's last item.
      const auto* outer = Get<BlockStmt>(leave->target);
      if (!outer || !outer->label || !outer->child_count || !Simple(leave->target) ||
          facts[parent.value].parent != leave->target ||
          At(*outer,outer->child_count-1) != parent || removed[leave->label->value] ||
          uses[leave->label->value] != 1) return false;
    }
    if (!ExitTo(last,leave->target) || !LocalLoop(jump,loop,LoopTransfer::kRecordMatch)) return false;
    // One alternative hit already has its result. It bypasses exactly
    // the same continuation as exhaustion, so leave the flag false.
    // A miss body would incorrectly execute on this path.
    const auto miss_edges = same ? 1U : 0U;
    if (uses[key] != miss_edges) {
      const auto other = source[key];
      if (!protected_transfers || block.child_count != 2 || uses[key] != miss_edges + 1 ||
          other == tree.body || other == last || !ExitTo(other,parent) ||
          !LocalLoop(other,loop,LoopTransfer::kRecordMatch)) return false;
      Row(other).branch = Style::kLoopExit;
      ++removed[key];
    }
    // Plans are selected outermost first. Do not introduce a nested
    // matched binding between this write and its lexical owner.
    for (auto p = facts[jump.value].parent; p != loop; p = facts[p.value].parent)
      facts[p.value].writes_outer_match = true;
    out.match_binding = true;
    Row(parent).branch = Style::kMatchScope;
    // Keep projected declarations braced. Otherwise the two mutually
    // exclusive suffixes can share a single test of the outcome.
    const bool miss = block.child_count > 2;
    const bool paired = miss && !facts[id.value].projected_declaration;
    Row(id).branch = paired ? Style::kSearchElse : Style::kMatchBody;
    if (miss) Row(loop).branch = paired ? Style::kSearchMiss : Style::kMatchLoop;
    Row(jump).branch = Style::kMatchBreak;
    Row(last).omit_break = true;
    ++removed[block.label->value];
    ++removed[leave->label->value];
    return true;
  }
  struct DecisionJoin {
    StmtId owner;
    std::optional<StmtId> guarded;
    std::span<const StmtId> guards;
  };
  // Grow the common decision from one known exit. At each level only
  // inspect the opposite subtree, so a deep else-if ladder is linear.
  // Each arm keeps its prefix and scope. Only terminal transfers can
  // disappear. The caller separately proves the suffix can move.
  std::optional<DecisionJoin> FindJoin(StmtId target, StmtId source, std::uint32_t count,
                                       std::pmr::vector<StmtId>& edges) const {
    if (count < 2 || source == tree.body || !ExitTo(source,target)) return {};
    const auto tail = [&](StmtId arm) -> std::optional<StmtId> {
      const auto* list = Get<BlockStmt>(arm);
      if (!list || list->label || !list->child_count || !Simple(arm)) return {};
      return At(*list,list->child_count-1);
    };
    edges.clear();
    edges.push_back(source);
    auto owner = source;
    std::optional<StmtId> guarded;
    // Adjacent guards skip the final decision on the first hit. Keep
    // their lexical order even when the selected reference is in the
    // middle of the run or inside the decision itself.
    const auto guard_edge = [&](StmtId id) -> std::optional<StmtId> {
      const auto* guard = Get<IfStmt>(id);
      if (!guard || guard->alternate || !Simple(id)) return {};
      const auto* body = Get<BlockStmt>(guard->consequent);
      if (!body || body->child_count != 1 || !facts[guard->consequent.value].plain_scope)
        return {};
      const auto edge = tail(guard->consequent);
      if (!edge || !ExitTo(*edge,target)) return {};
      return edge;
    };
    const auto preceding = [&](const BlockStmt& list) -> std::span<const StmtId> {
      if (list.child_count < 2) return {};
      const auto end = list.child_count-1;
      auto first = end;
      while (first && guard_edge(At(list,first-1))) --first;
      return std::span<const StmtId>(tree.children).subspan(list.first_child+first,end-first);
    };
    std::span<const StmtId> guards;
    while (edges.size() < count) {
      const auto arm = facts[owner.value].parent;
      const auto* list = Get<BlockStmt>(arm);
      if (owner != source && list && list->child_count >= 2 &&
          At(*list,list->child_count-1) == owner) {
        guards = preceding(*list);
        if (!guards.empty()) {
          if (edges.size()+guards.size() != count) return {};
          guarded = owner;
          owner = guards.front();
          for (auto guard : guards) edges.push_back(GuardEdge(guard));
          break;
        }
      }
      if (tail(arm) != owner) return {};
      owner = facts[arm.value].parent;
      const auto* branch = Get<IfStmt>(owner);
      const auto* container = Get<BlockStmt>(facts[owner.value].parent);
      if (!branch || !Simple(owner) || !container) return {};
      std::optional<StmtId> sibling;
      if (branch->alternate) {
        sibling = tail(arm == branch->consequent ? *branch->alternate : branch->consequent);
      } else {
        // The reference chosen by the transfer walk may itself be the
        // guard. Recognize the same sequence independently of walk order.
        if (edges.size() != 1 || guard_edge(owner) != source) return {};
        guards = preceding(*container);
        if (std::ranges::find(guards,owner) == guards.end()) return {};
        for (auto guard : guards)
          if (guard != owner) edges.push_back(GuardEdge(guard));
        owner = guards.front();
        guarded = At(*container,container->child_count-1);
        const auto* decision = Get<IfStmt>(*guarded);
        if (!decision || !decision->alternate) return {};
        sibling = guarded;
      }
      if (!sibling) return {};
      auto cursor = edges.size();
      edges.push_back(*sibling);
      // Only the completed prefix counts as references to the join.
      // A return or throw in the pending frontier stays abrupt and never
      // executes the shared suffix. Drop it from the worklist, not the tree.
      while (cursor < edges.size()) {
        const auto item = edges[cursor];
        if (ExitTo(item,target)) {
          if (++cursor > count) return {};
          continue;
        }
        if (Simple(item) && (Get<ReturnStmt>(item) || Get<ThrowStmt>(item))) {
          edges[cursor] = edges.back();
          edges.pop_back();
          continue;
        }
        const auto* nested = Get<IfStmt>(item);
        if (!nested || !nested->alternate || !Simple(item)) return {};
        const auto yes = tail(nested->consequent);
        const auto no = tail(*nested->alternate);
        if (!yes || !no) return {};
        edges[cursor] = *yes;
        edges.push_back(*no);
      }
      if (guarded && edges.size() != count) return {};
    }
    return DecisionJoin{owner,guarded,guards};
  }
  void CommitJoin(DecisionJoin join, const std::pmr::vector<StmtId>& edges) {
    const auto [owner,guarded,guards] = join;
    if (guarded) {
      // The head owns the suffix link. The elided arms carry the
      // short-circuit chain, ending at the original decision.
      auto next = *guarded;
      Row(next).branch = Style::kMoved;
      for (auto i = guards.size(); i; --i) {
        const auto guard = guards[i-1];
        auto& row = Row(guard);
        row.join_next = next != *guarded;
        row.join_previous = guard != owner;
        if (row.join_previous) row.branch = Style::kMoved;
        Link(Get<IfStmt>(guard)->consequent,next);
        next = guard;
      }
    }
    // Every interior decision now falls through. Keep later passes
    // from treating its pre-rewrite closed completion as a new exit.
    // Stop at an already marked path so each arm is visited only once.
    for (const auto edge : edges) {
      Row(edge).omit_break = true;
      auto decision = facts[facts[edge.value].parent.value].parent;
      while (decision != owner && Row(decision).branch != Style::kMoved &&
             Row(decision).branch != Style::kJoinedDecision) {
        Row(decision).branch = Style::kJoinedDecision;
        decision = facts[facts[decision.value].parent.value].parent;
      }
    }
  }
  // Consecutive single-jump guards form a short-circuit disjunction.
  // Borrow their original list order, irrespective of transfer walk order.
  // The last arm is the only one that will own the moved continuation.
  std::span<const StmtId> SharedGuards(StmtId target, StmtId edge, unsigned count) const {
    if (count < 2 || edge == tree.body || !ExitTo(edge,target)) return {};
    const auto arm = facts[edge.value].parent;
    const auto test = facts[arm.value].parent;
    const auto* head = Get<IfStmt>(test);
    if (!head || head->alternate || head->consequent != arm || !Simple(test)) return {};
    const auto owner = facts[test.value].parent;
    const auto* list = Get<BlockStmt>(owner);
    if (!list || list->child_count < count || !Simple(owner)) return {};
    unsigned first = 0;
    for (; first < list->child_count; ++first) {
      const auto guard = At(*list,first);
      const auto* branch = Get<IfStmt>(guard);
      if (!branch || branch->alternate) continue;
      const auto* body = Get<BlockStmt>(branch->consequent);
      if (body && body->child_count == 1 && ExitTo(At(*body,0),target)) break;
    }
    if (list->child_count-first < count) return {};
    const auto guards = std::span<const StmtId>(tree.children).subspan(list->first_child+first,count);
    for (auto guard : guards) {
      const auto* branch = Get<IfStmt>(guard);
      if (!branch || branch->alternate || !Simple(guard) || !OnlyExit(branch->consequent,target) ||
          Get<BlockStmt>(branch->consequent)->child_count != 1) return {};
    }
    return guards;
  }
  StmtId GuardEdge(StmtId guard) const {
    return At(*Get<BlockStmt>(Get<IfStmt>(guard)->consequent),0);
  }
  void CommitSharedGuards(std::span<const StmtId> guards) {
    for (auto guard : guards) {
      auto& row = Row(guard);
      row.branch = Style::kSharedCondition;
      row.join_previous = guard != guards.front();
      row.join_next = guard != guards.back();
      if (row.join_next) Row(GuardEdge(guard)).omit_break = true;
    }
  }
  bool GuardAlternatives(StmtId parent, const BlockStmt& b, StmtId target, const BlockStmt& block,
                         std::span<const StmtId> guards,
                         const std::pmr::vector<std::uint32_t>& uses,
                         std::pmr::vector<std::uint32_t>& removed) {
    // Disjunction already owns the case with no visible miss action.
    if (guards.size()+1 >= block.child_count || guards.front() != At(block,0) || !Simple(target) ||
        uses[b.label->value] != 1 || removed[b.label->value] || !facts[target.value].plain_scope ||
        !ExitTo(At(block,block.child_count-1),parent)) return false;
    // Neither suffix can introduce a declaration visible to the other.
    for (std::size_t i=guards.size(); i+1<block.child_count; ++i) {
      const auto action = At(block,static_cast<unsigned>(i));
      if (!Simple(action) || !LocalDeclaration(action)) return false;
    }
    for (unsigned i=1; i<b.child_count; ++i)
      if (!Simple(At(b,i)) || !LocalDeclaration(At(b,i))) return false;
    Row(target).branch = Style::kChoiceElse;
    for (auto guard : guards) {
      auto& row = Row(guard);
      row.branch = Style::kDisjunct;
      row.join_previous = guard != guards.front();
      row.join_next = guard != guards.back();
      Row(GuardEdge(guard)).omit_break = true;
    }
    Row(At(block,block.child_count-1)).omit_break = true;
    removed[block.label->value] = uses[block.label->value];
    ++removed[b.label->value];
    return true;
  }
  void JoinArms(StmtId parent, const BlockStmt& b, StmtId target, const BlockStmt& block,
                StmtId source, std::pmr::vector<std::uint32_t>& uses,
                std::pmr::vector<std::uint32_t>& removed, std::pmr::vector<StmtId>& edges) {
    if (!b.label || b.child_count < 2 || !facts[parent.value].plain_scope) return;
    const auto count = uses[block.label->value];
    const auto join = FindJoin(target,source,count,edges);
    if (!join) {
      const auto guards = SharedGuards(target,source,count);
      if (guards.empty() || GuardAlternatives(parent,b,target,block,guards,uses,removed)) return;
      Relocate(parent,b,target,block,GuardEdge(guards.back()),uses,removed,guards);
      return;
    }
    const auto owner = join->owner;
    Relocate(parent,b,target,block,owner,uses,removed);
    auto& style = Row(owner).branch;
    if (style != Style::kRelocate && style != Style::kRelocateJoin) return;
    style = style == Style::kRelocate ? Style::kJoinedArms : Style::kJoinedArmsExit;
    CommitJoin(*join,edges);
    removed[block.label->value] = count;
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
             std::pmr::vector<StmtId>& source, IncomingExits& incoming) {
    if (uses.empty()) return;
    for (auto id : transfers) {
      const auto* jump = Get<BreakStmt>(id);
      if (!jump || !jump->label) continue;
      const auto key = jump->label->value;
      auto& site = source.at(key);
      // For a search with two miss edges, retain the in-loop edge. The
      // direct transfer after the loop is already available from its list.
      if (uses[key] == 2 && site != tree.body &&
          facts[facts[id.value].parent.value].parent == jump->target) continue;
      site = id;
    }
    for (auto parent : order) {
      const auto* b = Get<BlockStmt>(parent);
      if (!b || !b->child_count || !Simple(parent)) continue;
      // A match scope can retain a straight-line prefix before its loop.
      // Relocation and dispatch, in contrast, own child zero and may not
      // bypass a prefix (e.g. a lock acquired before the search).
      unsigned pos = 0;
      if (b->label && b->child_count >= 3 && !removed[b->label->value]) {
        while (pos+2 < b->child_count) {
          const auto prefix = At(*b,pos);
          if (!Simple(prefix) || (!Get<ExpressionStmt>(prefix) && !Get<DebuggerStmt>(prefix))) break;
          ++pos;
        }
      }
      const auto id = At(*b,pos);
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || block->label->value >= uses.size()) continue;
      const auto label = block->label->value;
      if (removed[label]) continue;
      if (pos) {
        if (uses[label] == 1 && source[label] != tree.body)
          LoopPair(parent,*b,id,*block,source[label],source,uses,removed);
        continue;
      }
      if (SharedSearchReturn(id,*block,source,uses,removed,tests,incoming) ||
          SharedSearchResult(parent,*b,id,source,uses,removed,tests,incoming)) continue;
      if (uses[label] >= 2) JoinArms(parent,*b,id,*block,source[label],uses,removed,tests);
      if (uses[label] > 1 && !removed[label]) Match(parent,*b,id,*block,uses,removed,tests);
      if (uses[label] == 1 && source[label] != tree.body &&
          !LoopPair(parent,*b,id,*block,source[label],source,uses,removed))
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
      if (LocalLoop(id,At(*b,b->child_count-1),LoopTransfer::kBreak)) {
        Row(id).branch = Style::kLoopExit;
        ++removed[jump->label->value];
      }
    }
  }
  // Equivalence of normal successors is a property of the selected
  // layout. A detached suffix completes at its insertion site. A guard
  // with an inverted terminal tail continues after the original list.
  // Retain a unique boundary at each effect, competing owner or cleanup.
  StmtId TailParent(StmtId item, std::span<const StmtId> sites) {
    if (item == tree.body) return item;
    const auto parent = facts[item.value].parent;
    if (!Clear(parent)) return item;
    const auto style = Row(parent).branch;
    if (const auto* block = Get<BlockStmt>(parent)) {
      if (style == Style::kDetached) {
        if (item == At(*block,0)) return parent;
        if (!block->label || item != At(*block,block->child_count-1)) return item;
        const auto site = sites[block->label->value];
        return site == tree.body ? item : site;
      }
      if (!Simple(parent) && style != Style::kFlat && style != Style::kExitTail) return item;
      // GuardTransfer owns every following sibling. The miss path of
      // its enclosing list now continues after the whole original list.
      if (Row(item).branch == Style::kExitTail) return parent;
      if (Row(item).branch == Style::kGuardTail && out.continuation[item.value] == parent)
        return parent;
      // Classify the projected tail once per queried list. Its last
      // visible child and the omitted entries after it share an end.
      if (!facts[parent.value].tail_scanned) {
        facts[parent.value].tail_scanned = true;
        for (auto i = block->child_count; i; --i) {
          const auto sibling = At(*block,i-1);
          facts[sibling.value].at_tail = true;
          if (Row(sibling).branch == Style::kMoved ||
              (Row(sibling).omit_break && Simple(sibling)) ||
              (Hidden(sibling) && BoundaryOnlyExpression(tree,bindings,nullish,loops,sibling))) continue;
          break;
        }
      }
      if (facts[item.value].at_tail) return parent;
    } else if (const auto* test = Get<IfStmt>(parent)) {
      if (Simple(parent) || style == Style::kRelocatedElseIf ||
          (style == Style::kEndThen && test->alternate == item) ||
          (style == Style::kEndElse && test->consequent == item) ||
          (style == Style::kDropElse && test->consequent == item) ||
          (style == Style::kInvert && test->alternate == item) ||
          (style == Style::kGuardTail && test->consequent == item)) return parent;
    } else if (const auto* protect = Get<TryStmt>(parent);
               protect && !protect->finalizer && Simple(parent) && protected_transfers) {
      return parent;
    }
    return item;
  }

  // A single moved decision has no prefix, implicit join or trailing
  // action. Before guard layout its wrapper is plain, after lifting flat.
  bool DecisionSuffix(StmtId arm) const {
    const auto* list = Get<BlockStmt>(arm);
    if (!list || list->label || list->child_count != 1 || !facts[arm.value].plain_scope ||
        !Clear(arm)) return false;
    const auto site = At(*list,0);
    if (Row(site).branch != Style::kRelocate || !Clear(site)) return false;
    const auto target = out.continuation[site.value];
    const auto* suffix = Get<BlockStmt>(target);
    if (!suffix || suffix->child_count != 2 || Row(target).branch != Style::kDetached ||
        facts[target.value].suffix_completion != Style::kKeep) return false;
    const auto decision = At(*suffix,1);
    const auto* branch = Get<IfStmt>(decision);
    return branch && branch->alternate && Simple(decision);
  }

  // An abrupt guard may have lifted a single following decision out of
  // its else arm. Restore that arm only if it is still a single decision
  // at its insertion point. This keeps the chain flat and never moves an
  // intervening effect or declaration into the alternative.
  bool RestoreDecision(StmtId arm, StmtId owner) {
    if (!protected_transfers || !AbruptArm(owner,arm) || !Clear(owner) ||
        Row(owner).join_previous || Row(owner).join_next || !Simple(arm)) return false;
    const auto& test = *Get<IfStmt>(owner);
    const bool inverse = test.consequent != arm;
    const auto other = inverse ? test.consequent : *test.alternate;
    if (Row(other).branch != Style::kFlat || !DecisionSuffix(other)) return false;
    Row(other).branch = Style::kKeep;
    Row(owner).branch = Style::kRelocatedElseIf;
    Row(owner).exit_in_alternate = inverse;
    return true;
  }

  // Reuse the now dead successor and label columns. Resolve the affected
  // owner paths on demand and compress shared suffixes. No second CFG or
  // full statement walk. Refuse a malformed cycle instead of equating it
  // to any normal completion.
  void ProjectedTails(std::pmr::vector<std::uint32_t>& removed,
                      std::pmr::vector<StmtId>& ends, std::pmr::vector<StmtId>& sites,
                      std::pmr::vector<StmtId>& path) {
    if (transfers.empty()) return;
    // NestedGuards temporarily uses the label column as a worklist.
    sites.assign(removed.size(),tree.body);
    for (auto edge : transfers) {
      if (Row(edge).branch != Style::kRelocate) continue;
      const auto target = out.continuation[edge.value];
      const auto* block = Get<BlockStmt>(target);
      if (block && block->label) sites[block->label->value] = edge;
    }
    const auto resolve = [&](StmtId at) -> std::optional<StmtId> {
      path.clear();
      for (;;) {
        // A restored decision links its formerly abrupt arm to a new
        // representative. Follow cached links too, so previously visited
        // predecessors see that union without invalidating the whole map.
        const auto next = facts[at.value].tail_known ? ends[at.value] : TailParent(at,sites);
        if (next == at) break;
        if (facts[at.value].tail_pending) {
          for (auto item : path) facts[item.value].tail_pending = false;
          return {};
        }
        facts[at.value].tail_pending = true;
        path.push_back(at);
        at = next;
      }
      const auto end = at;
      for (auto item : path) {
        ends[item.value] = end;
        facts[item.value].tail_known = true;
        facts[item.value].tail_pending = false;
      }
      return end;
    };
    for (auto edge : transfers) {
      const auto* jump = Get<BreakStmt>(edge);
      if (!jump || !jump->label || Row(edge).omit_break || Row(edge).plain_break) continue;
      const bool synthetic = Row(edge).branch == Style::kRelocateJoin;
      if (!synthetic && !Simple(edge)) continue;
      const auto target = synthetic ? out.continuation[edge.value] : jump->target;
      const auto* label = Get<BlockStmt>(target);
      if (!label || !label->label || (synthetic &&
          facts[target.value].suffix_completion != Style::kDetached)) continue;
      const auto arm = facts[edge.value].parent;
      const auto* body = Get<BlockStmt>(arm);
      const bool single = !synthetic && body && body->child_count == 1;
      const auto owner = facts[arm.value].parent;
      if (!synthetic && !body) continue;
      if (single) {
        const auto* test = Get<IfStmt>(owner);
        if (!test || !test->alternate || !Simple(owner) || body->label ||
            !facts[arm.value].plain_scope) continue;
      }
      const auto end = resolve(edge);
      if (!end || *end == edge) continue;
      const auto destination = resolve(target);
      if (!destination) continue;
      if (destination != end) {
        const auto guard = facts[end->value].parent;
        if (!AbruptArm(guard,*end) || resolve(guard) != destination ||
            !RestoreDecision(*end,guard)) continue;
        ends[end->value] = *destination;
        facts[end->value].tail_known = true;
      }
      if (synthetic) {
        Row(edge).branch = Style::kRelocate;
        facts[target.value].suffix_completion = Style::kKeep;
        ++removed[label->label->value];
        continue;
      }
      if (single)
        Row(owner).branch = Get<IfStmt>(owner)->consequent == arm ? Style::kInvert : Style::kDropElse;
      Row(edge).omit_break = true;
      ++removed[jump->label->value];
    }
  }

  bool ExitTo(StmtId jump, StmtId target) const {
    const auto* edge = Get<BreakStmt>(jump);
    return edge && edge->target == target && edge->label == Get<BlockStmt>(target)->label &&
        Simple(jump) && !Row(jump).omit_break && !Row(jump).plain_break;
  }
  // Proof and retirement must name the same physical edge. A binding
  // boundary still has a printer position but no outgoing completion.
  std::optional<StmtId> CompletionSite(const BlockStmt& list) const {
    const auto end = BeforeBoundaries(list,list.child_count);
    if (!end) return {};
    return At(list,end-1);
  }
  bool OnlyExit(StmtId arm, StmtId target) const {
    const auto* body = Get<BlockStmt>(arm);
    if (!body || body->label || !body->child_count || !Simple(arm) ||
        !facts[arm.value].plain_scope) return false;
    for (unsigned i=0; i+1<body->child_count; ++i)
      if (!BindingBoundary(At(*body,i))) return false;
    return ExitTo(At(*body,body->child_count-1),target);
  }
  // A projected decision can have one executable arm even when the
  // original IfStmt has two blocks. Only use an already proved empty
  // edge. Join ownership and lexical boundaries belong to the caller.
  bool EmptyArm(StmtId id) const {
    const auto* block = std::get_if<BlockStmt>(&tree.statements[id.value].statement);
    if (!block || block->label || bound[block->scope.value] ||
        tree.scopes[block->scope.value].kind != ScopeKind::kBlock ||
        Projected(id,bindings,nullish,loops)) return false;
    for (std::uint32_t i = 0; i < block->child_count; ++i) {
      const auto child = tree.children[block->first_child+i];
      if (!bindings.omitted[child.value] && !out.statements[child.value].omit_continue &&
          !DiscardedInvocationRead(tree,child)) return false;
    }
    return true;
  }
  struct GuardArm {
    StmtId body;
    bool inverted;
  };
  static std::optional<GuardArm> SingleArm(const IfStmt& branch, Style style) {
    if (!branch.alternate) {
      if (style == Style::kKeep) return GuardArm{branch.consequent,false};
    } else {
      if (style == Style::kDropElse) return GuardArm{branch.consequent,false};
      if (style == Style::kInvert) return GuardArm{*branch.alternate,true};
    }
    return {};
  }
  struct Choice {
    Style branch;
    unsigned exits = 1;
    // Physical jump for an action, selected block for a predicate
    // group, decision for a closed partition. Preserve the leaf polarity.
    StmtId site{};
    bool terminal = false;
    bool link = false;
    // Preserve the chosen edge through later style changes on commit.
    bool inverted = false;
    bool restored_completion = false;
    StmtId Arm(const IfStmt& test) const {
      return inverted ? *test.alternate : test.consequent;
    }
  };
  // A conjunction can cross a projected empty edge in either direction.
  // Preserve the physical action site until all exits have been accounted
  // for. The lexical parent links recover the operand path at commit.
  std::optional<GuardArm> ProjectedArm(StmtId id, const IfStmt& test) const {
    const auto style = Row(id).branch;
    if (!test.alternate) return SingleArm(test,style);
    const auto arm = SingleArm(test,style == Style::kFlipChain ? Style::kDropElse : style);
    if (!arm) return {};
    const auto miss = arm->inverted ? test.consequent : *test.alternate;
    const auto* block = Get<BlockStmt>(miss);
    if (!block || !Simple(miss) || !facts[miss.value].plain_scope ||
        tree.capture_scope == block->scope || !EmptyArm(miss) ||
        BeforeBoundaries(*block,block->child_count)) return {};
    return arm;
  }
  std::optional<Choice> JoinedExit(StmtId head, StmtId owner,
                                   std::pmr::vector<StmtId>& predicates, const auto& partition) const {
    auto id = head;
    bool previous = false, extended = false;
    for (;;) {
      const auto* branch = Get<IfStmt>(id);
      const auto& row = Row(id);
      if (!branch || !Clear(id) || row.join_previous != previous) return {};
      const auto action = ProjectedArm(id,*branch);
      if (!action) return {};
      const auto arm = action->body;
      const auto* block = Get<BlockStmt>(arm);
      if (!block || block->label || !Simple(arm) || !block->child_count) return {};
      if (!row.join_next && id != head) {
        if (tree.capture_scope != block->scope && !facts[arm.value].projected_declaration) {
          if (const auto exits = PredicateRegion(arm,owner,predicates))
            return Choice{Style::kGuardGroup,exits,arm};
        }
        const auto site = CompletionSite(*block);
        if (!site) return {};
        if (ExitTo(*site,owner)) {
          if (extended && (!facts[arm.value].plain_scope || tree.capture_scope == block->scope))
            return {};
          return Choice{OnlyExit(arm,owner) ? Style::kNegatedChain : Style::kElseSuffix,1,*site};
        }
        // A projected gate and an already joined gate use the same
        // completion partition. The terminal action remains braced.
        if (!extended || (facts[arm.value].plain_scope && tree.capture_scope != block->scope &&
                          !facts[arm.value].projected_declaration)) {
          if (auto choice = partition(arm,*block,*site)) return choice;
        }
      }
      if (!facts[arm.value].plain_scope || tree.capture_scope == block->scope ||
          facts[arm.value].projected_declaration) return {};
      const auto end = BeforeBoundaries(*block,block->child_count);
      if (!end || BeforeBoundaries(*block,end-1)) return {};
      previous = row.join_next;
      extended |= !previous;
      id = At(*block,end-1);
    }
  }
  void CommitConjunction(StmtId head, const Choice& choice) {
    const bool group = choice.branch == Style::kGuardGroup;
    auto arm = group ? choice.site : facts[choice.site.value].parent;
    bool leaf = true;
    for (;;) {
      const auto id = facts[arm.value].parent;
      auto& row = Row(id);
      row.join_previous = id != head;
      row.join_next = !leaf;
      row.exit_in_alternate = Get<IfStmt>(id)->alternate == arm;
      if (leaf && group) row.branch = Style::kGuardGroup;
      else if (id == head) row.branch = group ? Style::kNegatedChain :
          choice.link ? Style::kElseLink : choice.branch;
      else row.branch = leaf && choice.branch == Style::kNegatedChain ?
          Style::kNegatedChain : Style::kKeep;
      if (id == head) break;
      arm = facts[id.value].parent;
      leaf = false;
    }
    // The partition already owns its individual exits. Its physical
    // tail may be an unrelated break, return or throw and must survive.
    if (choice.branch == Style::kElseSuffix && !choice.terminal)
      Row(choice.site).omit_break = true;
  }
  // Reduce a two-outcome region using the existing statement edges. A hit
  // exits owner; a miss tries the next sibling. Descending into an arm
  // therefore means AND, and continuing to a sibling means OR. The staged
  // blocks double as a worklist; no recursion or duplicated condition nodes.
  unsigned PredicateRegion(StmtId root, StmtId owner,
                           std::pmr::vector<StmtId>& blocks,
                           std::span<const StmtId> roots = {},
                           bool folded_guard = false) const {
    const auto& first = *Get<BlockStmt>(root);
    if (roots.empty() && (first.child_count < 2 || !facts[root.value].plain_scope)) return 0;
    const auto start = blocks.size();
    const auto reject = [&]() { blocks.resize(start); return 0U; };
    blocks.push_back(root);
    unsigned exits = 0;
    for (auto cursor = start; cursor < blocks.size(); ++cursor) {
      const auto& body = *Get<BlockStmt>(blocks[cursor]);
      const auto terms = cursor == start && !roots.empty() ? roots :
          std::span<const StmtId>(tree.children).subspan(body.first_child,body.child_count);
      // Joined operands must be the only visible decision in their
      // wrapper. Source boundaries stay on the cursor and own no edge.
      const bool joined = cursor != start && Row(facts[blocks[cursor].value].parent).join_next;
      bool seen = false;
      for (const auto id : terms) {
        const auto* test = Get<IfStmt>(id);
        if (!test && BindingBoundary(id)) continue;
        if (!test || !Clear(id) || Row(id).join_previous != joined || (joined && seen))
          return reject();
        seen = true;
        const auto style = Row(id).branch;
        // A provisional suffix guard still has its original transfer.
        // Consume it only in an exhaustive terminal candidate for this
        // same owner. Failure leaves the earlier layout untouched.
        if (folded_guard && style == Style::kGuardSuffix && cursor == start &&
            blocks[cursor] == owner && !test->alternate && !Row(id).join_previous &&
            !Row(id).join_next && OnlyExit(test->consequent,owner)) {
          folded_guard = false;
          ++exits;
          continue;
        }
        const auto action = SingleArm(*test,style);
        if (!action) return reject();
        const auto arm = action->body;
        if (OnlyExit(arm,owner)) {
          if (Row(id).join_next) return reject();
          ++exits;
          continue;
        }
        const auto* next = Get<BlockStmt>(arm);
        if (!next || next->label || !next->child_count || !Simple(arm) ||
            !facts[arm.value].plain_scope) return reject();
        blocks.push_back(arm);
      }
      if (!seen) return reject();
    }
    return folded_guard || exits < 2 ? reject() : exits;
  }
  void CommitPredicates(const std::pmr::vector<StmtId>& blocks,
                        std::span<const StmtId> roots = {}) {
    for (auto block : blocks) {
      const auto& body = *Get<BlockStmt>(block);
      const bool terminal = !roots.empty() && block == blocks.front();
      const auto terms = terminal ? roots :
          std::span<const StmtId>(tree.children).subspan(body.first_child,body.child_count);
      bool seen = false;
      for (const auto id : terms) {
        const auto* branch = Get<IfStmt>(id);
        if (!branch) continue;  // Proven binding boundary.
        const auto& test = *branch;
        auto& row = Row(id);
        row.exit_in_alternate = row.branch == Style::kInvert;
        const auto& arm = *Get<BlockStmt>(row.exit_in_alternate ? *test.alternate : test.consequent);
        row.join_previous = seen;
        seen = true;
        row.join_next = terminal && id != terms.back();
        const auto tail = At(arm,arm.child_count-1);
        if (Get<BreakStmt>(tail)) {
          Row(tail).omit_break = true;
          row.branch = terminal ? Style::kTerminalLeaf : Style::kDisjunct;
        } else {
          row.branch = terminal ? Style::kTerminalTerm : Style::kPredicateTerm;
        }
      }
    }
  }
  // A detached list retains child zero at its original site. Its
  // remaining completion is emitted at a transfer inside that child.
  // Accept a direct, still executable abrupt completion only. A moved
  // list with its own continuation belongs to a different proposal.
  std::optional<StmtId> RetainedList(StmtId owner) const {
    const auto* list = Get<BlockStmt>(owner);
    if (!list || list->child_count != 2 || !Clear(owner) ||
        Row(owner).branch != Style::kDetached || !facts[owner.value].plain_scope ||
        facts[owner.value].suffix_completion != Style::kKeep) return {};
    const auto end = At(*list,1);
    if (!Simple(end) || Row(end).omit_continue || bindings.omitted[end.value] ||
        (!Get<ContinueStmt>(end) && !Get<ReturnStmt>(end) && !Get<ThrowStmt>(end))) return {};
    const auto retained = At(*list,0);
    const auto* body = Get<BlockStmt>(retained);
    if (!body || !body->label || !Row(retained).omit_label ||
        !Simple(retained) || !facts[retained.value].plain_scope) return {};
    return retained;
  }
  // Every leaf must either leave the owner or transfer elsewhere.
  // Keep the decisions in their lexical blocks. Stage only their IDs so
  // a failed leaf or an unaccounted incoming edge rolls back the whole proof.
  std::optional<Choice> TerminalChoice(StmtId container, StmtId owner,
                                       std::pmr::vector<StmtId>& tails,
                                       Style output = Style::kElseSuffix) const {
    const auto* block = Get<BlockStmt>(container);
    if (!block || !Simple(container) || !block->child_count ||
        block->label.has_value() != (output == Style::kChoiceElse)) return {};
    const auto site = CompletionSite(*block);
    if (!site || !Get<IfStmt>(*site) || facts[site->value].terminal) return {};
    const auto last = *site;
    const auto start = tails.size();
    tails.push_back(last);
    unsigned exits = 0;
    bool restored = false;
    const auto inspect = [&](StmtId id) {
      const auto& test = *Get<IfStmt>(id);
      const auto& row = Row(id);
      if (!test.alternate || !Clear(id) || row.join_previous || row.join_next ||
          (row.branch != Style::kKeep && row.branch != Style::kEndThen &&
           row.branch != Style::kEndElse && row.branch != Style::kFlipChain)) return false;
      if (OnlyExit(test.consequent,owner) && OnlyExit(*test.alternate,owner)) return false;
      for (auto arm : {test.consequent,*test.alternate}) {
        const auto* body = Get<BlockStmt>(arm);
        if (!body || body->label || !body->child_count) return false;
        // Guards may have flattened the arm lifted after an abrupt
        // sibling. Restore its braces only when the full choice commits.
        const bool lifted = arm == test.consequent ? row.branch == Style::kEndElse :
                                                     row.branch == Style::kEndThen;
        if (!Simple(arm) && !(lifted && Row(arm).branch == Style::kFlat &&
                              facts[arm.value].plain_scope)) return false;
        if (facts[arm.value].terminal && !facts[arm.value].captures_break) continue;
        const auto leaf = CompletionSite(*body);
        if (!leaf) return false;
        const auto end = *leaf;
        if (Get<IfStmt>(end)) {
          tails.push_back(end);
          continue;
        }
        const auto& completion = Row(end);
        if (completion.omit_break || completion.omit_continue) return false;
        // An already restored return, throw or iteration transfer still
        // bypasses this suffix. It has its own owner and is already
        // counted there. Never claim its original break a second time.
        if (Get<BreakStmt>(end) && Clear(end) && !completion.join_previous &&
            !completion.join_next && BypassesJoin(completion.branch)) {
          restored = true;
          continue;
        }
        if (completion.branch == Style::kRelocate && Clear(end) &&
            out.continuation[end.value] == owner) {
          const auto retained = RetainedList(owner);
          const auto* jump = Get<BreakStmt>(end);
          if (!retained || !jump || jump->target != *retained) return false;
          restored = true;
          continue;
        }
        if (!Simple(end)) return false;
        if (const auto* jump = Get<BreakStmt>(end)) {
          if (jump->target == container) return false;
          if (jump->target == owner) {
            if (!ExitTo(end,owner)) return false;
            ++exits;
          }
        } else if (!Get<ReturnStmt>(end) && !Get<ThrowStmt>(end) && !Get<ContinueStmt>(end)) {
          return false;
        }
      }
      return true;
    };
    for (auto i=start; i<tails.size(); ++i) {
      if (inspect(tails[i])) continue;
      tails.resize(start);
      return {};
    }
    if (exits) {
      Choice result{output,exits,last,true};
      result.restored_completion = restored;
      return result;
    }
    tails.resize(start);
    return {};
  }
  void CommitTerminalChoice(StmtId id, StmtId owner) {
    const auto& test = *Get<IfStmt>(id);
    // Reclose a previously lifted else before removing its opposite
    // transfer. A populated arm retains every effect and declaration.
    for (auto arm : {test.consequent,*test.alternate})
      if (Row(arm).branch == Style::kFlat) Row(arm).branch = Style::kKeep;
    const auto layout = Row(id).branch == Style::kFlipChain ? Style::kFlipChain : Style::kKeep;
    Row(id).branch = OnlyExit(test.consequent,owner) ? Style::kInvert :
        OnlyExit(*test.alternate,owner) ? Style::kDropElse : layout;
    for (auto arm : {test.consequent,*test.alternate}) {
      const auto& body = *Get<BlockStmt>(arm);
      const auto end = CompletionSite(body);
      if (end && ExitTo(*end,owner)) Row(*end).omit_break = true;
    }
  }
  // A nested decision may enter the enclosing suffix by leaving its
  // own block, or execute its local effects and then skip that suffix.
  // Every inner edge must belong to the same exit predicate.
  std::optional<Choice> NestedChoice(StmtId id, StmtId owner,
                                     const std::pmr::vector<std::uint32_t>& uses,
                                     std::pmr::vector<StmtId>* tails = nullptr) const {
    const auto* block = Get<BlockStmt>(id);
    if (!block || !block->label || block->child_count < 2 || !Simple(id) ||
        !facts[id.value].plain_scope) return {};
    const auto head = At(*block,0);
    const auto* test = Get<IfStmt>(head);
    const auto& row = Row(head);
    if (!test || !Clear(head) || row.join_previous) return {};
    const auto end = BeforeBoundaries(*block,block->child_count);
    if (end < 2) return {};
    const auto entries = uses[block->label->value];
    // A joined sequence of private hits represents one reaching
    // disjunction. Its last miss tests the opposite edge of the outer
    // continuation. Account for physical transfers, not printed terms.
    if (row.join_next) {
      if (entries < 2 || entries != end-1) return {};
      for (unsigned i = 0; i < entries; ++i) {
        const auto guard = At(*block,i);
        const auto* branch = Get<IfStmt>(guard);
        const auto& step = Row(guard);
        if (!branch || branch->alternate || !Clear(guard) ||
            step.branch != Style::kGuardSuffix || step.exit_in_alternate ||
            step.join_previous != (i != 0) || step.join_next != (i+1 != entries) ||
            !OnlyExit(branch->consequent,id)) return {};
      }
      const auto miss = At(*block,entries);
      const auto* skip = Get<IfStmt>(miss);
      if (!skip || skip->alternate || !Simple(miss) || !OnlyExit(skip->consequent,owner)) return {};
      return Choice{Style::kGuardSuffix};
    }
    if (entries != 1) return {};
    // A child label may already have folded its empty arm into a guard.
    // Keep its original exit polarity when consuming it in a wider choice.
    auto action = SingleArm(*test,row.branch);
    if (row.branch == Style::kGuardSuffix) {
      if (row.exit_in_alternate && !test->alternate) return {};
      action = GuardArm{row.exit_in_alternate ? *test->alternate : test->consequent,row.exit_in_alternate};
    }
    if (!action || !OnlyExit(action->body,id)) return {};
    bool effects = false;
    for (unsigned i=1; i+1<end; ++i) {
      const auto child = At(*block,i);
      if (BindingBoundary(child)) continue;
      if (!Simple(child)) return {};
      effects = true;
    }
    const auto last = At(*block,end-1);
    if (ExitTo(last,owner)) return Choice{effects ? Style::kChoiceElse : Style::kChoiceGate};
    const auto* second = Get<IfStmt>(last);
    if (!second || !Clear(last) || Row(last).join_previous || Row(last).join_next) return {};
    // Guards may already have lifted the other arm after a return.
    // Both original arms are checked below before replacing that layout.
    const auto layout = Row(last).branch;
    if (layout != Style::kKeep && layout != Style::kEndThen &&
        layout != Style::kEndElse && layout != Style::kFlipChain) return {};
    if (!second->alternate) {
      if (effects || test->alternate || !OnlyExit(second->consequent,owner)) return {};
      return Choice{Style::kGuardSuffix};
    }
    if (!tails) return {};
    return TerminalChoice(id, owner, *tails, Style::kChoiceElse);
  }
  // A branch finishing at the end of this very block bypasses precisely
  // the remaining siblings. Keep any prefix effects inside that arm and
  // make the rest its alternative. Only split a lexical scope if the
  // binding projection proves the moved declarations private to the suffix.
  using AlternativeList = std::pmr::vector<std::pair<StmtId, Choice>>;
  struct GuardStep {
    StmtId edge;
    Style style;
    bool join_previous = false;
    bool inverted = false;
  };
  using GuardList = std::pmr::vector<GuardStep>;
  StmtId GuardTest(StmtId edge) const {
    return facts[facts[edge.value].parent.value].parent;
  }

  // Only preceding decisions enclose a sibling on the miss path.
  // An unchanged prefix never acquires the depth of a later guard.
  struct SuffixHeight {
    std::size_t peak = 0;
    void Observe(std::size_t enclosing, std::uint32_t depth) {
      if (enclosing) peak = std::max(peak,enclosing + depth);
    }
  };

  // A flat miss path owns a contiguous suffix of tests and one fallback.
  // No omitted sibling, declaration or cleanup may be crossed by an
  // else link. The final miss must not increase the original height.
  bool FlatMissPath(StmtId parent, const BlockStmt& list, unsigned end,
                    std::size_t count, const auto& accepts) const {
    if (!count || count >= end || !protected_transfers ||
        !facts[parent.value].plain_scope) return false;
    const auto last = At(list,end-1);
    if (!Simple(last) || facts[last.value].depth >= facts[parent.value].depth) return false;
    const auto first = end - 1U - static_cast<unsigned>(count);
    for (unsigned i = 0; i < count; ++i)
      if (!accepts(i, At(list,first+i))) return false;
    return true;
  }
  void Alternatives(const std::pmr::vector<std::uint32_t>& uses,
                    std::pmr::vector<std::uint32_t>& removed,
                    AlternativeList& tests, bool nested) {
    std::pmr::vector<StmtId> tails(order.get_allocator());
    std::pmr::vector<StmtId> pending(order.get_allocator());
    GuardList guards(order.get_allocator());
    std::pmr::vector<StmtId> predicates(order.get_allocator());
    const auto retained_scope = [&](StmtId id, const BlockStmt& block) {
      return nested && block.child_count >= 2 && tree.capture_scope != block.scope &&
          tree.scopes[block.scope.value].kind == ScopeKind::kBlock &&
          (tree.native_capture_slots.empty() || tree.native_capture_slots[id.value].empty());
    };
    for (auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || block->child_count < 2) continue;
      const auto key = block->label->value;
      if (removed[key] >= uses[key]) continue;
      auto list_owner = id;
      if (!Simple(id)) {
        if (!nested) continue;
        const auto retained = RetainedList(id);
        if (!retained) continue;
        // Scan only the original path. The removed label of the inner
        // list and the moved transfer retain their existing ownership.
        list_owner = *retained;
        block = Get<BlockStmt>(list_owner);
        if (block->child_count < 2) continue;
      }
      // Declarations before a choice keep their original scope even if
      // effects precede them. GuardDeclaration checks the moved suffix.
      // Preserve the braces by excluding a leading inline guard below.
      const bool keep_scope = !facts[id.value].plain_scope;
      if (keep_scope && (!retained_scope(id,*block) ||
                         Row(At(*block,0)).branch == Style::kGuardSuffix)) continue;
      tests.clear();
      tails.clear();
      guards.clear();
      predicates.clear();
      std::size_t extra_exits = 0;
      // A closed tail may bypass this owner on every path while earlier
      // guards reach its normal continuation. On a hit the arm now ends
      // normally, so the owner's suffix must belong to the outer miss.
      // Stage both rewrites together, including for an existing && head.
      const auto partition = [&](StmtId arm, const BlockStmt& body, StmtId site)
          -> std::optional<Choice> {
        if (auto choice = TerminalChoice(arm,id,tails)) return choice;
        if (!nested || !protected_transfers || body.child_count < 2 ||
            !facts[site.value].closed || Row(site).omit_break || Row(site).omit_continue)
          return {};
        const auto start = guards.size();
        if (!CollectGuards(arm,&body,id,guards) || guards.size() == start ||
            !ForwardTailClosed(site,pending)) {
          guards.resize(start);
          return {};
        }
        return Choice{Style::kElseSuffix,static_cast<unsigned>(guards.size()-start),site,true};
      };
      const auto collect = [&](StmtId child) {
        if (nested && Get<BlockStmt>(child)) {
          if (auto choice = NestedChoice(child,id,uses,&tails)) {
            tests.emplace_back(child,*choice);
            extra_exits += choice->exits - 1;
          }
          return;
        }
        const auto* branch = Get<IfStmt>(child);
        if (!branch) return;
        const auto& row = Row(child);
        if (nested && row.join_next && !row.join_previous) {
          if (auto choice = JoinedExit(child,id,predicates,partition)) {
            tests.emplace_back(child, *choice);
            extra_exits += choice->exits - 1;
          }
          return;
        }
        // Leave both original edges available to switch recovery until
        // the final proposal. Never consume part of a joined predicate.
        if ((!nested && branch->alternate) || row.join_previous || row.join_next || !Clear(child)) return;
        // Keep the existing flat else-if layout unless this proposal
        // proves the complete set of exits. The flip changes presentation
        // only. An empty original alternate still owns the miss edge.
        const auto style = row.branch == Style::kFlipChain && branch->alternate &&
            EmptyArm(*branch->alternate) ? Style::kDropElse : row.branch;
        const auto action = SingleArm(*branch,style);
        if (!action) return;
        const auto arm = action->body;
        const auto stage = [&](Choice choice) {
          choice.inverted = action->inverted;
          tests.emplace_back(child,choice);
          extra_exits += choice.exits - 1;
        };
        const auto* body = Get<BlockStmt>(arm);
        if (!body || body->label || !Simple(arm) || !body->child_count) return;
        const auto site = CompletionSite(*body);
        if (!site) return;
        if (ExitTo(*site,id)) {
          // A populated arm stays braced at its original position. Local
          // declarations before the exit need not leave their scope.
          if (!facts[arm.value].plain_scope && !retained_scope(arm,*body)) return;
          stage({Style::kKeep,1,*site});
        } else if (facts[arm.value].plain_scope || retained_scope(arm,*body)) {
          // A terminal decision retains its enclosing lexical block.
          // A predicate group removes that block and needs transparency.
          const auto exits = nested && uses[key]-removed[key] >= 2
              ? PredicateRegion(arm,id,predicates) : 0U;
          if (exits) stage({Style::kGuardGroup,exits,arm});
          else if (auto choice = partition(arm,*body,*site)) stage(*choice);
          else if (nested && Get<IfStmt>(*site)) {
            if (auto chain = JoinedExit(child,id,predicates,partition)) stage(*chain);
          }
        }
      };
      // Each list owns a separate miss path. Resolve links while its
      // choices still occupy a contiguous worklist slice. A joined predicate
      // starts at its head but the action and transfer belong to its leaf.
      const auto link_list = [&](StmtId parent, const BlockStmt& list, unsigned end,
                                 std::size_t start) {
        const auto count = tests.size()-start;
        if (!FlatMissPath(parent,list,end,count,[&](unsigned i, StmtId item) {
          const auto& [test, choice] = tests[start+i];
          if (item != test) return false;
          // TerminalChoice already proved every leaf bypasses this
          // miss path. The decision remains inside its original arm,
          // regardless of the number of edges it contributes.
          if (choice.terminal) return choice.branch == Style::kElseSuffix;
          if (choice.exits != 1) return false;
          if (choice.branch == Style::kElseSuffix) return true;
          const auto* branch = Get<IfStmt>(test);
          return branch && choice.branch == Style::kKeep && !OnlyExit(choice.Arm(*branch),id);
        })) return false;
        for (auto i=start; i+1<tests.size(); ++i) tests[i].second.link = true;
        return true;
      };
      // A choice moves a whole suffix into its miss arm. Apply the
      // same scope and completion checks to the owner and to its arms.
      // A previously folded guard can stay there if its original edge
      // bypasses exactly this suffix. Its exit is already in removed.
      SuffixHeight moved_suffix;
      std::size_t retained_guards = 0;
      const auto scan = [&](const BlockStmt& list, unsigned first, unsigned end,
                            bool owner) {
        const auto start = tests.size();
        for (unsigned i=first; i<end; ++i) {
          const auto child = At(list,i);
          const auto style = Row(child).branch;
          const bool moved = tests.size() != start;
          if (owner && moved)
            moved_suffix.Observe(tests.size()-start + retained_guards,facts[child.value].depth);
          // A restored completion leaves the original decision in
          // place. Moving an equally deep suffix into its miss arm
          // would add nesting without shortening the existing path.
          if (moved && tests.back().second.restored_completion &&
              facts[child.value].depth >= facts[tests.back().first.value].depth) return false;
          if (style == Style::kExitTail || style == Style::kGuardTail ||
              style == Style::kMatchLoop || style == Style::kMatchBody ||
              style == Style::kSearchMiss || style == Style::kSearchElse ||
              style == Style::kCaseTail || (moved && !GuardDeclaration(child,list.scope)))
            return false;
          if (style == Style::kGuardSuffix) {
            if (owner && !nested) return false;
            if (moved) {
              const auto* guard = Get<IfStmt>(child);
              if (!owner || tree.capture_scope == list.scope || !guard ||
                  guard->alternate || !Clear(child) ||
                  Row(child).join_next || Row(child).join_previous || i+1 == end ||
                  !OnlyExit(guard->consequent,id)) return false;
              ++retained_guards;
              continue;
            }
          }
          if (i+1 < end) collect(child);
        }
        return true;
      };
      bool safe = scan(*block,0,block->child_count,true);
      const auto owner_choices = tests.size();
      const bool ladder = safe && link_list(list_owner,*block,block->child_count,0);
      // A choice ending in a direct exit bypasses the owner's suffix.
      // Earlier exits in that same arm therefore skip only its local tail.
      // Use the pending choices as a worklist and commit all levels together.
      bool linked_children = true;
      const auto scan_local = [&](StmtId arm, const BlockStmt& inner, unsigned first,
                                  unsigned end) {
        const auto before = tests.size();
        safe = scan(inner,first,end,false);
        if (safe && tests.size() > before && !link_list(arm,inner,end,before))
          linked_children = false;
      };
      // A closed decision owns its last edges, not the choices preceding
      // it. Visit each lexical list once, at its final decision or abrupt
      // leaf. A newly discovered choice may itself add closed decisions.
      std::size_t pos = 0, region = 0;
      while (safe && tests.size()+extra_exits+removed[key]<uses[key]) {
        if (pos == tests.size()) {
          if (!nested || region == tails.size()) break;
          const auto tail = tails[region++];
          const auto& branch = *Get<IfStmt>(tail);
          for (auto arm : {facts[tail.value].parent,branch.consequent,*branch.alternate}) {
            if (!safe || tests.size()+extra_exits+removed[key]>=uses[key]) break;
            const auto* body = Get<BlockStmt>(arm);
            if (!body || body->label || body->child_count < 2 || !Simple(arm) ||
                (!facts[arm.value].plain_scope && !retained_scope(arm,*body))) continue;
            auto end = BeforeBoundaries(*body,body->child_count);
            if (!end) continue;
            const auto last = At(*body,end-1);
            if (last != tail) {
              // A nested terminal decision owns its own list. Other
              // completions stay in the miss path unless already retired.
              if (Get<IfStmt>(last) || !Simple(last) || Row(last).omit_break ||
                  Row(last).omit_continue) continue;
              if (ExitTo(last,id)) --end;
              else if (!Get<ReturnStmt>(last) && !Get<ThrowStmt>(last) &&
                       !Get<ContinueStmt>(last) && !Get<BreakStmt>(last)) continue;
            }
            if (end > 1) scan_local(arm,*body,0,end);
          }
          continue;
        }
        const auto [test,choice] = tests[pos++];
        auto arm = test;
        unsigned first = 1;  // The labelled choice already owns its predicate.
        if (choice.branch == Style::kKeep && nested) {
          const auto& branch = *Get<IfStmt>(test);
          arm = choice.Arm(branch);
          first = 0;
        } else if (choice.branch == Style::kElseSuffix && !choice.terminal && nested) {
          // JoinedExit proved every intermediate wrapper transparent.
          // The last true edge owns the entire action, including any
          // local choices that bypass its tail to the same continuation.
          arm = facts[choice.site.value].parent;
          first = 0;
        } else if (choice.branch != Style::kChoiceElse) continue;
        const auto& inner = *Get<BlockStmt>(arm);
        auto end = BeforeBoundaries(inner,inner.child_count);
        if (end <= first || !ExitTo(At(inner,end-1),id)) continue;
        --end;
        while (end>first && Hidden(At(inner,end-1))) --end;
        scan_local(arm,inner,first,end);
        // if (P) { try {...} catch { if (Q) { act(); break L; }
        // throw error; } break L; } fallback();
        // The protected path and the unconditional break must commit
        // together. No handler is moved over the fallback or its effects.
        if (safe && nested && protected_transfers && end > first &&
            tests.size()+extra_exits+removed[key] < uses[key]) {
          const auto tail = At(inner,end-1);
          if (Get<TryStmt>(tail) || Get<BlockStmt>(tail) || Get<IfStmt>(tail)) {
            const auto old = guards.size();
            CollectTailGuards(tail,id,pending,guards);
            extra_exits += guards.size()-old;
          }
        }
      }
      if (!safe || tests.empty() || tests.size() + extra_exits + removed[key] != uses[key]) continue;
      // Count edges for ownership, lists for layout. Local choices must
      // also form flat lists. Separate protected guards have no such proof.
      const bool flat = guards.empty() && linked_children && ladder && tests.size() > 1;
      // Local choices in nested arms may overlap the owner's changes.
      // Retain the conservative estimate until those costs are composed.
      const auto height = guards.empty() && tests.size() == owner_choices && list_owner == id
          ? moved_suffix.peak : tests.size() + retained_guards + facts[id.value].depth;
      if (!flat && height > 10) continue;
      if (keep_scope && tests.front().first == At(*block,0)) {
        const auto& [head,choice] = tests.front();
        if (choice.branch == Style::kGuardSuffix) continue;
        if (choice.branch == Style::kKeep) {
          const auto& branch = *Get<IfStmt>(head);
          if (OnlyExit(choice.Arm(branch),id)) continue;
        }
      }
      CommitGuards(guards);
      CommitPredicates(predicates);
      for (auto tail : tails) CommitTerminalChoice(tail,id);
      for (auto [test,choice] : tests) {
        if (const auto* inner = Get<BlockStmt>(test)) {
          const auto head = At(*inner,0);
          const auto style = choice.branch;
          const auto end = BeforeBoundaries(*inner,inner->child_count);
          const auto last = At(*inner,end-1);
          Row(test).branch = style;
          removed[inner->label->value] = uses[inner->label->value];
          if (style == Style::kGuardSuffix) {
            // The suffix runs when P takes the inner exit, or when P and Q
            // both fall through. Short circuiting keeps the order P || !Q.
            for (unsigned i = 0; i+1 < end; ++i) {
              const auto guard = At(*inner,i);
              if (Hidden(guard)) continue;
              auto& term = Row(guard);
              term.branch = Style::kDisjunct;
              term.join_previous = guard != head;
              term.join_next = false;
            }
            auto& second = Row(last);
            second.branch = Style::kNegatedDisjunct;
            second.join_previous = true;
            continue;
          }
          SetChoicePredicate(head,style);
          if (Get<BreakStmt>(last)) Row(last).omit_break = true;
          continue;
        }
        const auto& branch = *Get<IfStmt>(test);
        auto& row = Row(test);
        row.exit_in_alternate = choice.inverted;
        if (choice.branch == Style::kGuardGroup || choice.branch == Style::kElseSuffix ||
            choice.branch == Style::kNegatedChain) {
          CommitConjunction(test,choice);
          continue;
        }
        const auto arm = choice.Arm(branch);
        if (OnlyExit(arm,id)) row.branch = Style::kGuardSuffix;
        else {
          row.branch = choice.link ? Style::kElseLink : Style::kElseSuffix;
          Row(choice.site).omit_break = true;
        }
      }
      removed[key] = uses[key];
    }
  }

  // A conditional search may never start. Keep the condition outside the
  // loop and test the outcome only after both paths have rejoined.
  std::optional<StmtId> SearchLoop(StmtId head) const {
    if (Loop(head)) return head;
    const auto* gate = Get<IfStmt>(head);
    if (!gate || gate->alternate || !Simple(head) || !protected_transfers) return {};
    const auto* arm = Get<BlockStmt>(gate->consequent);
    if (!arm || arm->label || arm->child_count != 1 || !Simple(gate->consequent)) return {};
    const auto loop = At(*arm,0);
    if (!Loop(loop)) return {};
    return loop;
  }

  std::optional<StmtId> EnumerationBody(StmtId loop) const {
    if (const auto* of = Get<ForOfStmt>(loop)) return of->body;
    if (const auto* in = Get<ForInStmt>(loop)) return in->body;
    return {};
  }

  // Adjacent tests for the same hit can keep just the last match write
  // and break. Only plain enumerator bodies use the normal list printer;
  // a projected while/for can consume its header separately.
  template<class Outcome>
  std::size_t SearchTestPairs(StmtId loop, const Outcome& outcome, bool commit) {
    const auto enumeration = EnumerationBody(loop);
    if (!enumeration) return 0;
    const auto body = *enumeration;
    const auto* list = Get<BlockStmt>(body);
    if (!list || list->label || !Simple(body)) return 0;
    std::size_t pairs = 0;
    std::optional<StmtId> prior;
    StmtId previous{};
    for (unsigned i=0; i<list->child_count; ++i) {
      const auto id = At(*list,i);
      const auto* test = Get<IfStmt>(id);
      const auto* arm = test ? Get<BlockStmt>(test->consequent) : nullptr;
      if (!test || test->alternate || !Simple(id) || !arm || arm->child_count != 1 ||
          arm->label || !Simple(test->consequent) || !facts[test->consequent.value].plain_scope) {
        prior.reset();
        continue;
      }
      const auto current = outcome(At(*arm,0));
      if (current && current == prior) {
        ++pairs;
        if (commit) {
          Row(previous).branch = Row(id).branch = Style::kSharedCondition;
          Row(previous).join_next = true;
          Row(id).join_previous = true;
        }
      }
      previous = id;
      prior = current;
    }
    return pairs;
  }

  // A search loop with explicit success transfers and a fallback after
  // exhaustion needs one outcome, regardless of how many arms succeed.
  // All paths must agree on the destination, even across sibling loops.
  void SearchLoops(const std::pmr::vector<std::uint32_t>& uses,
                   std::pmr::vector<std::uint32_t>& removed,
                   std::pmr::vector<StmtId>& source, IncomingExits& incoming) {
    if (!tree.native_capture_slots.empty() || transfers.empty()) return;
    // Reuse the label slots and the original incoming-edge index. Visit
    // each destination once, in the order of its final source occurrence.
    source.resize(uses.size());
    for (auto edge : transfers) source[Get<BreakStmt>(edge)->label->value] = edge;
    for (auto jump : transfers) {
      const auto* br = Get<BreakStmt>(jump);
      const auto key = br->label->value;
      if (source[key] != jump || removed[key] || !uses[key]) continue;
      const auto id = br->target;
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || !Simple(id) || !facts[id.value].plain_scope ||
          facts[id.value].writes_outer_match || block->child_count < 2) continue;
      const auto head = At(*block,0);
      const auto loop = SearchLoop(head);
      if (!loop || (Get<LoopStmt>(*loop) && !protected_transfers)) continue;
      const auto edges = HitEdges(key,source,uses,incoming);
      const auto leaf = SearchLeaf(id,*loop,edges,uses[key]);
      if (!leaf) continue;
      // Multiple hits may bypass an explicit miss transfer. In that
      // layout the enclosing block owns the shared success continuation.
      const auto end = At(*block,block->child_count-1);
      const auto parent = facts[id.value].parent;
      const auto* outer = Get<BlockStmt>(parent);
      const bool paired = outer && outer->label && outer->child_count >= 2 &&
          At(*outer,0) == id && Simple(parent) && facts[parent.value].plain_scope &&
          !facts[parent.value].writes_outer_match && uses[outer->label->value] == 1 &&
          !removed[outer->label->value] && ExitTo(end,parent);
      bool safe = true, fallback = false;
      for (unsigned i=1; i<block->child_count; ++i) {
        if (paired && i+1 == block->child_count) break;
        const auto child = At(*block,i);
        if (Hidden(child) || (Get<BreakStmt>(child) && Row(child).omit_break)) continue;
        // Preserve a terminal miss in place. A hit must finish closing
        // its iterator before the original success continuation executes.
        const bool terminal = i+1 == block->child_count &&
            (Get<ReturnStmt>(child) || Get<ThrowStmt>(child));
        if ((!terminal && !Get<ExpressionStmt>(child)) || !Simple(child)) { safe=false; break; }
        fallback = true;
      }
      if (!safe || (!fallback && !paired)) continue;
      if (edges.size() > 1) {
        SearchTestPairs(*leaf,[&](StmtId edge) -> std::optional<StmtId> {
          if (ExitTo(edge,id)) return id;
          return {};
        },true);
      }
      for (auto edge : edges) {
        PublishSearchPath(edge,*loop,false);
        Row(edge).branch = Style::kMatchBreak;
      }
      out.match_binding = true;
      if (paired) {
        Row(parent).branch = Style::kMatchScope;
        Row(id).branch = fallback ? Style::kSearchElse : Style::kMatchBody;
        Row(end).omit_break = true;
        ++removed[outer->label->value];
      } else {
        Row(id).branch = Style::kMatchScope;
      }
      if (fallback) Row(head).branch = paired ? Style::kSearchMiss : Style::kMatchLoop;
      removed[key] = uses[key];
    }
  }
  // A declaration-free entry can also be printed as a program or a
  // field initializer. Only copy a return into unambiguous callables.
  bool CallableReturn() const {
    if (!tree.parameters.empty()) return true;
    if (tree.callable == CallableKind::kMethod) return false;
    return !tree.captures.empty() || (tree.callable != CallableKind::kFunction &&
                                      tree.callable != CallableKind::kAsyncFunction);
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
    if (!OriginalOperand(expr)) return Style::kKeep;
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[expr.value].expression);
    if (!literal) return Style::kKeep;
    if (const auto* value = std::get_if<BooleanLiteral>(literal))
      return value->value ? Style::kReturnTrue : Style::kReturnFalse;
    if (std::holds_alternative<NullLiteral>(*literal)) return Style::kReturnNull;
    if (!CallableReturn() || !ElidedUndefinedReturn(tree, end) || tree.ark_async_generator_return)
      return Style::kKeep;
    return Style::kReturn;
  }
  // The transfer walk visits later siblings first. A break immediately
  // following a label can already be a proven literal return to an outer
  // continuation. Pass that fact inward without following the chain again.
  // Never forward a local read, a moved expression or a suppressed edge.
  Style SuccessorReturn(StmtId end) const {
    const auto style = Row(end).branch;
    if (style == Style::kKeep) return ReturnStyle(end);
    if ((style == Style::kReturnTrue || style == Style::kReturnFalse ||
         style == Style::kReturnNull || style == Style::kReturn) &&
        Get<BreakStmt>(end) && !Row(end).omit_break && !Row(end).plain_break)
      return style;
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
      if (!block || !block->label || (!Simple(target) && Row(target).branch != Style::kDetached))
        continue;
      const auto parent = facts[target.value].parent;
      const auto* b = Get<BlockStmt>(parent);
      if (!b || b->child_count < 2 || At(*b,b->child_count-2) != target) continue;
      // A detached target still has its original external successor.
      // In a detached parent only child zero stays behind: the target
      // and return must both be in the relocated suffix.
      if (!Simple(parent) && !(Row(parent).branch == Style::kDetached && b->child_count >= 3))
        continue;
      const auto style = SuccessorReturn(At(*b,b->child_count-1));
      if (style == Style::kKeep) continue;
      // A previously detached suffix moves the jump with its lexical
      // context. Its original target and literal continuation still apply.
      // Never cross a handler, loop, switch or initializer projection.
      auto child = id;
      auto p = facts[id.value].parent;
      while (p != target && p != tree.body) {
        if (Get<BlockStmt>(p)) {
          if (!Simple(p) && Row(p).branch != Style::kDetached &&
              !(Row(p).branch == Style::kFlat && Clear(p))) break;
        } else if (!Get<IfStmt>(p) || (!Simple(p) && !RetainedReturnArm(p,child))) break;
        child = p;
        p = facts[p.value].parent;
      }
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
          uses[block.label->value] != 1 || !block.child_count) continue;
      const auto last = At(block,block.child_count-1);
      if (!facts[last.value].closed) continue;
      // Physical depth excludes transferred decisions. Count the
      // decision in the chosen continuation, without rescanning its CFG.
      const auto* split = Get<IfStmt>(last);
      const auto moved = [&](StmtId arm) {
        return Simple(arm) && DecisionSuffix(arm);
      };
      const bool nested = protected_transfers && split && split->alternate && Simple(last) &&
          (moved(split->consequent) || moved(*split->alternate));
      if (facts[id.value].depth < 2 && !nested) continue;
      const auto parent = facts[id.value].parent;
      const auto* list = Get<BlockStmt>(parent);
      if (!list || !Simple(parent) || parent == tree.body || !facts[parent.value].depth ||
          !tree.native_capture_slots.empty()) continue;
      const auto tail = At(*list,list->child_count-1);
      const bool iteration = nested && Get<ContinueStmt>(tail) && facts[tail.value].closed &&
          !Row(tail).omit_continue && !Row(tail).plain_break;
      if ((!facts[tail.value].terminal && !iteration) || !Simple(tail)) continue;
      auto j = list->child_count;
      while (j) {
        const auto c = At(*list,--j);
        if (c == id) break;
        if (Hidden(c)) continue;
        if (const auto& init = bindings.statements[c.value]; init && nested) {
          // A projected temporary moves with its complete live interval.
          // The suffix is a flat list ending in an abrupt completion.
          // First use at this store and last use in the same list exclude
          // every earlier sibling and every read beyond the new braces.
          if (!Get<ExpressionStmt>(c) || Row(c).branch != Style::kKeep ||
              ReplacedStatement(c,bindings,nullish,loops) || !LocalDeclaration(c)) break;
          const auto& use = bindings.scope_uses[init->symbol.value];
          if (!use.closed_storage || use.retired || !use.last ||
              facts[use.last->value].parent != parent) break;
          continue;
        }
        if (!Simple(c) || !(Get<ReturnStmt>(c) || Get<ThrowStmt>(c) ||
            (iteration && c == tail) || Get<ExpressionStmt>(c))) break;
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
  // A guard moves the entire remaining list into its taken arm. A
  // block-local declaration can follow it only when the original
  // initializer is its first reference. Earlier reads (including TDZ
  // checks), captures and unlocated uses require the original scope.
  bool GuardDeclaration(StmtId id, ScopeId owner) const {
    const auto* decl = Get<DeclarationStmt>(id);
    if (!decl || bindings.omitted[id.value]) return LocalDeclaration(id);
    if (decl->form != DeclarationForm::kVariable || !decl->initializer ||
        !Simple(id) || bindings.scope_uses.empty() || !bindings.capture_uses_complete ||
        bindings.Storage(decl->symbol) != decl->symbol ||
        (!bindings.undefined_stores.empty() && bindings.undefined_stores[id.value])) return false;
    const auto& slot = tree.symbols[decl->symbol.value];
    if (slot.scope != owner || (slot.kind != BindingKind::kLocal &&
        slot.kind != BindingKind::kCompilerTemporary) ||
        (slot.declaration != DeclarationKind::kLet && slot.declaration != DeclarationKind::kConst))
      return false;
    const auto& use = bindings.scope_uses[decl->symbol.value];
    return use.first == id && use.closed_storage && !use.unlocated && !use.retired &&
        !use.read_at_first && !use.capture_at_or_before_first_use;
  }
  // A break may name a different lexical label on the same tail.
  // Keep its physical target for accounting, even in a joined proof.
  bool GuardExit(StmtId edge, StmtId target, std::span<const StmtId> owners) const {
    if (owners.empty()) return ExitTo(edge,target);
    const auto* jump = Get<BreakStmt>(edge);
    return jump && jump->label && Get<BlockStmt>(jump->target) &&
        owners[jump->target.value] == target && ExitTo(edge,jump->target);
  }
  // The initializer cursor emits these expressions at the loop, even
  // when some roots now own only a source position. A guard can enclose
  // the whole run, never a prefix, and cannot join predicates across it.
  std::optional<std::uint32_t> GuardedLoopEntry(StmtId list, const BlockStmt& block,
      std::uint32_t first, std::uint32_t end, StmtId loop) const {
    if (loop.value >= loops.initializers.size() || loop.value >= loops.conditions.size() ||
        !loops.conditions[loop.value] || !Get<LoopStmt>(loop) || !Simple(loop)) return {};
    const auto& range = loops.initializers[loop.value];
    if (!range || range->first >= range->end || range->end > loops.initializer_roots.size()) return {};
    // Loop planning carries the entry cursor into unbound blocks.
    // Descend in physical order, returning the outer slot containing
    // the loop. The wrapper and its remaining siblings stay in place.
    const BlockStmt* current = &block;
    auto slot = first;
    auto index = range->first;
    for (auto pos = first; pos < end;) {
      const auto id = At(*current,pos);
      if (current == &block) slot = pos;
      if (id == loop) return index == range->end ? std::optional{slot} : std::nullopt;
      if (const auto* nested = Get<BlockStmt>(id)) {
        if (nested->label || !Simple(id) || !facts[id.value].plain_scope ||
            tree.capture_scope == nested->scope) return {};
        current = nested;
        list = id;
        pos = 0;
        end = nested->child_count;
        continue;
      }
      if (index == range->end) return {};
      const auto& root = loops.initializer_roots[index++];
      if (root.statement != id || root.boundary.block != list || root.boundary.index != pos ||
          loops.initializer_owners[id.value] != loop || !Get<ExpressionStmt>(id) ||
          bindings.statements[id.value] || HasStatementProjection(id,bindings,nullish) ||
          loops.tail_starts[id.value] || Row(id).branch != Style::kKeep ||
          Row(id).join_previous || Row(id).join_next) return {};
      ++pos;
    }
    return {};
  }
  bool CollectGuards(StmtId list, const BlockStmt* b, StmtId target,
                     GuardList& tests, bool shared_tail = false,
                     std::span<const StmtId> owners = {}) {
    const auto refuse = [&]([[maybe_unused]] const char* reason, [[maybe_unused]] StmtId witness) {
#ifdef ABCD_TRACE_EXIT_RECOVERY
      const auto* owner = Get<BlockStmt>(target);
      if (owner && owner->label)
        out.exit_evidence[owner->label->value].guard_list = {reason,witness};
#endif
      return false;
    };
    // Bindings before the first guard stay in the original block. Keep
    // its braces and reject any subsequent declaration that cannot move.
    const auto scope = tree.scopes[b->scope.value].kind;
    if (!facts[list.value].plain_scope &&
        ((scope != ScopeKind::kBlock && !(list != target && scope == ScopeKind::kCatch)) ||
         tree.capture_scope == b->scope ||
         (!tree.native_capture_slots.empty() && !tree.native_capture_slots[list.value].empty())))
      return refuse("scope",list);
    const auto start = tests.size();
    // A final decision belongs to the tail walk, never also to this
    // sibling list. Binding boundaries after it do not create a suffix.
    const auto end = BeforeBoundaries(*b,b->child_count);
    SuffixHeight moved_suffix;
    std::uint32_t groups = 0, visible = 0, previous_guard = 0;
    for (std::uint32_t i=0; i<end; ++i) {
      const auto c = At(*b,i);
      if (Row(c).branch == Style::kGuardSuffix && Get<BlockStmt>(c)) return refuse("suffix",c);
      if (tests.size()!=start && !GuardDeclaration(c,b->scope)) return refuse("binding",c);
      if (const auto loop = loops.initializer_owners[c.value]) {
        if (const auto owner = GuardedLoopEntry(list,*b,i,end,*loop)) {
          // Visit the owner normally for nesting cost and visibility.
          i = *owner-1;
          continue;
        }
      }
      if (BindingBoundary(c)) continue;
      if (Hidden(c)) return refuse("projection",c);
      // A leading guard may already own the rest of this list. Its
      // transfer was counted earlier, and cannot join the new group.
      if (shared_tail && tests.size() == start && Row(c).branch == Style::kGuardSuffix &&
          Get<IfStmt>(c)) continue;
      // Only an empty projected miss can be consumed here. A nested
      // switch, a moved tail or half of another chain retains ownership.
      const auto* branch = Get<IfStmt>(c);
      const auto action = branch && Clear(c) && !Row(c).join_previous && !Row(c).join_next
          ? ProjectedArm(c,*branch) : std::nullopt;
      if ((list != target || shared_tail) && !Simple(c) && !action) return refuse("layout",c);
      ++visible;
      const auto previous_peak = moved_suffix.peak;
      moved_suffix.Observe(groups,facts[c.value].depth);
      if (!action) continue;
      const auto* arm = Get<BlockStmt>(action->body);
      if (!arm || arm->label || !Simple(action->body) || !facts[action->body.value].plain_scope ||
          i+1 == end || tree.capture_scope == arm->scope) continue;
      const auto limit = BeforeBoundaries(*arm,arm->child_count);
      if (!limit) continue;
      const auto edge = At(*arm,limit-1);
      if (!GuardExit(edge,target,owners)) continue;
      const bool bare = !BeforeBoundaries(*arm,limit-1);
      if (!bare) {
        // Leave direct choices to Alternatives unless the final subtree
        // shares this exit. Effects stay in the positive arm in either case.
        if (list == target && !shared_tail) continue;
        // The whole positive arm stays in its original block. Its nested
        // decisions, loop targets and handlers still complete before the
        // removed jump. Only the following siblings move into the else.
        // A rewrite owning the arm's suffix would invalidate this split.
        for (unsigned j=0; j+1<limit; ++j)
          if (!Simple(At(*arm,j)) && !BindingBoundary(At(*arm,j))) return refuse("arm",At(*arm,j));
      }
      const bool linked = bare && previous_guard && previous_guard + 1 == visible;
      if (linked) {
        // This condition extends the previous predicate, not its body.
        moved_suffix.peak = previous_peak;
        moved_suffix.Observe(groups-1,facts[c.value].depth);
      } else ++groups;
      previous_guard = bare ? visible : 0;
      tests.push_back({edge,bare ? Style::kGuardSuffix : Style::kElseSuffix,linked,action->inverted});
    }
    if (groups > 1 && FlatMissPath(list,*b,b->child_count,tests.size()-start,
        [&](unsigned i, StmtId item) {
          const auto& step = tests[start+i];
          return step.style == Style::kElseSuffix && GuardTest(step.edge) == item;
        })) {
      for (auto i=start; i+1<tests.size(); ++i) tests[i].style = Style::kElseLink;
      return true;
    }
    return groups <= 1 || moved_suffix.peak <= 6 || refuse("depth",list);
  }
  void CommitGuards(std::span<const GuardStep> tests) {
    // Collection owns adjacency. Publish only after all uses of the
    // target have been accounted for, without scanning sibling lists again.
    for (std::size_t i = 0; i < tests.size(); ++i) {
      const auto [edge,style,linked,inverted] = tests[i];
      if (style == Style::kKeep) {
        Row(edge).omit_break = true;
        continue;
      }
      const auto test = GuardTest(edge);
      Row(test).branch = style;
      Row(test).exit_in_alternate = inverted;
      if (style == Style::kElseSuffix || style == Style::kElseLink) {
        Row(edge).omit_break = true;
      } else if (linked) {
        Row(GuardTest(tests[i-1].edge)).join_next = true;
        Row(test).join_previous = true;
      }
    }
  }
  void JoinGuards(const std::pmr::vector<std::uint32_t>& uses,
                  std::pmr::vector<std::uint32_t>& removed,
                  GuardList& tests) {
    for (const auto id : tree.labels) {
      const auto* b = Get<BlockStmt>(id);
      if (!b || !b->label || !b->child_count || !Simple(id)) continue;
      const auto key = b->label->value;
      if (removed[key] >= uses[key]) continue;
      tests.clear();
      if (!CollectGuards(id,b,id,tests) || tests.size()!=uses[key]-removed[key]) continue;
      CommitGuards(tests);
      removed[key]=uses[key];
    }
  }

  // A proven common successor may be the label boundary itself or an
  // unconditional exit just after this subtree. Do not cross a sibling.
  void CollectTailGuards(StmtId root, StmtId target, std::pmr::vector<StmtId>& pending,
                         GuardList& tests, std::span<StmtId> links = {},
                         std::pmr::vector<StmtId>* members = nullptr) {
    const std::span<const StmtId> owners = members ? links : std::span<StmtId>{};
    pending.clear();
    pending.push_back(root);
    while (!pending.empty()) {
      const auto id = pending.back();
      pending.pop_back();
      if (!Simple(id)) continue;
      if (GuardExit(id,target,owners)) {
        // A bare tail and a guarded exit share the same proof. Retire
        // them together only when the whole incoming census agrees.
        tests.push_back({id,Style::kKeep});
      } else if (const auto* list = Get<BlockStmt>(id)) {
        if (!list->child_count) continue;
        if (list->label && !facts[id.value].retired_boundary) {
          const auto& site = facts[id.value];
          if (links.empty() || !site.plain_scope || site.suffix_completion != Style::kKeep) continue;
          // First visit records the nearest enclosing owner. A root
          // points to itself only if it acquired at least one child.
          links[id.value] = target;
          if (!members) {
            if (links[target.value] == tree.body) links[target.value] = target;
            continue;
          }
          members->push_back(id);
        }
        const auto start = tests.size();
        if (list->child_count > 1 && !CollectGuards(id,list,target,tests,false,owners))
          tests.resize(start);
        if (auto tail = CompletionSite(*list)) pending.push_back(*tail);
      } else if (const auto* branch = Get<IfStmt>(id)) {
        pending.push_back(branch->consequent);
        if (branch->alternate) pending.push_back(*branch->alternate);
      } else if (const auto* region = Get<TryStmt>(id)) {
        // Both a normal completion and a break to the common successor
        // execute finally once. Never descend into the finalizer itself:
        // a break there can override a pending exception or return.
        pending.push_back(region->body);
        if (region->handler) pending.push_back(region->handler->body);
      }
    }
  }

  // On a partial proof, two labels depend on each other only if they
  // participate in the same sibling layout. A label used by multiple
  // lists connects those lists transitively. Preserve complete groups
  // without walking any protected region or predicate a second time.
  void CommitPartialGuards(std::span<GuardStep> steps, std::span<const StmtId> members,
                           std::span<StmtId> links, std::span<const std::uint32_t> uses,
                           std::span<std::uint32_t> removed) {
    // The component census has finished. Reuse its owner slots for
    // disjoint sets. The function body denotes a rejected group.
    for (const auto id : members) links[id.value] = id;
    const auto find_owner = [&](StmtId id) {
      auto root = id;
      while (root != tree.body && links[root.value] != root) root = links[root.value];
      while (id != root) {
        const auto parent = links[id.value];
        links[id.value] = root;
        id = parent;
      }
      return root;
    };
    StmtId previous_list = tree.body, previous_target = tree.body;
    for (const auto& step : steps) {
      if (step.style == Style::kKeep) continue;
      const auto list = facts[GuardTest(step.edge).value].parent;
      const auto target = Get<BreakStmt>(step.edge)->target;
      if (list == previous_list && previous_target != tree.body && target != previous_target) {
        const auto owner = find_owner(target);
        links[owner.value] = find_owner(previous_target);
      }
      previous_target = target;
      previous_list = list;
    }
    for (const auto id : members) {
      const auto key = Get<BlockStmt>(id)->label->value;
      if (removed[key] == uses[key]) continue;
      const auto owner = find_owner(id);
      if (owner != tree.body) links[owner.value] = tree.body;
    }
    // A complete list is kept or withdrawn as a unit. Consequently
    // join_previous and else links still name their original neighbours.
    std::size_t count = 0;
    for (const auto& step : steps) {
      const auto* jump = Get<BreakStmt>(step.edge);
      if (find_owner(jump->target) == tree.body) --removed[jump->label->value];
      else steps[count++] = step;
    }
    CommitGuards(steps.first(count));
    // Do not mistake a set representative for a pending lexical root.
    for (const auto id : members) links[id.value] = tree.body;
  }

  // Only descend through tails with the label's normal successor. Each
  // unlabelled list belongs to at most one such walk. In particular both
  // arms of a try/catch can have independent guards for the same exit.
  void NestedGuards(const std::pmr::vector<std::uint32_t>& uses,
                    std::pmr::vector<std::uint32_t>& removed,
                    std::pmr::vector<StmtId>& pending, GuardList& tests,
                    std::span<StmtId> links, std::pmr::vector<StmtId>& members) {
#ifdef ABCD_TRACE_EXIT_RECOVERY
    using Guard = ReadableStatements::ExitEvidence::Guard;
    for (const auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label) continue;
      const auto key = block->label->value;
      auto& evidence = out.exit_evidence[key];
      if (removed[key] >= uses[key]) continue;
      evidence.required = uses[key] - removed[key];
      evidence.guard = !protected_transfers ? Guard::kProtected :
          !Simple(id) ? Guard::kLayout : Guard::kNoTail;
    }
#endif
    if (!protected_transfers) return;
    // Only labels retired before this pass are transparent. A live
    // label remains a separate worklist root even if its own guards
    // succeed, so nested walks stay disjoint in either label order.
    for (const auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label) continue;
      const auto key = block->label->value;
      auto& site = facts[id.value];
      links[id.value] = tree.body;
      site.retired_boundary = removed[key] && removed[key] == uses[key] &&
          site.plain_scope && site.suffix_completion == Style::kKeep;
    }
    pending.clear();
    tests.clear();
    for (const auto target : tree.labels) {
      const auto* block = Get<BlockStmt>(target);
      if (!block || !block->label || !block->child_count || !Simple(target)) continue;
      const auto key = block->label->value;
      if (removed[key] >= uses[key]) continue;
      const auto start = tests.size();
      const auto tail = CompletionSite(*block);
      if (!tail) continue;
      CollectTailGuards(*tail,target,pending,tests,links);
      // An earlier guard can skip the protected region altogether. Keep
      // its condition outside the try and join only siblings in one list.
      const auto required = uses[key] - removed[key];
      const auto found = tests.size() - start;
      const bool eligible = !found || found >= required || block->child_count <= 1 ||
          CollectGuards(target,block,target,tests,true);
#ifdef ABCD_TRACE_EXIT_RECOVERY
      auto& evidence = out.exit_evidence[key];
      evidence.staged = static_cast<std::uint32_t>(tests.size() - start);
      evidence.guard = !eligible ? Guard::kLayout :
          evidence.staged == required ? Guard::kComplete : Guard::kIncomplete;
#endif
      if (!eligible || tests.size()-start != required) tests.resize(start);
    }

    // Preserve complete independent plans in the scratch prefix. Do
    // not commit one half of a possible short circuit before its peer.
    const auto fallback = tests.size();
    // Retry only connected tails. Each component has a single root
    // regardless of label numbering. Preserve all earlier selections.
    for (const auto target : tree.labels) {
      const auto* block = Get<BlockStmt>(target);
      if (!block || !block->label || target == tree.body || links[target.value] != target) continue;
      const auto tail = CompletionSite(*block);
      if (!tail) continue;
      members.clear();
      members.push_back(target);
      tests.resize(fallback);
      CollectTailGuards(*tail,target,pending,tests,links,&members);
      if (members.size() < 2 || tests.size() == fallback) continue;
      const auto key = block->label->value;
      if (block->child_count > 1 && removed[key] < uses[key]) {
        const auto start = tests.size();
        if (!CollectGuards(target,block,target,tests,true,links)) tests.resize(start);
      }
      // Each staged step owns one distinct physical edge. The common
      // case needs no index beyond the existing label census.
      const auto joint = std::span{tests}.subspan(fallback);
      for (const auto& step : joint) ++removed[Get<BreakStmt>(step.edge)->label->value];
      const bool complete = std::ranges::all_of(members,[&](StmtId id) {
        const auto label = Get<BlockStmt>(id)->label->value;
        return removed[label] == uses[label];
      });
#ifdef ABCD_TRACE_EXIT_RECOVERY
      for (const auto id : members) {
        const auto label = Get<BlockStmt>(id)->label->value;
        auto& evidence = out.exit_evidence[label];
        evidence.group = target;
      }
      for (const auto& step : joint) ++out.exit_evidence[Get<BreakStmt>(step.edge)->label->value].joint;
#endif
      if (complete) CommitGuards(joint);
      else CommitPartialGuards(joint,members,links,uses,removed);
    }
    for (std::size_t start = 0; start < fallback;) {
      const auto key = Get<BreakStmt>(tests[start].edge)->label->value;
      auto end = start + 1;
      while (end < fallback && Get<BreakStmt>(tests[end].edge)->label->value == key) ++end;
      if (removed[key] < uses[key]) {
        CommitGuards(std::span{tests}.subspan(start,end-start));
        removed[key] = uses[key];
      }
      start = end;
    }
  }

  void SetChoicePredicate(StmtId head, Style style) {
    auto& predicate = Row(head);
    const bool inverted = predicate.branch == Style::kInvert || predicate.exit_in_alternate;
    predicate.branch = inverted != (style == Style::kChoiceElse)
        ? Style::kChoiceInverse : Style::kChoiceTest;
    predicate.exit_in_alternate = false;
  }
  bool OriginalOperand(ExprId id) const {
    return !bindings.replacements[id.value] &&
        (bindings.transports.empty() || !bindings.transports[id.value]) &&
        (nullish.projections.empty() || !nullish.projections[id.value]) &&
        (nullish.expression_prefixes.empty() || !nullish.expression_prefixes[id.value]);
  }
  // Compare the emitted storage and operands, never their spelling.
  // Share operand and storage identity between switch grouping and
  // continuation selection. Removing a store requires additional proof.
  const AssignmentExpr* DirectStore(StmtId id) const {
    const auto* effect = Get<ExpressionStmt>(id);
    if (!effect || !Simple(id) || !OriginalOperand(effect->expression)) return nullptr;
    const auto* write = std::get_if<AssignmentExpr>(&tree.expressions[effect->expression.value].expression);
    if (!write || !OriginalOperand(write->value)) return nullptr;
    const auto* target = std::get_if<SymbolTarget>(&write->target);
    if (!target || bindings.Storage(target->symbol) != target->symbol) return nullptr;
    const auto kind = tree.symbols[target->symbol.value].kind;
    return kind == BindingKind::kCompilerTemporary || kind == BindingKind::kLocal ? write : nullptr;
  }
  const BooleanLiteral* StoredBoolean(const AssignmentExpr& write) const {
    const auto& rhs = tree.expressions[write.value.value].expression;
    if (const auto* literal = std::get_if<TreeLiteral>(&rhs))
      return std::get_if<BooleanLiteral>(literal);
    // A phi edge copy can still name a temporary after propagation.
    // Use only the literal actually selected by the binding projection,
    // with the same occurrence-before-storage precedence as the printer.
    const auto* read = std::get_if<SymbolExpr>(&rhs);
    if (!read || bindings.literals.empty() || read->approximate_import ||
        read->loading != analysis::ModuleLoading::kOrdinary ||
        read->domain != analysis::ModuleDomain::kOrdinary ||
        tree.symbols[read->symbol.value].kind != BindingKind::kCompilerTemporary) return nullptr;
    const auto value = bindings.ReadLiteral(write.value,read->symbol);
    return value ? std::get_if<BooleanLiteral>(&bindings.primitives[value->value]) : nullptr;
  }
  const AssignmentExpr* LocalStore(StmtId id) const {
    if (Row(id).omit_snapshot || Row(id).guard != ReadableGuard::kNone ||
        (!bindings.forwarded_values.empty() && bindings.forwarded_values[id.value]) ||
        (!bindings.undefined_stores.empty() && bindings.undefined_stores[id.value])) return nullptr;
    const auto* write = DirectStore(id);
    if (!write) return nullptr;
    const auto slot = std::get<SymbolTarget>(write->target).symbol;
    return tree.symbols[slot.value].declaration == DeclarationKind::kLet ? write : nullptr;
  }
  static bool SameDestination(const AssignmentExpr* a, const AssignmentExpr* b) {
    return a && b && a->lookup == b->lookup &&
        std::get<SymbolTarget>(a->target).symbol == std::get<SymbolTarget>(b->target).symbol;
  }
  bool ReadsStoredResult(ExprId id, SymbolId slot) const {
    // This is an identity check, not permission to drop a read. Each
    // path still executes one original store followed by one read.
    const auto* read = std::get_if<SymbolExpr>(&tree.expressions[id.value].expression);
    return read && read->symbol == slot && read->loading == analysis::ModuleLoading::kOrdinary &&
        read->domain == analysis::ModuleDomain::kOrdinary && !read->approximate_import &&
        (bindings.literals.empty() ? bindings.read_literals.empty() : !bindings.ReadLiteral(id,slot)) &&
        bindings.ReadBinding(id,slot) == slot;
  }
  // Read the original list backwards without materializing another view.
  // Only binding-owned boundary entries have no residual evaluation.
  bool BindingBoundary(StmtId id) const {
    return Hidden(id) && BoundaryOnlyExpression(tree,bindings,nullish,loops,id) &&
        Row(id).branch == Style::kKeep && !Row(id).join_previous && !Row(id).join_next;
  }
  std::uint32_t BeforeBoundaries(const BlockStmt& list, std::uint32_t end) const {
    while (end && BindingBoundary(At(list,end-1))) --end;
    return end;
  }

  // The suffix can be in the loop body itself or in the final region
  // of a wrapper. Walk only the owner chain, retaining all scopes. A
  // retired label is transparent only when no other completion owns it.
  bool LatchContainer(StmtId id, const BlockStmt& list) const {
    const auto& row = Row(id);
    return (!list.label || row.omit_label) && !row.join_previous && !row.join_next &&
        (row.branch == Style::kKeep || row.branch == Style::kFlat) &&
        facts[id.value].suffix_completion == Style::kKeep && Clear(id);
  }
  bool FallsIntoLoop(StmtId tail, StmtId loop, const ContinueStmt* latch) const {
    const auto body = Get<LoopStmt>(loop)->body;
    while (tail != body) {
      if (tail == tree.body) return false;
      const auto owner = facts[tail.value].parent;
      const auto* list = Get<BlockStmt>(owner);
      if (!list || !LatchContainer(owner,*list)) return false;
      auto end = BeforeBoundaries(*list,list->child_count);
      if (!end) return false;
      const auto last = At(*list,end-1);
      if (last != tail) {
        if (latch || !Simple(last) || !Row(last).omit_continue) return false;
        latch = Get<ContinueStmt>(last);
        if (!latch || latch->label) return false;
        end = BeforeBoundaries(*list,end-1);
        if (!end || At(*list,end-1) != tail) return false;
      }
      tail = owner;
    }
    return !latch || latch->target == loop;
  }

  // A two-definition private selector encodes the edge to the next
  // iteration. Its early predecessor owns the only action on a miss.
  // The ordinary predecessor falls directly into the same loop latch.
  void FoldLoopSelector(StmtId jump, const std::pmr::vector<std::uint32_t>& uses,
                        const std::pmr::vector<std::uint32_t>& removed) {
    // A relocated suffix has two distinct edges. The original miss
    // falls through and the success arm owns the synthesized rejoin.
    const bool relocated = Row(jump).branch == Style::kRelocateJoin;
    const auto region = relocated ? out.continuation[jump.value] : Get<BreakStmt>(jump)->target;
    const auto* block = Get<BlockStmt>(region);
    if (!block || !block->label || block->child_count < 2) return;
    const auto key = block->label->value;
    if (relocated) {
      if (Row(region).branch != Style::kDetached || !Clear(region) || Row(region).omit_label ||
          facts[region.value].suffix_completion != Style::kDetached ||
          uses[key] != 2 || removed[key] != 1 || block->child_count != 2) return;
    } else if (!Simple(region) || uses[key] != 1 || removed[key] || !ExitTo(jump,region)) return;
    const auto parent = facts[region.value].parent;
    const auto* list = Get<BlockStmt>(parent);
    if (!list || list->child_count < 3 || !LatchContainer(parent,*list)) return;
    auto end = BeforeBoundaries(*list,list->child_count);
    if (end < 3) return;
    // LoopControl represents a back edge as a transfer even when the
    // surface plan already proved it identical to implicit fallthrough.
    const auto last = At(*list,end-1);
    const auto* latch = Get<ContinueStmt>(last);
    if (latch) {
      if (latch->label || !Simple(last) || !Row(last).omit_continue) return;
      end = BeforeBoundaries(*list,end-1);
      if (end < 3) return;
    }
    const auto action = At(*list,end-1);
    end = BeforeBoundaries(*list,end-1);
    if (end < 2) return;
    const auto gate = At(*list,end-1);
    end = BeforeBoundaries(*list,end-1);
    if (!end || At(*list,end-1) != region) return;
    // A suffix guard skips the continue on its true edge. Use the
    // original test polarity, not the negation selected for printing.
    const auto* wrapper = Get<BlockStmt>(gate);
    if (wrapper && (!wrapper->label || wrapper->child_count != 2 || !Row(gate).omit_label ||
        !facts[gate.value].plain_scope || uses[wrapper->label->value] != 1 ||
        removed[wrapper->label->value] != 1)) return;
    const auto decision = wrapper ? At(*wrapper,0) : gate;
    const auto* test = Get<IfStmt>(decision);
    const auto* effect = Get<ExpressionStmt>(action);
    if (!test || test->alternate || !Simple(gate) || !OriginalOperand(test->condition) ||
        (wrapper && (!Clear(decision) || Row(decision).branch != Style::kGuardSuffix ||
                     Row(decision).join_previous || Row(decision).join_next)) ||
        !effect || !Simple(action) || !OriginalOperand(effect->expression) ||
        Row(action).omit_snapshot || Row(action).guard != ReadableGuard::kNone ||
        !std::holds_alternative<CallExpr>(tree.expressions[effect->expression.value].expression)) return;
    const auto* body = Get<BlockStmt>(test->consequent);
    if (!body || body->label || !Simple(test->consequent) || body->child_count != 1 ||
        !facts[test->consequent.value].plain_scope) return;
    if (wrapper && !ExitTo(At(*body,0),gate)) return;
    const auto advance = wrapper ? At(*wrapper,1) : At(*body,0);
    const auto* next = Get<ContinueStmt>(advance);
    if (!next || next->label || !Simple(advance) || Row(advance).omit_continue ||
        !Get<LoopStmt>(next->target) || !Simple(next->target) ||
        !FallsIntoLoop(parent,next->target,latch)) return;
    const auto arm = relocated ? At(*block,0) : facts[jump.value].parent;
    const auto* path = Get<BlockStmt>(arm);
    if (!path || path->child_count < 2) return;
    const auto transfer = At(*path,path->child_count-1);
    if (relocated) {
      const auto* fall = Get<BreakStmt>(transfer);
      if (!fall || fall->target != region || !Row(transfer).omit_break || !Simple(transfer) ||
          !path->label || !Row(arm).omit_label || Row(arm).branch != Style::kFlat ||
          !facts[arm.value].plain_scope || path->child_count != 3 ||
          Get<BreakStmt>(jump)->target != arm || LoopCompletion(jump,next->target) != Style::kContinue)
        return;
    } else if (transfer != jump || !OpenPath(jump,region,PathUse::kLoopAction)) return;
    const auto miss_end = BeforeBoundaries(*path,path->child_count-1);
    const auto hit_end = BeforeBoundaries(*block,block->child_count);
    if (!miss_end || hit_end < 2) return;
    const auto miss = At(*path,miss_end-1);
    const auto hit = At(*block,hit_end-1);
    const auto* a = LocalStore(miss);
    const auto* b = LocalStore(hit);
    if (!SameDestination(a,b)) return;
    const auto slot = std::get<SymbolTarget>(a->target).symbol;
    const auto& use = bindings.scope_uses[slot.value];
    // Boolean conversion and branch inversion can each introduce a not.
    // Project only truthiness here. Never remove conversions in value use.
    auto read = test->condition;
    bool inverted = wrapper != nullptr;
    for (;;) {
      const auto& expression = tree.expressions[read.value].expression;
      if (const auto* unary = std::get_if<UnaryExpr>(&expression)) {
        if (unary->operation != TreeUnary::kNot) return;
        inverted = !inverted;
        read = unary->operand;
      } else if (const auto* choice = std::get_if<ConditionalExpr>(&expression)) {
        if (!OriginalOperand(choice->consequent) || !OriginalOperand(choice->alternate)) return;
        const auto yes = BooleanLiteralValue(tree,choice->consequent);
        const auto no = BooleanLiteralValue(tree,choice->alternate);
        if (!yes || !no || *yes == *no) return;
        inverted ^= !*yes;
        read = choice->condition;
      } else break;
      if (!OriginalOperand(read)) return;
    }
    if (!ReadsStoredResult(read,slot) || !use.private_temporary || !use.closed_storage ||
        use.unlocated || use.retired || !use.declaration || !use.declaration_before_first ||
        use.references != 3 || use.first != miss || use.last != decision ||
        use.writes != BindingScopeUse::Writes::kMultiple || use.capture_at_or_before_first_use ||
        tree.symbols[slot.value].scope != tree.body_scope) return;
    const auto declaration = *use.declaration;
    const auto* decl = Get<DeclarationStmt>(declaration);
    if (!decl || decl->symbol != slot || decl->initializer || decl->form != DeclarationForm::kVariable ||
        facts[declaration.value].parent != tree.body || !Simple(declaration)) return;
    const auto* first = StoredBoolean(*a);
    const auto* second = StoredBoolean(*b);
    if (!first || !second || first->value == second->value) return;
    // Relocation swaps the predecessor at the printed jump. Derive its
    // action from the actual edge contribution, never the storage order.
    const bool calls = (relocated ? second : first)->value == inverted;
    if (relocated) {
      if (calls) {
        if (!OpenPath(jump,region,PathUse::kSharedGuards)) return;
        Link(region,action);
        Row(action).branch = Style::kMoved;
      }
      const auto completion = calls ? Style::kDetachedActionContinue : Style::kDetachedContinue;
      Row(region).branch = completion;
      facts[region.value].suffix_completion = completion;
    } else {
      if (!calls) return;
      Link(jump,action);
      Row(jump).branch = Style::kActionContinue;
      Row(action).branch = Style::kMoved;
    }
    for (const auto consumed : {miss, hit, gate, declaration})
      Row(consumed).branch = Style::kConsumedSelector;
    Row(region).omit_label = true;
    if (!relocated && !StructuralScope(tree,region)) Row(region).branch = Style::kFlat;
  }

  // A search hit reads the assigned item only after the iterator has
  // closed. A required read cannot move into the loop or disappear, but
  // mutually exclusive paths can share one occurrence at that same point.
  // SharedSearchResult checks all incoming paths and every intervening
  // scope before publication. Other consumers still require inert reads.
  bool SameStore(StmtId left, StmtId right, std::optional<StmtId> completed_loop = {}) const {
    const auto* a = LocalStore(left);
    const auto* b = LocalStore(right);
    if (!SameDestination(a,b)) return false;
    const auto& lhs = tree.expressions[a->value.value].expression;
    const auto& rhs = tree.expressions[b->value.value].expression;
    if (const auto* literal = std::get_if<TreeLiteral>(&lhs)) {
      const auto* other = std::get_if<TreeLiteral>(&rhs);
      return other && *literal == *other;
    }
    const auto* first = std::get_if<SymbolExpr>(&lhs);
    if (!first || bindings.literals.empty() || !ReadsStoredResult(a->value,first->symbol) ||
        !ReadsStoredResult(b->value,first->symbol)) return false;
    if (bindings.evaluations[a->value.value] == ExpressionEvaluation::kInert &&
        bindings.evaluations[b->value.value] == ExpressionEvaluation::kInert) return true;
    if (!completed_loop || !Simple(*completed_loop)) return false;
    const auto slot = first->symbol;
    const auto& symbol = tree.symbols[slot.value];
    if (symbol.scope != tree.body_scope || symbol.kind != BindingKind::kCompilerTemporary ||
        symbol.declaration != DeclarationKind::kLet || bindings.Storage(slot) != slot) return false;
    if (const auto* of = Get<ForOfStmt>(*completed_loop))
      return of->binding == ForOfBinding::kAssignment && of->target == slot &&
          of->lowering == ForOfLowering::kLanguage;
    const auto* in = Get<ForInStmt>(*completed_loop);
    return in && in->binding == ForInBinding::kAssignment && in->key == slot;
  }
  // L: { try { work } catch (e) { recover; break L; } x = success; }
  // Only normal completion reaches the write. Moving it inside the try
  // adds a handler to the write, so prove both operands nonthrowing.
  // The verified function prologue initializes private let temporaries
  // and the unique Hole constant before any user statements.
  // Locate the normal successor in the selected projection. Source
  // boundaries remain owned by their original lists, including when
  // the success assignment itself is emitted at the end of the try.
  void TrySuccessStores(const std::pmr::vector<std::uint32_t>& uses,
                        std::pmr::vector<std::uint32_t>& removed,
                        std::span<const StmtId> next) {
    if (!protected_transfers || bindings.scope_uses.empty()) return;
    std::pmr::vector<StmtId> decisions{order.get_allocator()};
    for (auto id : tree.labels) {
      const auto* list = Get<BlockStmt>(id);
      if (!list || !list->label || list->child_count < 2 || !Simple(id)) continue;
      const auto key = list->label->value;
      if (!uses[key] || removed[key]) continue;
      const auto end = BeforeBoundaries(*list,list->child_count);
      if (end < 2) continue;
      const auto before = BeforeBoundaries(*list,end-1);
      if (!before) continue;
      const auto store = At(*list,end-1);
      auto region = At(*list,before-1);
      // A retired success label may still wrap the try in the original
      // tree. Only cross a transparent single-child list after all its
      // transfers have been consumed. A live break would skip the store
      // at its new location, and a sibling could change its ordering.
      while (const auto* wrapper = Get<BlockStmt>(region)) {
        if (!Simple(region) || !facts[region.value].plain_scope ||
            tree.capture_scope == wrapper->scope || facts[region.value].projected_declaration ||
            (wrapper->label && uses[wrapper->label->value] != removed[wrapper->label->value])) break;
        const auto last = BeforeBoundaries(*wrapper,wrapper->child_count);
        if (!last || BeforeBoundaries(*wrapper,last-1)) break;
        region = At(*wrapper,last-1);
      }
      const auto* handler = Get<TryStmt>(region);
      if (!handler || !handler->handler || handler->finalizer || !Simple(region) ||
          !Simple(handler->body) || next[region.value] != store) continue;
      const auto* body = Get<BlockStmt>(handler->body);
      if (!body || body->label || !body->child_count) continue;
      const auto* write = LocalStore(store);
      if (!write || bindings.omitted[store.value]) continue;
      const auto slot = std::get<SymbolTarget>(write->target).symbol;
      const auto& use = bindings.scope_uses[slot.value];
      if (!use.private_temporary || !use.closed_storage || use.retired || use.unlocated ||
          !use.declaration || tree.symbols[slot.value].scope != tree.body_scope ||
          facts[use.declaration->value].parent != tree.body || !Simple(*use.declaration) ||
          bindings.omitted[use.declaration->value]) continue;
      const auto value = write->value;
      const auto& rhs = tree.expressions[value.value].expression;
      if (!std::holds_alternative<TreeLiteral>(rhs) &&
          !(tree.hole && ReadsStoredResult(value,*tree.hole))) continue;
      if (bindings.evaluations[value.value] != ExpressionEvaluation::kInert) continue;
      // A normal catch completion must still execute the success store.
      // Require a complete partition into exits to this label and other
      // abrupt paths. Keep every handler effect in its original scope.
      decisions.clear();
      auto tail = handler->handler->body;
      while (const auto* block = Get<BlockStmt>(tail)) {
        if (block->label || !Simple(tail)) break;
        const auto last = BeforeBoundaries(*block,block->child_count);
        if (!last) break;
        const auto child = At(*block,last-1);
        if (Get<IfStmt>(child)) {
          if (next[child.value] != store) break;
          const auto choice = TerminalChoice(tail,id,decisions);
          if (!choice || choice->exits != uses[key]) decisions.clear();
          break;
        }
        tail = child;
      }
      if (decisions.empty() && (uses[key] != 1 || !ExitTo(tail,id) ||
                                next[tail.value] != store)) continue;
      Link(region,store);
      Row(region).branch = Style::kTrySuccess;
      const auto& scope = facts[handler->body.value];
      if (scope.plain_scope && !scope.projected_declaration && tree.capture_scope != body->scope)
        Row(handler->body).branch = Style::kFlat;
      Row(store).branch = Style::kMoved;
      if (decisions.empty()) Row(tail).omit_break = true;
      else for (auto decision : decisions) CommitTerminalChoice(decision,id);
      removed[key] = uses[key];
    }
  }
  // outer: { inner: { ... x = v; break outer; } x = v; }
  // Also accept two explicit breaks to the same enclosing block. Only
  // adjacent siblings qualify, so no handler or iterator changes sides.
  bool SharedStoreTail(StmtId id, const BlockStmt& block) const {
    if (!protected_transfers || !block.label || block.child_count < 2 ||
        !Simple(id) || !facts[id.value].plain_scope || Row(id).omit_label) return false;
    const auto last = At(block,block.child_count-1);
    const auto* jump = Get<BreakStmt>(last);
    if (!jump || !jump->label || !Get<BlockStmt>(jump->target) ||
        !ExitTo(last,jump->target)) return false;
    const auto owner = facts[id.value].parent;
    const auto* list = Get<BlockStmt>(owner);
    if (!list || !Simple(owner)) return false;
    const auto n = list->child_count;
    const auto write = At(block,block.child_count-2);
    if (n >= 3 && At(*list,n-3) == id && ExitTo(At(*list,n-1),jump->target))
      return SameStore(write,At(*list,n-2));
    if (n < 2 || At(*list,n-2) != id || !SameStore(write,At(*list,n-1))) return false;
    // The surviving store can fall through several surrounding labels.
    // Prove that nothing remains on that path up to the original target.
    for (auto child = owner; child != jump->target;) {
      if (child == tree.body) return false;
      const auto parent = facts[child.value].parent;
      const auto* enclosing = Get<BlockStmt>(parent);
      if (!enclosing || !Simple(parent) || !enclosing->child_count ||
          At(*enclosing,enclosing->child_count-1) != child) return false;
      child = parent;
    }
    return true;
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
      const auto end = BeforeBoundaries(*inner,inner->child_count);
      if (!end) continue;
      const auto last = At(*inner,end-1);
      const auto* br=Get<BreakStmt>(last);
      if (!br || br->target!=parent || !Simple(last) || Row(last).omit_break) continue;
      bool safe=true;
      for (std::uint32_t i=1;i<b->child_count;++i) {
        const auto c=At(*b,i);
        if (!LocalDeclaration(c) || Row(c).branch==Style::kGuardSuffix) safe=false;
      }
      if (!safe) continue;
      // Leave identical stores for the shared tail instead of introducing
      // a flag to select between two copies of the same operation.
      if (SharedStoreTail(id,*inner)) continue;
      // A live label immediately before this transfer can redirect
      // its own jumps to the parent. A synthetic flag would hide that
      // edge from ForwardExits and retain the inner label.
      if (const auto before = BeforeBoundaries(*inner,end-1)) {
        const auto prior = At(*inner,before-1);
        const auto* nested = Get<BlockStmt>(prior);
        if (nested && nested->label && ForwardingBlock(prior) &&
            uses[nested->label->value] > removed[nested->label->value]) continue;
      }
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
      // The match fallback still owns the physical final statement.
      if (end != inner->child_count) continue;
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
  // Entering the verified update program is equivalent to continuing
  // its loop, including the iteration environment copy. Require the
  // exact first root. An interior entry would replay earlier effects.
  bool UpdateEntry(StmtId after) const {
    if (!protected_transfers || after == tree.body || loops.transitions.empty() ||
        loops.conditions.empty() || loops.tail_starts.empty()) return false;
    const auto container = facts[after.value].parent;
    const auto first = loops.tail_starts[container.value];
    if (!first) return false;
    const auto* block = Get<BlockStmt>(container);
    if (!block || *first >= block->child_count || At(*block,*first) != after ||
        Row(container).branch != Style::kKeep || bindings.omitted[container.value] ||
        bindings.statements[container.value] || loops.initializer_owners[container.value] ||
        HasStatementProjection(container,bindings,nullish)) return false;
    auto owner = facts[container.value].parent;
    while (owner != tree.body && Get<BlockStmt>(owner) && Simple(owner))
      owner = facts[owner.value].parent;
    if (!Get<LoopStmt>(owner) || !Simple(owner) || !loops.conditions[owner.value]) return false;
    const auto& update = loops.transitions[owner.value];
    return update && update->block == container && update->first == *first &&
        update->end > *first && update->end <= block->child_count;
  }

  // A loop transfer has no operand. Check for owners that would
  // intercept it, retaining the same abrupt path through cleanup.
  // Detached suffixes are relocated only along OpenPath, which also
  // excludes all breakable owners. Check the actual printed successor.
  Style LoopCompletion(StmtId jump, StmtId after) const {
    const auto* stop = Get<BreakStmt>(after);
    const auto* advance = Get<ContinueStmt>(after);
    // NormalExits uses the loop itself as its body's normal successor.
    // A following sibling loop has the same representation. Only accept
    // the former by walking all the way to that exact lexical owner.
    const bool implicit = !stop && !advance && Loop(after);
    const bool update = !stop && !advance && !implicit && UpdateEntry(after);
    if ((!stop && !advance && !implicit && !update) || !tree.native_capture_slots.empty() || !Clear(after))
      return Style::kKeep;
    const auto& row = Row(after);
    if (row.omit_break || row.plain_break) return Style::kKeep;
    if ((implicit || (advance && row.omit_continue)) && (!protected_transfers || !Simple(after)))
      return Style::kKeep;
    Style result = implicit || update ? Style::kContinue : Style::kKeep;
    if (stop && (row.branch == Style::kLoopExit || row.branch == Style::kBreakAtJoin ||
                 (Simple(after) && !stop->label && Loop(stop->target)))) result = Style::kBreakAtJoin;
    if ((stop && row.branch == Style::kContinue) ||
        (advance && Simple(after) && !advance->label && Loop(advance->target))) result = Style::kContinue;
    if (result == Style::kKeep) return result;
    const auto parent = implicit ? after : facts[after.value].parent;
    if (!implicit && !update && (!Get<BlockStmt>(parent) || !Simple(parent))) return Style::kKeep;
    for (auto p = facts[jump.value].parent; p != parent; p = facts[p.value].parent) {
      if (p == tree.body || !Clear(p)) return Style::kKeep;
      const auto style = Row(p).branch;
      if (Get<BlockStmt>(p)) {
        if (!Simple(p) && style != Style::kDetached && style != Style::kFlat) return Style::kKeep;
      } else if (Get<IfStmt>(p)) {
        if (!Simple(p) && style != Style::kEndThen && style != Style::kEndElse &&
            style != Style::kDropElse && style != Style::kInvert && style != Style::kFlipChain)
          return Style::kKeep;
      } else {
        // A switch can intercept a break, never a continue. Keep the
        // enclosing loop as the first possible continue target.
        if (result == Style::kContinue && (Get<SwitchStmt>(p) || Get<SwitchCaseStmt>(p)) &&
            protected_transfers && Simple(p)) continue;
        const auto* protect = Get<TryStmt>(p);
        // Both paths are abrupt here. Unlike falling off a finalizer,
        // either transfer supersedes any pending completion. The next
        // index never follows normal flow past a finally boundary.
        if (!protect || (protect->finalizer && !protected_transfers) || !Simple(p))
          return Style::kKeep;
      }
    }
    return result;
  }
  // An existing reference in the insertion scope proves that the
  // returned binding is visible there, even if unrelated locals are
  // declared on the path. Inspect only operands that keep their spelling.
  // The reference is evidence only: never replay a property read or test.
  bool VisibleAtExit(StmtId jump, SymbolId symbol) const {
    const auto arm = facts[jump.value].parent;
    const auto* list = Get<BlockStmt>(arm);
    if (!list || !list->child_count || At(*list,list->child_count-1) != jump) return false;
    const auto names = [&](ExprId id) {
      const auto* name = std::get_if<SymbolExpr>(&tree.expressions[id.value].expression);
      return name && name->symbol == symbol && OriginalOperand(id) &&
          name->loading == analysis::ModuleLoading::kOrdinary &&
          name->domain == analysis::ModuleDomain::kOrdinary && !name->approximate_import &&
          !bindings.ReadLiteral(id,symbol) && bindings.ReadBinding(id,symbol) == symbol;
    };
    if (list->child_count >= 2) {
      const auto prev = At(*list,list->child_count-2);
      const auto* effect = Get<ExpressionStmt>(prev);
      if (effect && Simple(prev) && !Row(prev).omit_snapshot && OriginalOperand(effect->expression)) {
        const auto* store = std::get_if<AssignmentExpr>(&tree.expressions[effect->expression.value].expression);
        if (store) {
          if (const auto* local = std::get_if<SymbolTarget>(&store->target))
            return local->symbol == symbol;
          return names(std::get<MemberTarget>(store->target).base);
        }
      }
    }
    // A predicate is outside the arm. It proves visibility inside only
    // when the arm itself cannot introduce a shadowing binding.
    if (!facts[arm.value].plain_scope || facts[arm.value].projected_declaration) return false;
    const auto owner = facts[arm.value].parent;
    const auto* branch = Get<IfStmt>(owner);
    if (!branch || !Simple(owner)) return false;
    auto id = branch->condition;
    while (OriginalOperand(id)) {
      const auto& expr = tree.expressions[id.value].expression;
      if (const auto* unary = std::get_if<UnaryExpr>(&expr)) id = unary->operand;
      else if (const auto* binary = std::get_if<BinaryExpr>(&expr)) {
        // Exception sentinels commonly compare the result on the right.
        if (names(binary->right)) return true;
        id = binary->left;
      }
      else if (const auto* member = std::get_if<MemberExpr>(&expr)) id = member->base;
      else if (const auto* call = std::get_if<CallExpr>(&expr);
               call && !call->array_arguments && call->arguments.count == 1)
        id = tree.arguments[call->arguments.first];
      else return names(id);
    }
    return false;
  }
  // A closed labelled block has no normal entry into the following
  // terminal statement. Move it to the sole edge or to the common end
  // of an exhaustive decision. Never duplicate the terminal expression.
  // In DFS order a subtree occupies one interval. Its extreme incoming
  // transfers determine the smallest common list, independent of ID order.
  // Recheck the entire interval against the original label census before
  // publishing. Neither a synthetic edge nor another effect may disappear.
  bool TerminalPredicates(StmtId target, StmtId end, ExprId value,
                          std::span<const StmtId> entries, unsigned count,
                          std::pmr::vector<StmtId>& scratch, bool folded_guard = false) {
    if (entries.size() != count || count < 2) return false;
    scratch.clear();
    const auto path = [&](StmtId item) {
      for (; item != target; item = facts[item.value].parent) {
        if (item == tree.body) return false;
        scratch.push_back(item);
      }
      return true;
    };
    if (!path(entries.front())) return false;
    const auto split = scratch.size();
    if (!path(entries.back())) return false;
    auto a = split, b = scratch.size();
    auto owner = target;
    while (a && b > split && scratch[a-1] == scratch[b-1]) {
      owner = scratch[--a];
      --b;
    }
    const auto* list = Get<BlockStmt>(owner);
    if (!a || b == split || !list || !Simple(owner)) return false;
    const auto left = scratch[a-1], right = scratch[b-1];
    const auto items = std::span<const StmtId>(tree.children).subspan(
        list->first_child,list->child_count);
    const auto boundary = [&](StmtId id) { return id == left || id == right; };
    const auto first = std::find_if(items.begin(),items.end(),boundary);
    if (first == items.end()) return false;
    const auto last = std::find_if(first+1,items.end(),boundary);
    if (last == items.end()) return false;
    const std::span<const StmtId> roots(first,last+1);
    scratch.clear();
    if (PredicateRegion(owner,target,scratch,roots,folded_guard) != count ||
        !TerminalPath(roots.back(),target,value)) return false;
    Link(roots.back(),end);
    CommitPredicates(scratch,roots);
    return true;
  }

  void MoveTerminalExpressions(const std::pmr::vector<std::uint32_t>& uses,
                               std::pmr::vector<std::uint32_t>& removed,
                               const std::pmr::vector<StmtId>& source,
                               std::pmr::vector<StmtId>& edges, IncomingExits& incoming) {
    if (!protected_transfers || !bindings.derived_super_prefixes.empty()) return;
    for (const auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || !block->child_count ||
          (!Simple(id) && Row(id).branch != Style::kDetached)) continue;
      const auto key = block->label->value;
      if (uses[key] <= removed[key] || removed[key] > 1) continue;
      const auto parent = facts[id.value].parent;
      const auto* list = Get<BlockStmt>(parent);
      if (!list || list->child_count < 2 || !Simple(parent) ||
          At(*list,list->child_count-2) != id) continue;
      const auto end = At(*list,list->child_count-1);
      if (!Simple(end)) continue;
      const auto* raised = Get<ThrowStmt>(end);
      const auto* ret = Get<ReturnStmt>(end);
      if (!raised) {
        if (!ret || !ret->value || ret->implicit_receiver || ret->without_await ||
            !CallableReturn() || IsGeneratorCallable(tree.callable) || tree.ark_async_generator_return ||
            tree.callable == CallableKind::kDerivedConstructor || tree.callable == CallableKind::kBaseConstructor ||
            !bindings.frame_resets_return.empty() || !bindings.frame_transfers_return.empty()) continue;
        // Leave bare bindings and elidable constants to their dedicated
        // rules. Numeric and string returns can move as intact statements.
        const auto& expr = tree.expressions[ret->value->value].expression;
        if (std::holds_alternative<SymbolExpr>(expr)) continue;
        if (const auto* literal = std::get_if<TreeLiteral>(&expr);
            literal && !std::holds_alternative<IntegerLiteral>(*literal) &&
            !std::holds_alternative<NumberLiteral>(*literal) && !std::holds_alternative<TextId>(*literal))
          continue;
      }
      const auto value = raised ? raised->value : *ret->value;
      if (!OriginalOperand(value)) continue;
      const auto jump = source[key];
      const auto last = At(*block,block->child_count-1);
      if (jump == tree.body || !ExitTo(jump,id) || !facts[last.value].closed ||
          !Simple(last) || Row(last).omit_break || Row(last).omit_continue) continue;
      // Prefer a shared sibling return over moving it into one of
      // several mutually exclusive paths. The exact lexical adjacency
      // above excludes an intervening effect, loop or handler.
      if (ret && !removed[key] && block->child_count > 1 && Simple(id) &&
          facts[id.value].plain_scope && !facts[id.value].projected_declaration &&
          tree.capture_scope != block->scope && facts[id.value].suffix_completion == Style::kKeep &&
          std::holds_alternative<MemberExpr>(tree.expressions[value.value].expression)) {
        const auto* inner = Get<ReturnStmt>(last);
        if (inner && inner->value && !inner->implicit_receiver && !inner->without_await &&
            Row(last).guard == ReadableGuard::kNone && Row(end).guard == ReadableGuard::kNone &&
            !Row(last).omit_snapshot && !Row(end).omit_snapshot &&
            SameCompletionOperand(*inner->value,value)) {
          Row(last).branch = Style::kSharedCompletion;
          facts[last.value].closed = facts[last.value].terminal = false;
          continue;
        }
      }
      if (removed[key]) {
        if (!TerminalPredicates(id,end,value,IndexedEdges(key,uses.size(),incoming),
                                uses[key],edges,true)) continue;
      } else if (uses[key] == 1) {
        if (!TerminalPath(jump,id,value)) continue;
        Link(jump,end);
        Row(jump).branch = Style::kTerminalAtExit;
      } else {
        const auto join = FindJoin(id,jump,uses[key],edges);
        if (join) {
          if (!TerminalPath(join->owner,id,value)) continue;
          Link(join->owner,end);
          Row(join->owner).branch = Style::kJoinedTerminal;
          CommitJoin(*join,edges);
        } else {
          const auto guards = SharedGuards(id,jump,uses[key]);
          if (guards.empty()) {
            if (!TerminalPredicates(id,end,value,IndexedEdges(key,uses.size(),incoming),
                                    uses[key],edges)) continue;
          } else {
            const auto edge = GuardEdge(guards.back());
            if (!TerminalPath(edge,id,value)) continue;
            Link(edge,end);
            Row(edge).branch = Style::kTerminalAtExit;
            CommitSharedGuards(guards);
          }
        }
      }
      Row(end).branch = Style::kMoved;
      removed[key] = uses[key];
    }
  }
  bool TerminalPath(StmtId jump, StmtId target, ExprId value) {
    bool plain = true;
    for (auto child = jump, p = facts[jump.value].parent; ; child = p, p = facts[p.value].parent) {
      if (p == tree.body) return false;
      if (const auto* block = Get<BlockStmt>(p)) {
        // Child zero of a detached block is still printed in this
        // lexical position. All other children execute at a different
        // site, whose scope and exception ancestry this walk cannot prove.
        if (!Simple(p) && !(Clear(p) && (Row(p).branch == Style::kFlat ||
            (Row(p).branch == Style::kDetached && At(*block,0) == child)))) return false;
        if (tree.scopes[block->scope.value].kind != ScopeKind::kBlock ||
            tree.capture_scope == block->scope) return false;
        plain &= facts[p.value].plain_scope && !facts[p.value].projected_declaration;
      } else if (!Get<IfStmt>(p) || (!Simple(p) && !RetainedReturnArm(p,child))) return false;
      if (p == target) break;
    }
    if (plain) return true;
    // Inspect the free reads of the intact expression, never its runtime
    // result. No getter, conversion or argument is copied or reordered.
    terminal_operands.clear();
    terminal_reads.clear();
    terminal_operands.push_back(value);
    while (!terminal_operands.empty()) {
      const auto id = terminal_operands.back();
      terminal_operands.pop_back();
      if (!OriginalOperand(id)) return false;
      const auto& expr = tree.expressions[id.value].expression;
      if (std::holds_alternative<TreeLiteral>(expr)) continue;
      if (const auto* self = std::get_if<ThisExpr>(&expr)) {
        if (self->owner != tree.owner) return false;
      } else if (const auto* member = std::get_if<MemberExpr>(&expr)) {
        if (const auto* key = std::get_if<ComputedKey>(&member->key))
          terminal_operands.push_back(key->expression);
        terminal_operands.push_back(member->base);
      } else if (const auto* call = std::get_if<CallExpr>(&expr)) {
        if (call->reference != CallReference::kMember || call->array_arguments ||
            !std::holds_alternative<MemberExpr>(tree.expressions[call->callee.value].expression))
          return false;
        const auto args = std::span(tree.arguments).subspan(call->arguments.first,call->arguments.count);
        terminal_operands.insert(terminal_operands.end(),args.begin(),args.end());
        terminal_operands.push_back(call->callee);
      } else if (const auto* binary = std::get_if<BinaryExpr>(&expr)) {
        terminal_operands.push_back(binary->right);
        terminal_operands.push_back(binary->left);
      } else if (const auto* read = std::get_if<SymbolExpr>(&expr)) {
        if (!TerminalRead(id,*read) || bindings.evaluations[id.value] != ExpressionEvaluation::kInert)
          return false;
        const auto& slot = tree.symbols[read->symbol.value];
        if (slot.scope != tree.body_scope ||
            (slot.kind != BindingKind::kLocal && slot.kind != BindingKind::kCompilerTemporary))
          return false;
        terminal_reads.push_back(read->symbol);
      } else return false;
    }
    if (terminal_reads.empty()) return true;
    const auto first = terminal_reads.front();
    if (std::ranges::all_of(terminal_reads,[first](SymbolId id) { return id == first; }) &&
        VisibleAtExit(jump,first)) return true;
    return GuardWitnesses(jump);
  }
  bool TerminalRead(ExprId id, const SymbolExpr& read) const {
    return read.loading == analysis::ModuleLoading::kOrdinary &&
        read.domain == analysis::ModuleDomain::kOrdinary && !read.approximate_import &&
        !bindings.literals.empty() && !bindings.ReadLiteral(id,read.symbol) &&
        bindings.Storage(read.symbol) == read.symbol &&
        bindings.ReadBinding(id,read.symbol) == read.symbol;
  }
  // Consecutive skip predicates in the insertion list witness the same
  // lexical environment as its final break. Never borrow an arm-local
  // reference, a projected read or a test moved by another layout.
  bool GuardWitnesses(StmtId jump) {
    const auto parent = facts[jump.value].parent;
    const auto* list = Get<BlockStmt>(parent);
    if (!Get<BreakStmt>(jump) || !list || !Simple(parent) || list->child_count < 2 ||
        At(*list,list->child_count-1) != jump) return false;
    const auto required = terminal_reads.size();
    const auto witness = [&](ExprId id) {
      const auto* read = std::get_if<SymbolExpr>(&tree.expressions[id.value].expression);
      if (read && OriginalOperand(id) && TerminalRead(id,*read))
        terminal_reads.push_back(read->symbol);
    };
    for (auto i = list->child_count-1; i; --i) {
      const auto child = At(*list,i-1);
      if (BindingBoundary(child)) continue;
      const auto* test = Get<IfStmt>(child);
      if (!test || !Simple(child) || test->alternate || Row(child).guard == ReadableGuard::kRemove ||
          !OriginalOperand(test->condition)) break;
      const auto& expr = tree.expressions[test->condition.value].expression;
      if (const auto* binary = std::get_if<BinaryExpr>(&expr)) {
        witness(binary->left);
        witness(binary->right);
      } else witness(test->condition);
    }
    const auto seen = std::span(terminal_reads).subspan(required);
    if (seen.empty()) return false;
    std::ranges::sort(seen);
    for (const auto symbol : std::span(terminal_reads).first(required))
      if (!std::ranges::binary_search(seen,symbol)) return false;
    return true;
  }
  bool AbruptArm(StmtId owner, StmtId arm) const {
    const auto* test = Get<IfStmt>(owner);
    return test && ((Row(owner).branch == Style::kEndThen && test->consequent == arm) ||
                    (Row(owner).branch == Style::kEndElse && test->alternate == arm));
  }
  // These layouts only change the spelling or ordering of the retained
  // arms. A return remains abrupt and cannot reach a lifted sibling.
  // A guard owning a new suffix or a relocated/dispatch arm is different.
  bool RetainedReturnArm(StmtId id, StmtId arm) const {
    const auto* test = Get<IfStmt>(id);
    if (!test || !Clear(id)) return false;
    const auto& row = Row(id);
    if (row.join_previous || row.join_next)
      return row.branch == Style::kKeep && !test->alternate && arm == test->consequent;
    if (row.branch == Style::kDropElse) return arm == test->consequent;
    if (row.branch == Style::kInvert) return test->alternate == arm;
    return (row.branch == Style::kEndThen || row.branch == Style::kEndElse ||
            row.branch == Style::kFlipChain) && (test->consequent == arm || test->alternate == arm);
  }
  // Reading a local also requires lexical transparency, even when a bare
  // loop transfer could pass through the same scope.
  Style DirectLocalCompletion(StmtId jump, StmtId target, StmtId after) const {
    const auto* ret = Get<ReturnStmt>(after);
    const auto* raised = Get<ThrowStmt>(after);
    if ((!raised && (!ret || !ret->value || ret->implicit_receiver)) || !Simple(after) ||
        (raised && !protected_transfers) ||
        (!Simple(target) && Row(target).branch != Style::kDetached) ||
        !tree.native_capture_slots.empty() || !bindings.derived_super_prefixes.empty() ||
        !bindings.frame_resets_return.empty() || !bindings.frame_transfers_return.empty()) return Style::kKeep;
    const auto parent = facts[after.value].parent;
    if (!Get<BlockStmt>(parent) || !Simple(parent)) return Style::kKeep;
    // Read exactly the same storage. Do not duplicate a getter, cell,
    // parameter transport or a substituted initializer expression.
    const auto expr = raised ? raised->value : *ret->value;
    const bool without_await = ret && ret->without_await;
    const auto* read = std::get_if<SymbolExpr>(&tree.expressions[expr.value].expression);
    if (!read || read->loading != analysis::ModuleLoading::kOrdinary ||
        !OriginalOperand(expr) || bindings.literals.empty() ||
        bindings.evaluations[expr.value] != ExpressionEvaluation::kInert ||
        bindings.ReadLiteral(expr,read->symbol) ||
        bindings.ReadBinding(expr,read->symbol) != read->symbol ||
        bindings.Storage(read->symbol) != read->symbol) return Style::kKeep;
    if (raised && (read->domain != analysis::ModuleDomain::kOrdinary || read->approximate_import))
      return Style::kKeep;
    bool witnessed = false;
    for (auto child = jump, p = facts[jump.value].parent; p != parent;
         child = p, p = facts[p.value].parent) {
      if (p == tree.body) return Style::kKeep;
      if (!Simple(p)) {
        if (RetainedReturnArm(p,child)) continue;
        // A lifted list loses its braces. It must introduce no binding
        // between the original result and the copied read.
        const bool lifted = Row(p).branch == Style::kFlat && !facts[p.value].projected_declaration &&
            RetainedReturnArm(facts[p.value].parent,p);
        if ((!lifted && Row(p).branch != Style::kDetached) || !facts[p.value].plain_scope ||
            !protected_transfers || without_await || tree.ark_async_generator_return)
          return Style::kKeep;
      }
      if (Get<IfStmt>(p)) continue;
      const auto* block = Get<BlockStmt>(p);
      // Throw must see exactly the same handler. Reject all other
      // owners, even a try with no finally, and any relocated subpath.
      if (!block || (raised && Row(p).branch == Style::kDetached && At(*block,0) != child))
        return Style::kKeep;
      if (facts[p.value].plain_scope && !facts[p.value].projected_declaration) continue;
      if (tree.scopes[block->scope.value].kind != ScopeKind::kBlock ||
          tree.capture_scope == block->scope || !protected_transfers || without_await ||
          tree.ark_async_generator_return || read->domain != analysis::ModuleDomain::kOrdinary ||
          read->approximate_import) return Style::kKeep;
      if (!witnessed && !VisibleAtExit(jump,read->symbol)) return Style::kKeep;
      witnessed = true;
    }
    const auto local = raised ? Style::kThrowLocal : Style::kReturnLocal;
    const auto& symbol = tree.symbols[read->symbol.value];
    if (symbol.kind == BindingKind::kCompilerTemporary && symbol.scope == tree.body_scope)
      return local;
    // No intervening scope on this spine can shadow the original read.
    // Reject mapped parameters, capture cells and projected bindings.
    if ((!raised && !CallableReturn()) || bindings.scope_uses.empty() || without_await ||
        tree.ark_async_generator_return) return Style::kKeep;
    const auto& use = bindings.scope_uses[read->symbol.value];
    if (!use.closed_storage || use.unlocated || use.retired) return Style::kKeep;
    if (symbol.kind == BindingKind::kParameter && symbol.scope == tree.parameter_scope &&
        use.stable_entry && use.writes == BindingScopeUse::Writes::kNone)
      return local;
    if (symbol.kind == BindingKind::kLocal && use.declaration &&
        (symbol.declaration == DeclarationKind::kLet || symbol.declaration == DeclarationKind::kConst)) {
      if (symbol.scope == tree.body_scope) return local;
      // A declaration in the common enclosing block is also in scope
      // at the exit. Require the original declaration and an occurrence
      // witnessing this exact binding at the insertion point.
      const auto& list = *Get<BlockStmt>(parent);
      const auto* declaration = Get<DeclarationStmt>(*use.declaration);
      if (protected_transfers && list.scope == symbol.scope && tree.capture_scope != list.scope &&
          tree.scopes[list.scope.value].kind == ScopeKind::kBlock &&
          facts[use.declaration->value].parent == parent && Simple(*use.declaration) &&
          declaration && declaration->symbol == read->symbol &&
          declaration->form == DeclarationForm::kVariable && !read->approximate_import &&
          read->domain == analysis::ModuleDomain::kOrdinary &&
          (witnessed || VisibleAtExit(jump,read->symbol))) return local;
    }
    return Style::kKeep;
  }
  // Relocate already proved that the suffix moves through transparent
  // blocks and decisions only. Its added join leaves the same label as
  // an explicit break. Use the label's successor, not the insertion site.
  void CompleteSuffix(StmtId site, const std::pmr::vector<StmtId>& next,
                      std::pmr::vector<std::uint32_t>& removed) {
    const auto target = out.continuation[site.value];
    if (Row(target).branch != Style::kDetached) return;
    const auto end = next[target.value];
    // Check the printed insertion point, not just the former location
    // of the suffix. Any intervening owner can change the loop target.
    if (protected_transfers) {
      const auto transfer = LoopCompletion(site,end);
      if (transfer == Style::kContinue || transfer == Style::kBreakAtJoin) {
        facts[target.value].suffix_completion = transfer == Style::kContinue
            ? Style::kDetachedContinue : Style::kDetachedBreak;
        ++removed[Get<BlockStmt>(target)->label->value];
        return;
      }
    }
    const bool raised = Get<ThrowStmt>(end) != nullptr;
    if (!raised && !CallableReturn()) return;
    if (ReturnStyle(end) == Style::kKeep) {
      // Apply the same storage and visibility proof as for an explicit
      // jump. The read runs after the last moved effect, never before it.
      if (DirectLocalCompletion(site,target,end) == Style::kKeep) return;
      facts[end.value].copied_read = true;
    }
    // The source site points to the detached block. Its own slot is
    // available for the original return, without another statement table.
    Link(target, end);
    facts[target.value].suffix_completion = raised ? Style::kDetachedThrow : Style::kDetachedReturn;
    ++removed[Get<BlockStmt>(target)->label->value];
  }
  // The positive test for a lifted arm is its destination, not the
  // shape of the opposite arm. Both explicit and synthesized transfers
  // can rejoin after the original decision without duplicating its tail.
  bool RestoreAlternative(StmtId owner, StmtId arm, StmtId target,
                          const std::pmr::vector<StmtId>& next, bool empty) {
    if (!AbruptArm(owner,arm) || next[owner.value] != next[target.value] ||
        !Clear(owner) || Row(owner).join_previous || Row(owner).join_next) return false;
    const auto& branch = *Get<IfStmt>(owner);
    const bool positive = arm == branch.consequent;
    const auto other = positive ? *branch.alternate : branch.consequent;
    if (!Simple(other) && Row(other).branch != Style::kFlat) return false;
    Row(other).branch = Style::kKeep;
    Row(owner).branch = empty ? (positive ? Style::kInvert : Style::kDropElse) : Style::kKeep;
    return true;
  }
  void RejoinLiftedArm(StmtId owner, const std::pmr::vector<StmtId>& next,
                       std::pmr::vector<std::uint32_t>& removed) {
    const auto* branch = Get<IfStmt>(owner);
    if (!branch || !branch->alternate || !protected_transfers) return;
    const auto arm = Row(owner).branch == Style::kEndThen ? branch->consequent : *branch->alternate;
    const auto* body = Get<BlockStmt>(arm);
    if (!body || !Simple(arm) || body->label || !body->child_count) return;
    const auto edge = At(*body,body->child_count-1);
    const auto* jump = Get<BreakStmt>(edge);
    if (!jump || !jump->label || !Get<BlockStmt>(jump->target) || !ExitTo(edge,jump->target)) return;
    const bool empty = OnlyExit(arm,jump->target);
    if (!RestoreAlternative(owner,arm,jump->target,next,empty)) return;
    Row(edge).omit_break = true;
    ++removed[jump->label->value];
  }
  // The synthetic end of an inserted continuation can skip a list
  // suffix just like an explicit break. Recover the alternative at the
  // insertion site, after loop/return completion has had first choice.
  void RejoinSuffix(StmtId site, const std::pmr::vector<StmtId>& next,
                    std::pmr::vector<std::uint32_t>& removed) {
    const auto style = Row(site).branch;
    const auto target = out.continuation[site.value];
    if (Row(target).branch != Style::kDetached ||
        facts[target.value].suffix_completion != Style::kKeep || !protected_transfers) return;
    const auto arm = facts[site.value].parent;
    const auto* body = Get<BlockStmt>(arm);
    if (!body || !Simple(arm) || body->label || !body->child_count ||
        At(*body,body->child_count-1) != site) return;
    // A previous guard may already own the tail of this arm. Its miss
    // would bypass the insertion and must not lose the outer suffix.
    for (unsigned i = 0; i+1 < body->child_count; ++i) {
      const auto prefix = At(*body,i);
      if (!Hidden(prefix) && !Simple(prefix)) return;
    }
    const auto owner = facts[arm.value].parent;
    const auto* branch = Get<IfStmt>(owner);
    if (!branch || !Clear(owner) || Row(owner).join_next || Row(owner).join_previous) return;
    const auto after = next[target.value];
    if (branch->alternate) {
      if (!RestoreAlternative(owner,arm,target,next,false)) return;
    } else {
      const auto container = facts[owner.value].parent;
      const auto* list = Get<BlockStmt>(container);
      if (!list || !Simple(owner) || !Simple(container) || next[container.value] != after ||
          !facts[container.value].plain_scope || tree.capture_scope == list->scope) return;
      // Inspect only the suffix. No other rewrite may own a part of it,
      // and no new binding may escape the new else scope.
      bool action = false;
      for (auto i = list->child_count; i > 0; --i) {
        const auto sibling = At(*list,i-1);
        if (sibling == owner) break;
        if (Hidden(sibling) || Row(sibling).omit_break) continue;
        if (!Simple(sibling) || !GuardDeclaration(sibling,list->scope)) return;
        action = true;
      }
      if (!action) return;
      Row(owner).branch = Style::kElseSuffix;
    }
    Row(site).branch = style == Style::kRelocateJoin ? Style::kRelocate : Style::kJoinedArms;
    ++removed[Get<BlockStmt>(target)->label->value];
  }
  // Guard folding runs before the normal successor is known. When the
  // whole group skips to the next iteration, keep a nested payload flat.
  // Prove the common path once, then check every local arm before changing
  // any linked predicate. The original label references are already retired.
  void PreferIterationGuards(StmtId id, const BlockStmt& block, StmtId after,
                             unsigned references, AlternativeList& choices) {
    if (!protected_transfers || !Simple(id) || facts[id.value].depth < 2 ||
        Get<BreakStmt>(after) || LoopCompletion(id,after) != Style::kContinue) return;
    choices.clear();
    bool linked = false, nested_payload = false;
    for (unsigned i = 0; i < block.child_count; ++i) {
      const auto child = At(block,i);
      const auto& row = Row(child);
      if (row.branch != Style::kGuardSuffix) {
        if (row.join_previous || row.join_next) return;
        if (!choices.empty() && !Hidden(child) && facts[child.value].depth >= 2)
          nested_payload = true;
        continue;
      }
      const auto* test = Get<IfStmt>(child);
      if (!test || !Clear(child) || row.join_previous != linked ||
          (row.exit_in_alternate && !test->alternate)) return;
      const auto arm = row.exit_in_alternate ? *test->alternate : test->consequent;
      const auto* body = Get<BlockStmt>(arm);
      if (!body || (test->alternate &&
          !EmptyArm(row.exit_in_alternate ? test->consequent : *test->alternate))) return;
      const auto site = CompletionSite(*body);
      if (!site || !ConsumedGuard(*site,id)) return;
      const auto style = !test->alternate ? Style::kKeep :
          row.exit_in_alternate ? Style::kInvert : Style::kDropElse;
      choices.emplace_back(child,Choice{style,1,*site});
      linked = row.join_next;
    }
    if (linked || !nested_payload || choices.size() != references) return;
    for (const auto& [child,choice] : choices) {
      auto& row = Row(child);
      row.branch = choice.branch;
      row.join_previous = row.join_next = row.exit_in_alternate = false;
      Row(choice.site).branch = Style::kContinue;
    }
  }
  void NormalExits(const std::pmr::vector<std::uint32_t>& uses,
                   std::pmr::vector<std::uint32_t>& removed,
                   AlternativeList& tests, std::pmr::vector<StmtId>& tail_loop,
                   std::pmr::vector<StmtId>& next) {
    // The iteration walk has finished. Its storage is dead even for
    // retained cleanup, so reuse it for the per-statement successor map.
    next.assign(tree.statements.size(),tree.body);
    bool has_catch = false;
    for (auto id:order) {
      const auto style=Row(id).branch;
      if (const auto* block=Get<BlockStmt>(id)) {
        // The relocation pass no longer needs its source index. Reuse
        // each label's slot for its last reachable loop, if any.
        if (block->label) {
          const auto key = block->label->value;
          tail_loop[key] = tree.body;
          if (uses[key] && uses[key] == removed[key])
            PreferIterationGuards(id,*block,next[id.value],uses[key],tests);
        }
        auto after=style==Style::kDetached ? id : next[id.value];
        if (!Clear(id) || style==Style::kMatchScope || style==Style::kSelectionScope ||
            style==Style::kExitTail ||
            style==Style::kMatchBody || style==Style::kMatchLoop ||
            style==Style::kSearchElse) after=id;
        for (auto i=block->child_count;i>0;--i) {
          const auto child=At(*block,i-1);
          if (style==Style::kDetached && i==1) after=next[id.value];
          next[child.value]=after;
          if (Hidden(child) || Row(child).branch == Style::kSharedCompletion) continue;
          // A direct jump to a block with the very same successor will
          // disappear below. Do not let it mask the preceding tail edge.
          const auto* jump = Get<BreakStmt>(child);
          if (jump && jump->label && Simple(child) && !Row(child).plain_break &&
              Get<BlockStmt>(jump->target) && next[jump->target.value] == after) continue;
          if (Loop(child) && Simple(id)) {
            if (block->label && after == next[id.value])
              tail_loop[block->label->value] = child;
            // A loop immediately followed by "break outer" can use
            // this same edge on early exit and on exhaustion. Record
            // only the adjacent transfer, never a lifted continuation.
            if (i < block->child_count && after == At(*block,i) && protected_transfers) {
              const auto* leave = Get<BreakStmt>(after);
              if (leave && leave->label && Get<BlockStmt>(leave->target) &&
                  ExitTo(after,leave->target) && tail_loop[leave->label->value] == tree.body)
                tail_loop[leave->label->value] = child;
            }
          }
          after=child;
        }
      } else if (const auto* b=Get<IfStmt>(id)) {
        if (style == Style::kJoinedArmsExit) CompleteSuffix(id, next, removed);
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
          } else {
            CompleteSuffix(id, next, removed);
          }
          continue;
        }
        if (!Simple(id) || Row(id).omit_break || !Get<BlockStmt>(br->target)) continue;
        const auto after=next[br->target.value];
        const auto tail = tail_loop[br->label->value];
        const auto loop = tail == tree.body ? next[id.value] : tail;
        const bool known_loop = Loop(loop) && (next[loop.value] == after ||
            (tail != tree.body && protected_transfers && ExitTo(next[loop.value],br->target)));
        if (Simple(br->target) && ((known_loop && LocalLoop(id,loop,LoopTransfer::kBreak)) ||
            SameLoopCompletion(id,br->target,next))) {
          // A final iteration transfer can cross several transparent
          // labels. LocalLoop excludes intervening loops and switches.
          Row(id).branch = Style::kLoopExit;
          ++removed[br->label->value];
          continue;
        }
        const auto p=facts[id.value].parent;
        const auto owner=facts[p.value].parent;
        // A lifted else still requires its opposite arm to be abrupt.
        // Replacing that arm's jump by the same return preserves this;
        // dropping the jump outright would run the lifted suffix.
        const auto* test = Get<IfStmt>(owner);
        const bool abrupt_arm = after != next[owner.value] && AbruptArm(owner,p);
        if (next[id.value] != after && (!test || Simple(owner) || abrupt_arm)) {
          const auto transfer = LoopCompletion(id, after);
          if (transfer != Style::kKeep) {
            Row(id).branch = transfer;
            ++removed[br->label->value];
            continue;
          }
        }
        auto immediate = Style::kKeep;
        if (test && !Simple(owner) && after != next[owner.value] &&
            RetainedReturnArm(owner,p) && (CallableReturn() || Get<ThrowStmt>(after))) {
          immediate = SuccessorReturn(after);
          if (immediate == Style::kKeep) immediate = DirectLocalCompletion(id,br->target,after);
        }
        // Lifted arms are reconsidered as a pair after dispatch recovery.
        if (test && !Simple(owner) && immediate == Style::kKeep) continue;
        if (immediate == Style::kKeep && next[id.value]==after) {
          // A sole redundant transfer leaves an empty arm. Keep the
          // original predicate and its polarity, eliding only that arm.
          if (test && test->alternate && Simple(owner) && OnlyExit(p,br->target) &&
              tree.capture_scope != Get<BlockStmt>(p)->scope && protected_transfers) {
            const auto other = p == *test->alternate ? test->consequent : *test->alternate;
            if (Simple(other) && !facts[other.value].captures_break)
              Row(owner).branch = p == *test->alternate ? Style::kDropElse : Style::kInvert;
          }
          Row(id).omit_break=true;
        } else {
          auto result = immediate != Style::kKeep ? immediate : SuccessorReturn(after);
          if (result == Style::kKeep) result = DirectLocalCompletion(id,br->target,after);
          const bool constant = result != Style::kReturnLocal && result != Style::kThrowLocal;
          if (result == Style::kKeep) continue;
          auto ancestor=p;
          while (ancestor!=br->target && ancestor!=tree.body && Clear(ancestor)) {
            // A literal completion cannot throw into a handler. In a
            // protected arm keep finally and iterator close as barriers.
            if (!Get<BlockStmt>(ancestor) && !Get<IfStmt>(ancestor)) {
              const auto* protect = Get<TryStmt>(ancestor);
              if (!constant || !CallableReturn() || !protect || protect->finalizer) break;
            }
            ancestor=facts[ancestor.value].parent;
          }
          if (ancestor!=br->target) continue;
          Row(id).branch=result;
          if (!constant) {
            Link(id,after);
            facts[after.value].copied_read = true;
          }
        }
        ++removed[br->label->value];
      } else if (Get<TryStmt>(id) || Loop(id) || Get<SwitchStmt>(id) || Get<SwitchCaseStmt>(id)) {
        const auto* protect=Get<TryStmt>(id);
        if (protect && protect->handler && !protect->finalizer) has_catch = true;
        // A normal completion is not caught. Without finally, a tail
        // jump in either arm has exactly the try statement's successor.
        const auto after=protect && !protect->finalizer && Clear(id) ? next[id.value] : id;
        StatementChildren(tree,id,[&](StmtId child) { next[child.value]=after; });
      }
    }
    // Preserve the original success/failure split before introducing
    // any match flag for the catch transfer.
    if (has_catch) TrySuccessStores(uses,removed,next);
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
  // Two alternative completions may evaluate the same sequence. Compare
  // the emitted operands, not the property spelling alone. Member reads
  // can throw or invoke getters: never hoist, replay or reorder them.
  bool SameCompletionOperand(ExprId a, ExprId b) const {
    while (OriginalOperand(a) && OriginalOperand(b)) {
      const auto& x = tree.expressions[a.value].expression;
      const auto& y = tree.expressions[b.value].expression;
      if (x.index() != y.index()) return false;
      if (const auto* literal = std::get_if<TreeLiteral>(&x))
        return *literal == std::get<TreeLiteral>(y);
      if (const auto* read = std::get_if<SymbolExpr>(&x))
        return ReadsStoredResult(a,read->symbol) && ReadsStoredResult(b,read->symbol);
      if (const auto* self = std::get_if<ThisExpr>(&x))
        return self->owner == std::get<ThisExpr>(y).owner;
      const auto* member = std::get_if<MemberExpr>(&x);
      if (!member || member->lookup != analysis::PropertyLookup::kObject) return false;
      const auto& other = std::get<MemberExpr>(y);
      if (member->lookup != other.lookup || member->key.index() != other.key.index()) return false;
      if (const auto* key = std::get_if<ComputedKey>(&member->key)) {
        // Keep ToPropertyKey and GetValue at the shared completion.
        // Only an unchanged binding or a bit-identical literal can
        // witness a computed key. Never equate two calls by spelling.
        const auto lhs = key->expression, rhs = std::get<ComputedKey>(other.key).expression;
        if (!OriginalOperand(lhs) || !OriginalOperand(rhs)) return false;
        const auto& operand = tree.expressions[lhs.value].expression;
        if (const auto* name = std::get_if<SymbolExpr>(&operand)) {
          if (!ReadsStoredResult(lhs,name->symbol) || !ReadsStoredResult(rhs,name->symbol)) return false;
        } else if (const auto* literal = std::get_if<TreeLiteral>(&operand)) {
          const auto* second = std::get_if<TreeLiteral>(&tree.expressions[rhs.value].expression);
          if (!second || *literal != *second) return false;
        } else return false;
      } else if (member->key != other.key) return false;
      a = member->base;
      b = other.base;
    }
    return false;
  }
  const CallExpr* CompletionCall(StmtId id) const {
    const auto* action = Get<ExpressionStmt>(id);
    if (!action || !OriginalOperand(action->expression)) return nullptr;
    const auto* call = std::get_if<CallExpr>(&tree.expressions[action->expression.value].expression);
    return call && call->reference == CallReference::kMember && !call->array_arguments &&
        std::holds_alternative<MemberExpr>(tree.expressions[call->callee.value].expression)
        ? call : nullptr;
  }
  // L: { K: { ... } cleanup; return v; } cleanup; return v;
  // The inner completion either throws or returns. Replacing it with
  // fallthrough reaches the other copy without crossing any executable
  // statement, handler, loop or binding. TailLabels can then thread K to L.
  bool SharedCompletion(StmtId id, const BlockStmt& list) const {
    const auto n = list.child_count;
    if (n < 3 || !Simple(id) || !facts[id.value].plain_scope ||
        facts[id.value].projected_declaration || tree.capture_scope == list.scope) return false;
    const auto* nested = Get<BlockStmt>(At(list,0));
    if (!nested || !nested->label) return false;
    const auto parent = facts[id.value].parent;
    const auto* outer = Get<BlockStmt>(parent);
    if (!outer || outer->child_count != n || At(*outer,0) != id || !Simple(parent)) return false;
    for (auto k = n-1; k; --k) {
      const auto a = At(list,k), b = At(*outer,k);
      if (!Simple(a) || !Simple(b) || Row(a).omit_snapshot || Row(b).omit_snapshot ||
          Row(a).guard != ReadableGuard::kNone || Row(b).guard != ReadableGuard::kNone) return false;
      if (k == n-1) {
        const auto* x = Get<ReturnStmt>(a);
        const auto* y = Get<ReturnStmt>(b);
        if (!x || !y || x->implicit_receiver || y->implicit_receiver ||
            x->without_await != y->without_await || bool(x->value) != bool(y->value) ||
            (x->value && !SameCompletionOperand(*x->value,*y->value))) return false;
        continue;
      }
      const auto* x = CompletionCall(a);
      const auto* y = CompletionCall(b);
      if (!x || !y || x->arguments.count != y->arguments.count ||
          !SameCompletionOperand(x->callee,y->callee)) return false;
      for (std::uint32_t j = 0; j < x->arguments.count; ++j)
        if (!SameCompletionOperand(tree.arguments[x->arguments.first+j],
                                   tree.arguments[y->arguments.first+j])) return false;
    }
    return true;
  }
  // Follow only normal tails of an existing live label. Each walk
  // stops at nested labels, so no two roots scan the same sibling list.
  // No expressions or declarations move across a lexical boundary.
  bool ForwardingBlock(StmtId id) const {
    return Simple(id) || (Row(id).branch == Style::kDetached && Clear(id));
  }
  bool TailLabels(StmtId root, const std::pmr::vector<std::uint32_t>& uses,
                  const std::pmr::vector<std::uint32_t>& removed,
                  std::pmr::vector<StmtId>& destinations, std::pmr::vector<StmtId>& pending) {
    bool found = false;
    pending.clear();
    pending.push_back(root);
    while (!pending.empty()) {
      const auto id = pending.back();
      pending.pop_back();
      if (const auto* list = Get<BlockStmt>(id)) {
        if (!list->child_count || !ForwardingBlock(id)) continue;
        if (id != root && list->label) {
          const auto key = list->label->value;
          if (uses[key] > removed[key] && !Row(id).omit_label) {
            destinations[key] = root;
            found = true;
            continue;
          }
          // An already retired label no longer starts its own walk.
          // Continue down its printed tail, keeping lexical scopes intact.
        }
        if (Row(id).branch == Style::kDetached) {
          pending.push_back(At(*list,0));
          continue;
        }
        for (auto n = list->child_count; n; --n) {
          const auto last = At(*list,n-1);
          if (Hidden(last) || Row(last).branch == Style::kSharedStore ||
              Row(last).branch == Style::kSharedCompletion ||
              (Get<BreakStmt>(last) && Row(last).omit_break)) continue;
          if (Get<BlockStmt>(last) || Get<IfStmt>(last) || Get<TryStmt>(last))
            pending.push_back(last);
          break;
        }
      } else if (!Simple(id)) {
        continue;
      } else if (const auto* test = Get<IfStmt>(id)) {
        pending.push_back(test->consequent);
        if (test->alternate) pending.push_back(*test->alternate);
      } else if (const auto* protect = Get<TryStmt>(id);
                 protected_transfers && protect && !protect->finalizer) {
        // Neither normal fallthrough nor break invokes a catch handler.
        pending.push_back(protect->body);
        if (protect->handler) pending.push_back(protect->handler->body);
      }
    }
    return found;
  }
  static bool ReplacedTransfer(Style style) {
    return style == Style::kLoopExit || style == Style::kBreakAtJoin || style == Style::kContinue ||
        style == Style::kReturn || style == Style::kReturnLocal || style == Style::kThrowLocal ||
        style == Style::kReturnTrue ||
        style == Style::kReturnFalse || style == Style::kReturnNull;
  }
  // The guard printer elides the entire arm. Its jump may have no
  // individual omission yet, but its reference was already retired.
  bool ConsumedGuard(StmtId edge, StmtId label) const {
    const auto arm = facts[edge.value].parent;
    if (arm == tree.body) return false;
    const auto owner = facts[arm.value].parent;
    const auto* test = Get<IfStmt>(owner);
    if (!test || Row(owner).branch != Style::kGuardSuffix ||
        (test->consequent != arm && test->alternate != arm) || !ExitTo(edge,label)) return false;
    const auto* body = Get<BlockStmt>(arm);
    if (!body || body->label || !Simple(arm) || !facts[arm.value].plain_scope) return false;
    const auto end = BeforeBoundaries(*body,body->child_count);
    return end && At(*body,end-1) == edge && !BeforeBoundaries(*body,end-1);
  }
  // Only forward when each original reference has an explicit disposition.
  bool ForwardableSources(StmtId label, std::span<const StmtId> edges, unsigned retired) const {
    for (auto edge : edges) {
      const auto& row = Row(edge);
      const bool guard = ConsumedGuard(edge,label);
      if (!guard && ExitTo(edge,label)) continue;
      if (!retired || !(guard || row.omit_break || row.plain_break || ReplacedTransfer(row.branch)))
        return false;
      --retired;
    }
    return !retired;
  }
  // The initial closed bit describes the input tree. A projected match
  // write or an omitted transfer can now complete normally. Recheck the
  // actual retained tails before removing a forwarding instruction.
  bool ForwardTailClosed(StmtId tail, std::pmr::vector<StmtId>& pending) const {
    pending.clear();
    pending.push_back(tail);
    while (!pending.empty()) {
      const auto id = pending.back();
      pending.pop_back();
      const auto& row = Row(id);
      if (!facts[id.value].closed || row.omit_break || row.omit_continue || !Clear(id)) return false;
      if (Get<BreakStmt>(id)) {
        if (row.branch != Style::kKeep && row.branch != Style::kForwardExit &&
            !ReplacedTransfer(row.branch)) return false;
        continue;
      }
      if (!Simple(id)) return false;
      if (const auto* list = Get<BlockStmt>(id)) {
        if (list->label) return false;
        const auto completion = CompletionSite(*list);
        if (!completion) return false;
        pending.push_back(*completion);
      } else if (const auto* test = Get<IfStmt>(id)) {
        if (!test->alternate) return false;
        pending.push_back(test->consequent);
        pending.push_back(*test->alternate);
      } else if (!Get<ReturnStmt>(id) && !Get<ThrowStmt>(id) && !Get<ContinueStmt>(id)) return false;
    }
    return true;
  }
  // Resolve the same physical successor during discovery and retirement.
  // Binding boundaries retain their positions in the original list.
  std::optional<StmtId> ForwardingSite(StmtId id) const {
    const auto parent = facts[id.value].parent;
    const auto* list = Get<BlockStmt>(parent);
    if (!list || !Simple(parent)) return {};
    const auto end = BeforeBoundaries(*list,list->child_count);
    if (end < 2) return {};
    const auto prior = BeforeBoundaries(*list,end-1);
    if (!prior || At(*list,prior-1) != id) return {};
    return At(*list,end-1);
  }
  // inner: { ... break inner ... } break outer;
  // The second edge is the only successor of the first. Reuse the label
  // index, threading only to an already live lexical destination.
  void ForwardExits(std::pmr::vector<std::uint32_t>& uses,
                    std::pmr::vector<std::uint32_t>& removed,
                    std::pmr::vector<StmtId>& destinations, std::pmr::vector<StmtId>& duplicates,
                    IncomingExits& incoming, std::pmr::vector<StmtId>& pending) {
    if (uses.size() < 2 || !tree.native_capture_slots.empty()) return;
    // Discover all copies before editing any of them. A middle tail
    // can be both the surviving copy of one pair and the redundant copy
    // of the next pair. Label allocation order is immaterial.
    duplicates.clear();
    for (const auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label) continue;
      const auto key = block->label->value;
      if (SharedStoreTail(id,*block) || (uses[key] > removed[key] && SharedCompletion(id,*block)))
        duplicates.push_back(id);
    }
    for (const auto id : duplicates) {
      const auto& block = *Get<BlockStmt>(id);
      const auto jump = At(block,block.child_count-1);
      if (Get<ReturnStmt>(jump)) {
        for (std::uint32_t k = 1; k < block.child_count; ++k)
          Row(At(block,k)).branch = Style::kSharedCompletion;
        continue;
      }
      Row(At(block,block.child_count-2)).branch = Style::kSharedStore;
      Row(jump).omit_break = true;
      ++removed[Get<BreakStmt>(jump)->label->value];
    }
    destinations.assign(uses.size(),tree.body);
    bool found = false;
    for (const auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label || !block->child_count || !ForwardingBlock(id) || Row(id).omit_label ||
          uses[block->label->value] <= removed[block->label->value]) continue;
      found |= TailLabels(id,uses,removed,destinations,duplicates);
      const auto site = ForwardingSite(id);
      if (!site) continue;
      const auto end = *site;
      const auto* br = Get<BreakStmt>(end);
      if (!br || !br->label || !Simple(end) || Row(end).plain_break || Row(end).omit_break ||
          !Get<BlockStmt>(br->target) || !ForwardingBlock(br->target) || Row(br->target).omit_label ||
          uses[br->label->value] == removed[br->label->value]) continue;
      destinations[block->label->value] = br->target;
      found = true;
    }
    if (!found) return;
    // Discard ambiguous links before compressing paths through them.
    // A retired source may reach the forwarding statement normally.
    // Only consider removing that statement for wholly redirected labels.
    duplicates.clear();
    for (const auto id : tree.labels) {
      const auto* block = Get<BlockStmt>(id);
      if (!block || !block->label) continue;
      const auto key = block->label->value;
      if (destinations[key] == tree.body) continue;
      const bool detached = Row(id).branch == Style::kDetached;
      if (!removed[key] && !detached) {
        if (auto tail = CompletionSite(*block); tail && facts[tail->value].closed)
          duplicates.push_back(id);
        continue;
      }
      const auto edges = IndexedEdges(key,uses.size(),incoming);
      // The reverse index contains physical edges only. A relocation
      // can add one synthetic edge, retired or still printed, never both.
      const bool synthetic = detached && edges.size()+1 == uses[key];
      const bool live = facts[id.value].suffix_completion == Style::kDetached;
      const unsigned retired = synthetic && !live;
      if (edges.size()+unsigned(synthetic) != uses[key] || (live && !synthetic) ||
          removed[key] < retired || !ForwardableSources(id,edges,removed[key]-retired)) {
        destinations[key] = tree.body;
        continue;
      }
      for (auto edge : edges)
        if (ConsumedGuard(edge,id)) Row(edge).omit_break = true;
    }
    // Each edge goes to a strict ancestor. Compress these acyclic paths
    // once, independently of the order in which labels were allocated.
    const auto next = [&](StmtId id) -> StmtId& {
      return destinations[Get<BlockStmt>(id)->label->value];
    };
    for (auto& destination : destinations) {
      if (destination == tree.body || next(destination) == tree.body) continue;
      auto root = destination;
      while (next(root) != tree.body) root = next(root);
      auto at = destination;
      while (at != root) {
        const auto successor = next(at);
        next(at) = root;
        at = successor;
      }
      destination = root;
    }
    for (const auto edge : transfers) {
      const auto* br = Get<BreakStmt>(edge);
      if (!br || !br->label || !Simple(edge) || Row(edge).omit_break || Row(edge).plain_break) continue;
      const auto target = destinations[br->label->value];
      if (target == tree.body) continue;
      Row(edge).branch = Style::kForwardExit;
      Link(edge, target);
      ++removed[br->label->value];
      ++uses[Get<BlockStmt>(target)->label->value];
    }
    for (const auto id : tree.labels) {
      if (facts[id.value].suffix_completion != Style::kDetached) continue;
      const auto key = Get<BlockStmt>(id)->label->value;
      const auto target = destinations[key];
      if (target == tree.body) continue;
      Link(id,target);
      facts[id.value].suffix_completion = Style::kDetachedForward;
      ++removed[key];
      ++uses[Get<BlockStmt>(target)->label->value];
    }
    // Leave the forwarding statement in place on normal completion.
    // If every source was redirected and the original tail is abrupt,
    // even the forwarding statement itself is unreachable.
    for (const auto id : duplicates) {
      const auto* block = Get<BlockStmt>(id);
      const auto key = block->label->value;
      if (uses[key] != removed[key]) continue;
      // A shared lexical tail has no forwarding instruction to remove.
      const auto site = ForwardingSite(id);
      const auto tail = CompletionSite(*block);
      if (!site || !tail) continue;
      const auto end = *site;
      const auto* transfer = Get<BreakStmt>(end);
      if (!transfer || !transfer->label || Row(end).omit_break || Row(end).plain_break ||
          !(Row(end).branch == Style::kForwardExit ? out.continuation[end.value] == destinations[key]
              : Simple(end) && transfer->target == destinations[key]) ||
          !ForwardTailClosed(*tail,pending)) continue;
      Row(end).omit_break = true;
      ++removed[Get<BlockStmt>(destinations[key])->label->value];
    }
  }
  // if (test) { effect; break; } break;  Keep the effect conditional
  // and share the final transfer. Both exits must already have the same
  // loop semantics, including any match write, in the same lexical list.
  void ShareLoopTail(StmtId tail, Style style) {
    const auto owner = facts[tail.value].parent;
    const auto* list = Get<BlockStmt>(owner);
    if (!list || list->child_count < 2 || !Simple(owner) || Row(tail).omit_break ||
        At(*list,list->child_count-1) != tail) return;
    const auto id = At(*list,list->child_count-2);
    const auto* branch = Get<IfStmt>(id);
    if (!branch || branch->alternate || !Simple(id)) return;
    const auto* arm = Get<BlockStmt>(branch->consequent);
    if (!arm || arm->label || arm->child_count < 2 || !Simple(branch->consequent)) return;
    const auto edge = At(*arm,arm->child_count-1);
    const auto* jump = Get<BreakStmt>(edge);
    if (!jump || jump->target != Get<BreakStmt>(tail)->target ||
        Row(edge).branch != style || Row(edge).omit_break) return;
    for (unsigned i=0; i+1<arm->child_count; ++i) {
      const auto action = At(*arm,i);
      if (!Simple(action) || !(Get<ExpressionStmt>(action) || Get<DebuggerStmt>(action))) return;
    }
    Row(edge).omit_break = true;
  }
  // A kLoopExit inside a final loop can still reach the common successor.
  // A kBreakAtJoin bypasses it entirely.
  static bool BypassesJoin(Style style) {
    return style != Style::kLoopExit && ReplacedTransfer(style);
  }
  // Once label accounting is final, reuse its counts to distinguish
  // copied transfers from guards and other rewrites that still fall through.
  void RetireAbruptJoins(std::pmr::vector<std::uint32_t>& uses,
                         const std::pmr::vector<std::uint32_t>& removed,
                         std::pmr::vector<StmtId>& pending, bool has_loop) {
    const bool selectors = has_loop && protected_transfers && !bindings.scope_uses.empty();
    for (const auto edge : transfers) {
      const auto style = Row(edge).branch;
      if (style == Style::kKeep || style == Style::kRelocateJoin) {
        if (selectors && !Row(edge).omit_break) FoldLoopSelector(edge,uses,removed);
        continue;
      }
      if (style == Style::kMatchBreak || style == Style::kLoopExit) {
        if (protected_transfers) ShareLoopTail(edge,style);
        continue;
      }
      if (!BypassesJoin(style)) continue;
      const auto& jump = *Get<BreakStmt>(edge);
      if (jump.label) --uses[jump.label->value];
    }
    for (const auto target : tree.labels) {
      const auto* block = Get<BlockStmt>(target);
      if (!block || !block->label || !block->child_count || !Row(target).omit_label ||
          facts[target.value].suffix_completion == Style::kDetachedForward ||
          uses[block->label->value] != unsigned(facts[target.value].suffix_completion != Style::kKeep)) continue;
      const auto tail = At(*block, block->child_count - 1);
      if (!facts[tail.value].closed && facts[target.value].suffix_completion == Style::kKeep) continue;
      const auto parent = facts[target.value].parent;
      const auto* list = Get<BlockStmt>(parent);
      if (!list || list->child_count < 2 || !Simple(parent) ||
          At(*list, list->child_count - 2) != target) continue;
      const auto end = At(*list, list->child_count - 1);
      // A local read requires both a copied occurrence of this exact
      // return and the same no-fallthrough proof as a copied literal.
      if (Get<ThrowStmt>(end) && facts[end.value].copied_read && Simple(end) &&
          (facts[target.value].suffix_completion == Style::kDetachedThrow ||
           (!Row(target).Detached() && ForwardTailClosed(tail,pending)))) {
        Row(end).branch = Style::kDeadReturn;
      } else if (CallableReturn() && (ReturnStyle(end) != Style::kKeep ||
          (Get<ReturnStmt>(end) && facts[end.value].copied_read && Simple(end)))) {
        Row(end).branch = Style::kDeadReturn;
      } else if (Get<BreakStmt>(end) && SuccessorReturn(end) != Style::kKeep &&
                 !Row(target).Detached() && ForwardTailClosed(tail,pending)) {
        // The forwarding jump itself became a return. All incoming
        // breaks were already replaced, and the final arm still cannot
        // fall through. Keep its source boundary without a second return.
        Row(end).omit_break = true;
      } else if (const auto* stop = Get<BreakStmt>(end); stop && !stop->label &&
                 Simple(end) && Loop(stop->target)) {
        Row(end).omit_break = true;
      } else if (const auto* advance = Get<ContinueStmt>(end); advance && !advance->label &&
                 Simple(end) && Loop(advance->target)) {
        Row(end).omit_continue = true;
      }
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
  // A normal exit from either arm of the last decision inherits the
  // enclosing completion. Follow only verified statement-list edges.
  // Never cross a handler, loop, labelled exit or detached continuation.
  void TailDecisions(std::pmr::vector<StmtId>& pending, StmtId id, Style transfer,
                     std::uint32_t first = 0,
                     std::optional<std::uint32_t> limit = {}) {
    if (limit && transfer == Style::kNextIteration) {
      if (loops.tail_starts[id.value] != limit || Row(id).branch != Style::kKeep ||
          bindings.omitted[id.value] || loops.initializer_owners[id.value] ||
          (!nullish.statement_projections.empty() && nullish.statement_projections[id.value]) ||
          nullish.Omission(id)) return;
    } else if (!Simple(id)) return;
    pending.clear();
    pending.push_back(id);
    while (!pending.empty()) {
      id = pending.back();
      pending.pop_back();
      const auto* list = Get<BlockStmt>(id);
      if (!list || list->label || !list->child_count || facts[id.value].depth < 3) continue;
      auto end = limit.value_or(list->child_count);
      if (id == tree.body) {
        const auto completion = ImplicitTailCompletion(tree);
        if (!completion || !Simple(completion->statement)) return;
        --end;
      }
      // Reuse the latch proof from the projection pass. Only the
      // iteration completion can cross a retired continue. An implicit
      // function return never inherits that target.
      while (end > first) {
        const auto last = At(*list,end-1);
        if (!(transfer == Style::kLeaveSwitch ? BindingBoundary(last) : Hidden(last)) &&
            !(transfer == Style::kNextIteration && Row(last).omit_continue &&
            Simple(last) && Get<ContinueStmt>(last))) break;
        --end;
      }
      const auto begin = first;
      first = 0;
      limit.reset();
      if (end <= begin) continue;
      const auto test = At(*list,end-1);
      const auto* branch = Get<IfStmt>(test);
      if (!branch || !Clear(test)) continue;
      auto& row = Row(test);
      if (row.join_next || row.join_previous) continue;
      if (branch->alternate && (row.branch == Style::kKeep ||
          row.branch == Style::kEndThen || row.branch == Style::kEndElse)) {
        const auto inherit = [&](StmtId arm, bool else_position) {
          const auto* block = Get<BlockStmt>(arm);
          if (!block || block->label || facts[arm.value].depth < 3 ||
              facts[arm.value].suffix_completion != Style::kKeep || !Clear(arm) ||
              Row(arm).join_next || Row(arm).join_previous ||
              (Row(arm).branch != Style::kKeep && Row(arm).branch != Style::kFlat)) return;
          // A bare else-if is one grammar statement. It cannot contain
          // the sibling statements introduced by an early completion.
          if (else_position) {
            bool preceding = false;
            for (std::uint32_t i = 0; i < block->child_count; ++i) {
              if (BoundaryOnlyExpression(tree,bindings,nullish,loops,At(*block,i))) continue;
              if (preceding) { pending.push_back(arm); return; }
              preceding = true;
            }
            return;
          }
          pending.push_back(arm);
        };
        if (row.branch != Style::kEndThen) inherit(branch->consequent, false);
        if (row.branch != Style::kEndElse) inherit(*branch->alternate, row.branch == Style::kKeep);
        continue;
      }
      const auto action = SingleArm(*branch,row.branch);
      if (!action) continue;
      const auto arm = action->body;
      const auto* body = Get<BlockStmt>(arm);
      if (!body || body->label || !Simple(arm) || facts[arm.value].depth < 2) continue;
      row.branch = transfer;
      row.exit_in_alternate = action->inverted;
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
      pending.push_back(arm);
    }
  }
  void CompletionGuards(std::pmr::vector<StmtId>& pending) {
    if (facts[tree.body.value].depth < 5 || !tree.native_capture_slots.empty()) return;
    if (!IsGeneratorCallable(tree.callable) && tree.callable != CallableKind::kBaseConstructor &&
        tree.callable != CallableKind::kDerivedConstructor)
      TailDecisions(pending,tree.body,Style::kFallthroughReturn);
    for (auto id : order) {
      if (facts[id.value].depth < 3 || !Simple(id)) continue;
      if (const auto* dispatch = Get<SwitchStmt>(id)) {
        // Only the final clause has implicit switch completion. Earlier
        // clauses must carry an actual break to this owner. A fallthrough
        // into another clause is not a switch exit, even for default.
        const auto* cases = Get<BlockStmt>(dispatch->body);
        if (!protected_transfers || !cases || !Simple(dispatch->body)) continue;
        for (unsigned i = 0; i < cases->child_count; ++i) {
          const auto clause = At(*cases,i);
          const auto* item = Get<SwitchCaseStmt>(clause);
          if (!item || !Simple(clause) || facts[item->body.value].depth < 3) continue;
          const auto* body = Get<BlockStmt>(item->body);
          if (!body || body->label || !Simple(item->body)) continue;
          auto end = BeforeBoundaries(*body,body->child_count);
          if (!end) continue;
          const auto last = At(*body,end-1);
          if (const auto* exit = Get<BreakStmt>(last)) {
            if (exit->target != id || !Simple(last) ||
                (exit->label && !Row(last).plain_break) ||
                (Row(last).omit_break && i+1 != cases->child_count)) continue;
            --end;
          } else if (i+1 != cases->child_count) continue;
          if (end) TailDecisions(pending,item->body,Style::kLeaveSwitch,0,end);
        }
        continue;
      }
      if (!Loop(id)) continue;
      if (const auto* loop = Get<LoopStmt>(id)) {
        // The verified for-update still executes on continue. Inspect
        // only the exact printed body between header and update.
        const auto* syntax = loops.conditions.empty() || !loops.conditions[id.value]
            ? nullptr : &*loops.conditions[id.value];
        const auto body = syntax ? syntax->body.value_or(syntax->header) : loop->body;
        const auto first = syntax && !syntax->body ? syntax->header_count : 0U;
        std::optional<std::uint32_t> update;
        if (!loops.transitions.empty() && loops.transitions[id.value]) {
          const auto& transition = *loops.transitions[id.value];
          if (!syntax || transition.block != body) continue;
          update = transition.first;
        }
        TailDecisions(pending,body,Style::kNextIteration,first,update);
      } else if (const auto* loop = Get<ForInStmt>(id)) TailDecisions(pending,loop->body,Style::kNextIteration);
      else if (const auto* loop = Get<ForOfStmt>(id); loop->lowering == ForOfLowering::kLanguage)
        TailDecisions(pending,loop->body,Style::kNextIteration);
    }
  }
  // Guards are selected in ownership order. A newly split decision may
  // invalidate its parent's single-statement else. Reconsider only this
  // chain of owners, stopping at the first normal path to the suffix.
  void PropagateGuard(StmtId decision) {
    while (decision != tree.body) {
      const auto arm = facts[decision.value].parent;
      if (arm == tree.body || !facts[arm.value].plain_scope || !Simple(arm)) return;
      const auto owner = facts[arm.value].parent;
      const auto* branch = Get<IfStmt>(owner);
      if (!branch || !branch->alternate || !Clear(owner)) return;
      auto& row = Row(owner);
      const bool flipped = row.branch == Style::kFlipChain;
      if ((!flipped && row.branch != Style::kKeep) || row.join_next || row.join_previous ||
          arm != (flipped ? branch->consequent : *branch->alternate)) return;
      const auto sibling = flipped ? *branch->alternate : branch->consequent;
      const auto* opposite = Get<BlockStmt>(sibling);
      if (!opposite || opposite->label || !Simple(sibling) ||
          !facts[sibling.value].terminal || facts[sibling.value].captures_break) return;
      const auto container = facts[owner.value].parent;
      if (!Get<BlockStmt>(container) || (!Simple(container) && Row(container).branch != Style::kFlat))
        return;
      const auto& block = *Get<BlockStmt>(arm);
      if (block.label || facts[arm.value].projected_declaration || StructuralScope(tree,arm)) return;
      for (unsigned i = 0; i < block.child_count; ++i) {
        const auto child = At(block,i);
        if (child != decision && !BoundaryOnlyExpression(tree, bindings, nullish, loops, child))
          return;
      }
      // The other arm always returns or throws. Closing its conditional
      // here preserves the selected predicate polarity and the exact
      // evaluation point of every operand in the continuing list.
      row.branch = flipped ? Style::kEndElse : Style::kEndThen;
      Row(arm).branch = Style::kFlat;
      decision = owner;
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
        if (RequiresElseBlock(Row(c).branch)) PropagateGuard(c);
      }
    }
  }
};

// Used only for strict comparisons already accepted by dispatch recovery.
// Each leaf of a logical condition can have its own operand order.
inline bool CaseSelectorOnRight(const FunctionTree& tree, ExprId condition) {
  if (const auto* negation = std::get_if<UnaryExpr>(&tree.expressions[condition.value].expression))
    condition = negation->operand;
  const auto* cmp = std::get_if<BinaryExpr>(&tree.expressions[condition.value].expression);
  if (!cmp || !std::holds_alternative<SymbolExpr>(tree.expressions[cmp->right.value].expression))
    return false;
  const auto& key = tree.expressions[cmp->left.value].expression;
  return std::holds_alternative<TreeLiteral>(key) || std::holds_alternative<MemberExpr>(key);
}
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
  // An OR of strict comparisons maps to consecutive case labels. Only
  // the first leaf can initialize the selector. All other leaves must
  // observe that same storage with no intervening effects.
  mutable std::pmr::vector<ExprId> alternatives;
  std::optional<SymbolId> Selector(const IfStmt& branch, bool head = false, bool negative = false) const {
    if (negative) return Comparison(branch.condition,head,true);
    return CaseSequence(branch.condition,head,false);
  }
  // A conjunction of strict misses enters the ladder only if none of
  // the head keys match. Preserve the original short-circuit order.
  std::optional<SymbolId> CaseSequence(ExprId id, bool head, bool misses) const {
    if (!std::holds_alternative<LogicalExpr>(tree.expressions[id.value].expression))
      return Comparison(id,head,misses);
    alternatives.clear();
    std::optional<SymbolId> key;
    for (;;) {
      while (const auto* either = std::get_if<LogicalExpr>(&tree.expressions[id.value].expression)) {
        if (either->operation != (misses ? TreeLogical::kAnd : TreeLogical::kOr) || !control.OriginalOperand(id)) return {};
        alternatives.push_back(either->right);
        id = either->left;
      }
      bool reverse = false;
      const auto current = Comparison(id,head && !key,misses,&reverse);
      if (!current || (key && current != key)) return {};
      if (reverse) {
        auto& orientation = control.out.reversed_case_operands;
        if (orientation.empty()) orientation.resize(tree.expressions.size());
        orientation[id.value] = true;
      }
      key = current;
      if (alternatives.empty()) return key;
      id = alternatives.back();
      alternatives.pop_back();
    }
  }
  // Inspect a single verified forwarding edge, retaining the original
  // operand in the printer so its evaluation and source span stay in place.
  // The selector itself must never be forwarded by this rule.
  template<class... Allowed>
  std::optional<ExprId> CaseOperand(ExprId id) const {
    if ((!bindings.transports.empty() && bindings.transports[id.value]) ||
        (!nullish.projections.empty() && nullish.projections[id.value]) ||
        (!nullish.expression_prefixes.empty() && nullish.expression_prefixes[id.value])) return {};
    const auto replacement = bindings.replacements[id.value];
    if (!replacement) return id;
    if (!std::holds_alternative<SymbolExpr>(tree.expressions[id.value].expression) ||
        !control.OriginalOperand(*replacement) ||
        !(std::holds_alternative<Allowed>(tree.expressions[replacement->value].expression) || ...)) return {};
    return replacement;
  }
  std::optional<SymbolId> Comparison(ExprId id, bool head, bool negative,
                                     bool* reverse = nullptr) const {
    const auto predicate = InspectStrictPredicate(tree, id);
    if (!predicate || predicate->true_on_equal == negative || !control.OriginalOperand(id)) return {};
    if (predicate->comparison != id && !control.OriginalOperand(predicate->comparison)) return {};
    id = predicate->comparison;
    const auto* cmp = predicate->operands;
    // Only a plain inert read of closed storage can move ahead of
    // a getter. Never move an assignment or an observable selector.
    BinaryExpr oriented;
    if (CaseSelectorOnRight(tree,id)) {
      if (reverse) *reverse = true;
      oriented = {cmp->operation,cmp->right,cmp->left};
      cmp = &oriented;
    }
    if (!control.OriginalOperand(cmp->left)) return {};
    // Forwarding is already proved by the binding pass. Inspect the
    // actual producer while keeping the original operand as the case
    // evaluation site. Reentrant keys still need closed selector storage.
    const auto operand = CaseOperand<MemberExpr, SymbolExpr, TreeLiteral>(cmp->right);
    if (!operand) return {};
    const auto& left = tree.expressions[cmp->left.value].expression;
    SymbolId binding;
    if (const auto* read = std::get_if<SymbolExpr>(&left)) {
      if (read->loading != analysis::ModuleLoading::kOrdinary ||
          read->domain != analysis::ModuleDomain::kOrdinary || read->approximate_import ||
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
    if (const auto* name = std::get_if<SymbolExpr>(&right);
        name && name->loading == analysis::ModuleLoading::kOrdinary && !bindings.literals.empty()) {
      if (bindings.ReadLiteral(*operand,name->symbol)) {
        if (bindings.evaluations[operand->value] == ExpressionEvaluation::kInert) return binding;
      } else if (name->domain == analysis::ModuleDomain::kOrdinary && !name->approximate_import) {
        // A declarative read can throw on TDZ, but the case evaluates it
        // at exactly the original miss. On success neither the read nor
        // strict comparison can change the selector before the next test.
        // Only the selector read is elided. Never cache the case value.
        const auto source = bindings.ReadBinding(*operand,name->symbol);
        if (source != binding && source == name->symbol) {
          switch (tree.symbols[source.value].kind) {
            case BindingKind::kLocal:
            case BindingKind::kParameter:
            case BindingKind::kCompilerTemporary:
            case BindingKind::kCapture:
            case BindingKind::kCaptureRequirement:
            case BindingKind::kCatchParameter:
            case BindingKind::kClassInner:
            case BindingKind::kFunctionSelf:
              return binding;
            case BindingKind::kModule:
              break;
          }
        }
      }
    }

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
        if (!control.OriginalOperand(key)) return {};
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
          call->array_arguments || !control.OriginalOperand(call->callee)) return {};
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
    // Binding recovery retains physical boundary entries on either
    // side. Only the unique executable statement may own the transfer.
    const auto end = control.BeforeBoundaries(*b,b->child_count);
    if (!end || control.BeforeBoundaries(*b,end-1)) return {};
    const auto jump = control.At(*b,end-1);
    return Transfer(jump) ? std::optional{jump} : std::nullopt;
  }
  // Only descend into subtrees that could lose a break to the new
  // switch. The processed prefix holds proven exits, the suffix is a
  // worklist. Neither the tree nor the output changes on a failed proof.
  bool CaseAction(StmtId action, StmtId end, std::pmr::vector<StmtId>& exits) const {
    if (control.Hidden(action)) return true;
    if (!control.Simple(action) || plan[action.value].omit_continue) return false;
    if (!control.facts[action.value].captures_break) {
      // Treat a nested loop or switch as an opaque action. Never claim
      // its breaks as case exits. A labelled edge into a retired suffix
      // still fails the complete reference census in the caller.
      return OwnsBreak(tree.statements[action.value].statement) ||
          control.Get<ExpressionStmt>(action) || control.Get<DebuggerStmt>(action) ||
          control.Get<ReturnStmt>(action) || control.Get<ThrowStmt>(action) ||
          control.Get<ContinueStmt>(action) || control.Get<IfStmt>(action) ||
          control.Get<BlockStmt>(action) || control.Get<TryStmt>(action);
    }
    auto kept = exits.size();
    exits.push_back(action);
    for (auto cursor = kept; cursor < exits.size(); ++cursor) {
      const auto id = exits[cursor];
      if (control.ExitTo(id,end)) {
        exits[kept++] = id;
        continue;
      }
      if (!control.Simple(id) || !(control.Get<BlockStmt>(id) || control.Get<IfStmt>(id) ||
          control.Get<TryStmt>(id))) return false;
      StatementChildren(tree,id,[&](StmtId child) {
        if (control.facts[child.value].captures_break) exits.push_back(child);
      });
    }
    exits.resize(kept);
    return true;
  }
  // L2: { L1: { L0: { if (x !== A) { if (x === B) break L0;
  // if (x === C) break L1; break L2; } a(); } b(); } c(); }
  // A hit enters one suffix and executes every later suffix. Require
  // exact lexical adjacency and account for every incoming edge before
  // publishing the switch. Each key is still evaluated only on a miss.
  void FallthroughCases(StmtId inner, const std::pmr::vector<std::uint32_t>& uses,
                        std::pmr::vector<std::uint32_t>& removed,
                        std::pmr::vector<StmtId>& run) const {
    using Style = ReadableBranch;
    const auto* first = control.Get<BlockStmt>(inner);
    if (!first || !first->label || first->child_count < 2) return;
    // A binding boundary retains an origin but contributes no edge.
    // Only the projected entry may own the preceding dispatch region.
    const auto projected_start = [&](const BlockStmt& block) {
      unsigned i = 0;
      while (i < block.child_count && control.BindingBoundary(control.At(block,i))) ++i;
      return i;
    };
    const auto start = projected_start(*first);
    if (first->child_count - start < 2) return;
    // A positive dispatch can be its own labelled region. A match on
    // its first group leaves that region for the first action. The
    // negative form instead enters an unlabelled ladder on a miss.
    const auto entry = control.At(*first,start);
    const auto* dispatch = control.Get<BlockStmt>(entry);
    const bool flat = dispatch && dispatch->label;
    const auto offset = flat ? projected_start(*dispatch) : 0U;
    if (flat && offset == dispatch->child_count) return;
    const auto head = flat ? control.At(*dispatch,offset) : entry;
    const auto* test = Branch(head);
    if (!test || test->alternate || !control.Simple(head)) return;
    const auto arm = flat ? entry : test->consequent;
    const auto* ladder = control.Get<BlockStmt>(arm);
    if (!ladder || (!flat && ladder->label) || ladder->child_count < 2 ||
        !control.Simple(arm) || !control.facts[arm.value].plain_scope) return;
    const auto refuse = [&]([[maybe_unused]] const char* reason, [[maybe_unused]] StmtId witness) {
#ifdef ABCD_TRACE_EXIT_RECOVERY
      control.out.exit_evidence[first->label->value].fallthrough = {reason,witness};
#endif
    };
    const auto key = CaseSequence(test->condition, true, !flat);
    if (!key) return refuse("selector",head);
    // Freeze the executable keys once. The second half of the same
    // scratch vector records the enclosing regions in closing order.
    run.clear();
    for (unsigned i = 0; i < ladder->child_count; ++i) {
      const auto child = control.At(*ladder,i);
      if (!control.BindingBoundary(child)) run.push_back(child);
    }
    if (run.size() < 2) return refuse("keys",arm);
    const auto keys = run.size();
    const auto last = run.back();
    const auto* tail = Branch(last);
    if (tail && !tail->alternate) return refuse("miss_arm",last);
    const auto miss = tail ? JumpOnly(*tail->alternate).value_or(*tail->alternate) : last;
    const auto* outside = Transfer(miss);
    const auto count = keys - (tail ? 0U : 1U);
    const auto* final_key = Branch(run[count-1]);
    const auto final_jump = final_key ? JumpOnly(final_key->consequent) : std::nullopt;
    if (!outside) {
      if (!control.Simple(miss)) return refuse("miss_layout",miss);
      if (tail) {
        const auto& facts = control.facts[miss.value];
        if (!control.Get<BlockStmt>(miss) || !facts.terminal || facts.captures_break) return refuse("miss_completion",miss);
      } else if (!control.Get<ReturnStmt>(miss) && !control.Get<ThrowStmt>(miss)) return refuse("miss_completion",miss);
      if (!final_key) return refuse("final_key",run[count-1]);
      if (!final_jump) return refuse("final_transfer",final_key->consequent);
    }
    // A miss sharing the final landing is an extra incoming edge, not
    // a jump past the switch. Do not drop the last test even when both
    // outcomes agree: evaluating its key can have observable effects.
    const bool common_miss = outside && final_jump &&
        Transfer(*final_jump)->target == outside->target;
    const bool skips_actions = outside && !common_miss;
    const auto end = skips_actions ? outside->target :
        control.facts[Transfer(*final_jump)->target.value].parent;
    if (!control.Get<BlockStmt>(end)) return refuse("target",end);
    std::pmr::vector<StmtId> exits(run.get_allocator());
    auto current = flat ? arm : inner;
    // Each region must own exactly one contiguous group of entries.
    // Using the full reference count also excludes any outside jumps.
    unsigned pos = 0;
    bool shared_follow = false;
    for (;;) {
      // A miss may terminate or enter the last action. If no action
      // bypasses it either, every normal path reaches the final landing.
      // Leave the parent and its entire suffix in place, including any
      // unrelated labels, declarations and cleanup in that suffix.
      if (!skips_actions && pos == count && current == end && exits.empty()) {
        shared_follow = true;
        break;
      }
      const auto* body = control.Get<BlockStmt>(current);
      if (!body || !body->label || body->child_count < 2 || !control.Simple(current) ||
          !control.facts[current.value].plain_scope || removed[body->label->value]) return refuse("region",current);
      const auto entries = uses[body->label->value];
      if (!entries) return refuse("unused",current);
      // Only action regions have a suffix. The dispatch block itself
      // is exhausted by the key census and the unmatched edge.
      if (current != arm) {
        const auto first_child = current == inner ? start : projected_start(*body);
        if (body->child_count - first_child < 2 ||
            (current != inner && control.At(*body,first_child) != run.back())) return refuse("adjacency",current);
        for (unsigned k = first_child + 1; k < body->child_count; ++k) {
          const auto action = control.At(*body,k);
          if (!CaseAction(action,end,exits)) return refuse("action",action);
        }
      }
      run.push_back(current);
      if (pos == count) {
        if (current != end || entries != exits.size() + unsigned(skips_actions) ||
            (skips_actions && !control.ExitTo(miss,current))) return refuse("miss_census",current);
        break;
      }
      const bool receives_miss = common_miss && current == outside->target;
      const auto hits = entries - unsigned(receives_miss);
      if (receives_miss && (!control.ExitTo(miss,current) || hits != count - pos))
        return refuse("miss_census",current);
      if (current == end || !hits || hits > count - pos) return refuse("case_census",current);
      for (unsigned k = 0; k < hits; ++k) {
        const auto item = run[pos++];
        const auto* match = Branch(item);
        if (!match || (match->alternate && item != last) || !control.Simple(item) ||
            (item != head && Selector(*match) != key)) return refuse("case_key",item);
        const auto jump = item == run[count-1] ? final_jump : JumpOnly(match->consequent);
        if (!jump || !control.ExitTo(*jump, current)) return refuse("case_transfer",item);
        // Replace the consumed key with its verified edge in scratch.
        // Its owning test remains available via the lexical index.
        run[pos-1] = *jump;
      }
      current = control.facts[current.value].parent;
    }
    const auto actions = run.size() - keys - unsigned(flat);
    if (actions + unsigned(shared_follow) < 3 ||
        !control.Get<BlockStmt>(control.facts[run.back().value].parent)) return refuse("envelope",current);
    if (!flat) plan[head.value].branch = Style::kFallthroughHead;
    plan[head.value].selector_on_right = CaseSelectorOnRight(tree,test->condition);
    if (outside) {
      plan[miss.value].omit_break = true;
    } else {
      plan[miss.value].branch = Style::kFallthroughDefault;
      plan[head.value].default_test = true;
      // A positive head can also own another key in its first group.
      // Its eliminated jump arm has a distinct slot for the default.
      control.Link(flat ? test->consequent : head,miss);
    }
    for (auto edge : exits) plan[edge.value].branch = Style::kSwitchExit;
    pos = 0;
    for (auto i = keys; i < run.size(); ++i) {
      const auto region = run[i];
      const auto label = control.Get<BlockStmt>(region)->label->value;
      auto& row = plan[region.value];
      const bool dispatch_group = region == arm;
      row.branch = dispatch_group ? Style::kFallthroughDispatch : Style::kFallthroughCases;
      row.trailing_case = shared_follow && i + 1 == run.size();
      row.next_case = i + 1 < run.size() || row.trailing_case;
      removed[label] = uses[label];
      if (!row.next_case) break;
      // The region owns its outgoing group even when there is no
      // enclosing action block to carry an incoming link.
      control.Link(region,control.GuardTest(run[pos]));
      const bool receives_miss = common_miss && region == outside->target;
      row.default_test = receives_miss && !row.trailing_case;
      const auto hits = uses[label] - unsigned(receives_miss);
      for (unsigned k = 0; k < hits; ++k) {
        const auto jump = run[pos++];
        const auto item = control.GuardTest(jump);
        plan[jump.value].omit_break = true;
        auto& entry = plan[item.value];
        entry.branch = Style::kFallthroughKey;
        entry.selector_on_right = CaseSelectorOnRight(tree,Branch(item)->condition);
        entry.join_previous = item != head;
        entry.grouped_case = k + 1 < hits;
        if (entry.grouped_case) control.Link(item, control.GuardTest(run[pos]));
      }
    }
  }
  void TransferCases(StmtId head, std::pmr::vector<StmtId>& run) const {
    using Style = ReadableBranch;
    auto id = head;
    std::optional<SymbolId> key;
    run.clear();
    while (plan[id.value].branch == Style::kEndThen) {
      const auto* test = Branch(id);
      if (!test || !test->alternate) break;
      const auto jump = JumpOnly(test->consequent);
      if (!jump) break;
      const auto current = Selector(*test,run.empty());
      if (!current || (key && current != key)) break;
      key = current;
      // Keep only the proven edge. Its lexical parents identify the arm
      // and test without another scan or speculative publication.
      run.push_back(*jump);
      const auto next = MissEdge(*test->alternate);
      if (!next) break;
      id = *next;
    }
    if (run.size() < 3) return;
    std::optional<StmtId> previous;
    for (std::size_t i = 0; i < run.size(); ++i) {
      const auto jump = run[i];
      const auto body = control.facts[jump.value].parent;
      const auto item = control.facts[body.value].parent;
      auto& row = plan[item.value];
      row.branch = Style::kTransferCase;
      row.selector_on_right = CaseSelectorOnRight(tree,Branch(item)->condition);
      row.join_previous = item != head;
      row.next_case = i + 1 != run.size();
      if (previous && Transfer(*previous)->target == Transfer(jump)->target)
        plan[control.GuardTest(*previous).value].grouped_case = true;
      plan[body.value].branch = Style::kInlineTransfer;
      control.Link(body,jump);
      previous = jump;
    }
  }

  // Equality of the printed text would not prove equality of a store.
  // Only combine the same local slot and the same primitive Boolean.
  std::optional<std::pair<SymbolId,bool>> BooleanStore(StmtId id) const {
    const auto* write = control.DirectStore(id);
    if (!write) return {};
    const auto* value = control.StoredBoolean(*write);
    if (!value) return {};
    return std::pair{std::get<SymbolTarget>(write->target).symbol,value->value};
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
    std::pmr::vector<StmtId> exits(run.get_allocator());
    for (unsigned i = detached ? 1U : 0U; i + 2 < list.child_count; ++i) {
      std::optional<SymbolId> key;
      run.clear();
      exits.clear();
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
        // Share the fallthrough proof for nested transfers. An arm may
        // fail after staging some edges, so keep only the proven prefix.
        const auto checkpoint = exits.size();
        bool safe = true;
        for (unsigned k = 1; k + 1 < b->child_count; ++k) {
          const auto child = control.At(*b,k);
          if (control.facts[child.value].captures_break) {
            safe = !detached && CaseAction(child,owner,exits);
          } else {
            safe = control.Hidden(child) || control.Simple(child);
          }
          if (!safe) break;
        }
        if (!safe) {
          exits.resize(checkpoint);
          break;
        }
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
              // A new switch must not intercept the synthesized loop break.
              tail = suffix && plan[target.value].branch == Style::kDetached &&
                  control.facts[target.value].suffix_completion != Style::kDetachedBreak;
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
      const bool closes_owner = tail || j == list.child_count;
      if (j - first + tail < 3) continue;
      // An intervening suffix still needs the explicit outer label.
      // CaseAction proved that no unlabelled break will be captured.
      if (!closes_owner) exits.clear();
      // Group equality hits before publishing any transfer rewrites.
      // A break targeting this block can become a switch break only
      // when the entire remaining list belongs to the dispatch.
      const auto guard_start = j - static_cast<unsigned>(run.size());
      for (auto pos = first; pos < guard_start; ++pos) {
        const auto before = control.At(list,pos);
        auto& row = plan[before.value];
        row.branch = pos == first ? Style::kDispatch : Style::kCase;
        row.selector_on_right = CaseSelectorOnRight(tree,Branch(before)->condition);
        row.next_case = true;
        if (closes_owner && !detached) {
          const auto jump = *JumpOnly(Branch(before)->consequent);
          if (control.ExitTo(jump,owner)) exits.push_back(jump);
        }
        if (pos + 1 < guard_start) {
          const auto lhs = *JumpOnly(Branch(before)->consequent);
          const auto rhs = *JumpOnly(Branch(control.At(list,pos+1))->consequent);
          row.grouped_case = Transfer(lhs)->target == Transfer(rhs)->target;
        }
      }
      for (auto jump : exits) plan[jump.value].branch = Style::kSwitchExit;
      removed[list.label->value] += static_cast<std::uint32_t>(exits.size());
      if (tail) {
        const auto last = control.At(list,j);
        plan[last.value].branch = Style::kCaseTail;
        plan[last.value].selector_on_right = CaseSelectorOnRight(tree,Branch(last)->condition);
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
        plan[guard.value].selector_on_right = CaseSelectorOnRight(tree,Branch(guard)->condition);
        plan[guard.value].join_previous = item != run.front() || first != guard_start;
        const auto jump = control.At(b,b.child_count-1);
        const auto* edge = control.Get<BreakStmt>(jump);
        if (closes_owner && edge->target == owner && !plan[jump.value].omit_break) {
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
    // A conjunction proposes a miss chain. CaseSequence must prove every
    // leaf misses on inequality of the same stable selector before use.
    if (const auto* logical = std::get_if<LogicalExpr>(&tree.expressions[branch.condition.value].expression))
      return logical->operation == TreeLogical::kAnd;
    const auto predicate = InspectStrictPredicate(tree, branch.condition);
    return predicate && !predicate->true_on_equal &&
        (predicate->comparison == branch.condition || control.OriginalOperand(branch.condition));
  }
  // Keep tentative facts off the published statement rows. Later clauses
  // may reveal a non-local default or a scope boundary and truncate the run.
  struct DispatchArm {
    StmtId id;
    bool reversed;
    bool falls_through;
  };
  mutable std::pmr::vector<DispatchArm> candidates;
  static IfStmt CaseArms(const IfStmt& branch, bool reversed) {
    if (reversed) return {branch.condition,*branch.alternate,branch.consequent};
    return branch;
  }
  void Dispatch(const BlockStmt& block, std::uint32_t first, StmtId head) const {
    auto& run = candidates;
    const auto* branch = Branch(head);
    // A terminal guard can precede an entire else-if ladder. Only
    // reject a missing successor here. Count semantic cases after
    // following the nested miss edges, not siblings in this block.
    if (!branch || plan[head.value].dispatch_rejected ||
        (!branch->alternate && first + 1 == block.child_count)) return;
    bool reversed = ReversedCase(*branch);
    const auto key = CaseSequence(branch->condition, true, reversed);
    if (!key) return;
    run.clear();
    auto id = head;
    const auto* list = &block;
    auto end = block.child_count;
    std::size_t boundary = 0;
    bool nested = false, negative = false;
    for (;;) {
      // Entering the next alternate consumes its entire wrapper. A
      // statement after a nested if/else belongs only to that wrapper,
      // never to earlier cases. Keep the whole suffix in the default.
      if (nested && branch->alternate && first + 1 != end) break;
      const auto arms = CaseArms(*branch, reversed);
      const auto arm = Classify(arms.consequent);
      if (arm == Arm::kUnsafe || (!branch->alternate && arm != Arm::kTerminal &&
          !(nested && first + 1 == end))) break;
      run.push_back({id, reversed, arm == Arm::kFallsThrough});
      if (arms.alternate) {
        const auto* wrapper = control.Get<BlockStmt>(*arms.alternate);
        if (!wrapper || wrapper->label || control.facts.empty() ||
            !control.facts[arms.alternate->value].plain_scope) break;
        boundary = run.size();
        list = wrapper;
        // Only a nested wrapper is consumed wholesale. Preserve its
        // original cursor range while proving the last visible test.
        end = list->child_count;
        while (end && BoundaryOnlyExpression(tree,bindings,nullish,loops,control.At(*list,end-1))) --end;
        nested = true;
        first = 0;
      } else {
        ++first;
      }
      while (first < end && BoundaryOnlyExpression(tree,bindings,nullish,loops,control.At(*list,first)))
        ++first;
      if (first == end) break;
      id = control.At(*list,first);
      branch = Branch(id);
      if (!branch) break;
      reversed = ReversedCase(*branch);
      if (CaseSequence(branch->condition, false, reversed) != key) {
        // The final inequality is the default path. Its matching value
        // must skip that body just like all preceding empty arms.
        if (nested && first + 1 == end && !branch->alternate && CaseSequence(branch->condition, false, true) == key &&
            Classify(branch->consequent) != Arm::kUnsafe) {
          negative = true;
          run.push_back({id, false, false});
        }
        break;
      }
    }
    // A nested alternate may contain several consecutive guards. Only
    // flatten it if the whole statement list belongs to this dispatch.
    if (nested && !negative && first < end && run.size() > boundary &&
        !std::get<IfStmt>(tree.statements[run.back().id.value].statement).alternate) {
      // Retain this alternate as the default, including its unmatched suffix.
      run.resize(boundary);
    }
    if (run.size() < 3) return;
    const auto last = CaseArms(*Branch(run.back().id), run.back().reversed);
    if (last.alternate && Classify(*last.alternate) == Arm::kUnsafe) {
      // Leave the last predicate outside a sibling run. A nested else
      // cannot be cut off without also retaining its continuation.
      // Every suffix has the same unsafe default. Do not rescan it.
      while (!run.empty() && std::get<IfStmt>(tree.statements[run.back().id.value].statement).alternate) {
        plan[run.back().id.value].dispatch_rejected = true;
        run.pop_back();
      }
      if (run.size() < 3) return;
    }
    for (std::size_t i = 0; i < run.size(); ++i) {
      const auto item = run[i].id;
      auto& row = plan[item.value];
      row.branch = item == head ? ReadableBranch::kDispatch : ReadableBranch::kCase;
      row.next_case = i + 1 < run.size();
      const auto& source = *Branch(item);
      row.case_in_alternate = run[i].reversed;
      row.selector_on_right = CaseSelectorOnRight(tree,source.condition);
      const auto branch_node = CaseArms(source, run[i].reversed);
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
           vacant(CaseArms(*Branch(run[i+1].id), run[i+1].reversed).consequent));
      row.stop_case = !row.default_test && !row.grouped_case && run[i].falls_through;
      const auto& arm = *control.Get<BlockStmt>(body);
      if (row.stop_case && arm.child_count == 1 && !control.facts.empty() &&
          control.facts[body.value].plain_scope) {
        const auto item = control.At(arm,0);
        const auto* effect = control.Get<ExpressionStmt>(item);
        const auto* store = effect && control.Simple(item) && control.OriginalOperand(effect->expression)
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
      return BindingElidesExpression(tree, bindings, child);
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
  std::optional<StmtId> Fold(StmtId id, const BlockStmt& block,
            std::pmr::vector<std::uint32_t>& removed) const {
    if (!Clear(id) || plan[id.value].branch == ReadableBranch::kGuardSuffix ||
        plan[id.value].branch == ReadableBranch::kCaseList ||
        plan[id.value].branch == ReadableBranch::kFallthroughDispatch ||
        plan[id.value].branch == ReadableBranch::kFallthroughCases) return {};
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
      if (branch->alternate || j + 1 < block.child_count) Dispatch(block, j, child);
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
      return guard;
    }
    return {};
  }
};
}
ReadableStatements BuildReadableStatements(const FunctionTree& tree,
    const BindingInitializers& bindings, const NullishSyntax& nullish,
    const LoopSyntax& loops, const OriginalFlow* original) {
  return BuildReadableStatements(StatementProjection{tree,bindings,nullish,loops}, original);
}
ReadableStatements BuildReadableStatements(const StatementProjection& projection, const OriginalFlow* original) {
  const auto& tree = projection.tree;
  const auto& bindings = projection.bindings;
  const auto& nullish = projection.nullish;
  const auto& loops = projection.loops;
  const auto& bound = projection.bound;
  switch(kReadablePrinterPolicy){case PrinterPolicy::kReadableV1:break;}
  ReadableStatements out;
  const auto count = tree.statements.size();
  out.statements.resize(count);
#ifdef ABCD_TRACE_EXIT_RECOVERY
  out.exit_evidence.resize(tree.labels.size());
#endif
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
  std::pmr::vector<std::uint8_t> guarded{&scratch};
  std::pmr::vector<std::uint32_t> label_uses{&scratch}, removed_uses{&scratch};
  label_uses.resize(tree.labels.size());
  removed_uses.resize(tree.labels.size());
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
  const bool plain_frame = !tree.script_scope &&
      bindings.frame_markers.empty() && bindings.frame_resets_before.empty() &&
      bindings.frame_transfers_before.empty() && bindings.frame_resets_after.empty() &&
      bindings.frame_predicate_resets.empty();
  const bool structured = plain_frame && !tree.generator_invocation_end;
  // Only an executable position inherits the enclosing completion.
  // A boundary-only suffix still owns its source spans, but emits no
  // action on either path. Preserve physical tails for frame protocols.
  const bool transparent = structured && bindings.frame_capture_handlers.empty() &&
      bindings.frame_resets_return.empty() && bindings.frame_transfers_return.empty() &&
      tree.native_capture_slots.empty() && !(original && original->iterations &&
          !original->iterations->retained_returns.empty());
  const auto completion_site = [&](const BlockStmt& block,
                                   std::optional<StmtId> iteration = {}) -> std::optional<StmtId> {
    auto end = block.child_count;
    while (end) {
      const auto id = tree.children[block.first_child + --end];
      if (!transparent) return id;
      if (BoundaryOnlyExpression(tree,bindings,nullish,loops,id)) continue;
      // An explicit latch at a normal tail is equivalent to reaching
      // the iteration end. Pass that same completion to its predecessor,
      // but never to a labelled exit or across an iteration boundary.
      if (iteration) {
        const auto* next = std::get_if<ContinueStmt>(&tree.statements[id.value].statement);
        if (next && !next->label && next->target == *iteration &&
            !Projected(id,bindings,nullish,loops)) {
          out.statements[id.value].omit_continue = true;
          continue;
        }
      }
      return id;
    }
    return {};
  };
  // Tail continues: walk each loop body's tail through blocks and unprojected
  // if-branches only (never into try/switch/labels of other statements).
  // Iterative; each statement is visited from at most one loop tail.
  std::pmr::vector<StmtId> tails{&scratch};
  std::size_t decisions = 0;
  bool inline_close = false;
  bool has_loop = false;
  const auto index_tail = [&](StmtId loop, StmtId body) {
    has_loop = true;
    tails.push_back(body);
    while (!tails.empty()) {
      const auto at = tails.back();
      tails.pop_back();
      if (Projected(at,bindings,nullish,loops)) continue;
      const auto& tail = tree.statements[at.value].statement;
      if (const auto* c = std::get_if<ContinueStmt>(&tail)) {
        if (c->target != loop || std::ranges::binary_search(bindings.frame_resets_before,at)) continue;
        out.statements[at.value].omit_continue = true;
      } else if (const auto* block = std::get_if<BlockStmt>(&tail)) {
        if (auto site = completion_site(*block,loop)) tails.push_back(*site);
      } else if (const auto* branch = std::get_if<IfStmt>(&tail)) {
        tails.push_back(branch->consequent);
        if (branch->alternate) {
          RequireTree(tails.size() < count, TreeStructureError::kOwnership);
          tails.push_back(*branch->alternate);
        }
      }
    }
  };
  for (std::size_t i = 0; i < count; ++i) {
    const StmtId id{static_cast<std::uint32_t>(i)};
    const auto& node = tree.statements[i].statement;
    if (const auto* branch = std::get_if<IfStmt>(&node))
      decisions += 1 + branch->folded_guards;
    else if (const auto* l = std::get_if<LoopStmt>(&node)) index_tail(id,l->body);
    else if (const auto* f = std::get_if<ForInStmt>(&node)) index_tail(id,f->body);
    else if (const auto* f = std::get_if<ForOfStmt>(&node)) {
      inline_close |= f->lowering == ForOfLowering::kArkInlineClose;
      index_tail(id,f->body);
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
  // Only an eligible two-arm decision consumes this proof. Arm blocks
  // have one owner, and the two planning routes are mutually exclusive.
  // Query after indexing all loop tails, regardless of statement ID order.
  const bool generator_dispatch = plain_frame && tree.generator_invocation_end &&
      IsGeneratorCallable(tree.callable) && decisions >= 3;
  const bool ark_retained_cleanup = original && original->iterations && !original->iterations->retained_returns.empty();
  Continuations control{tree, bindings, nullish, loops, bound, out,
      std::pmr::vector<Completion>{&scratch}, std::pmr::vector<StmtId>{&scratch},
      std::pmr::vector<StmtId>{&scratch},
      !inline_close && !ark_retained_cleanup && tree.native_capture_slots.empty()};
  const auto plan_arms = [&](StmtId id, const IfStmt& branch) {
    if (control.EmptyArm(*branch.alternate)) out.statements[id.value].branch = ReadableBranch::kDropElse;
    else if (control.EmptyArm(branch.consequent)) out.statements[id.value].branch = ReadableBranch::kInvert;
  };
  const bool regions = structured && (decisions >= 3 || !tree.labels.empty());
  if (regions) {
    control.facts.resize(count);
    control.order.reserve(count);
    control.transfers.reserve(tree.labels.size());
  }
  StructuredBranches branches{tree, bindings, nullish, loops, bound, out.statements, control,
      std::pmr::vector<ExprId>{&scratch}, std::pmr::vector<StructuredBranches::DispatchArm>{&scratch}};
  std::pmr::vector<StmtId> run{&scratch};
  struct Visit {StmtId id;std::optional<StmtId> breakable; StmtId fallthrough;};
  // Reuse the emptied tail walk's stack as the optional context column.
  // Its end index cannot denote a statement, and ordinary methods leave it idle.
  const StmtId no_iteration{static_cast<std::uint32_t>(count)};
  std::pmr::vector<Visit> stack{&scratch};
  stack.reserve(count);
  if(count) {
    if (ark_retained_cleanup) {
      tails.resize(count);
      tails[0] = no_iteration;
    }
    stack.push_back({tree.body,{},no_iteration});
  }
  while (!stack.empty()) {
    const auto at = stack.back();
    stack.pop_back();
    const auto& node = tree.statements[at.id.value].statement;
    const auto* list = std::get_if<BlockStmt>(&node);
    if (regions) control.order.push_back(at.id);
    else if (structured && list) branches.Fold(at.id, *list, removed_uses);
    else if (generator_dispatch && list && branches.Clear(at.id)) {
      // Native generators print a single body. Only consume adjacent
      // terminating tests, without relocating statements across suspension
      // points or touching the raw invocation/continuation split.
      for (std::uint32_t i=0; i+2<list->child_count; ++i) {
        const auto child = control.At(*list,i);
        if (control.Simple(child) && control.Get<IfStmt>(child))
          branches.Dispatch(*list,i,child);
      }
    }
    const auto tail_iteration = ark_retained_cleanup && tails[stack.size()] != no_iteration
        ? std::optional{tails[stack.size()]} : std::nullopt;
    if(const auto* b=std::get_if<IfStmt>(&node);!regions&&b&&b->alternate&&out.statements[at.id.value].branch==ReadableBranch::kKeep&&!Projected(at.id,bindings,nullish,loops)){
      plan_arms(at.id,*b);
    }
    if(const auto* exit=std::get_if<BreakStmt>(&node);exit&&exit->label){
      if (regions) {
        control.transfers.push_back(at.id);
        control.facts[at.id.value].loop_breakable = at.breakable && control.Loop(*at.breakable);
      }
      ++label_uses.at(exit->label->value);
      if ((exit->target == at.fallthrough && branches.Clear(at.id)) ||
          control.RetiredProgramEdge(at.id,*exit)) {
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
    const bool breakable = OwnsBreak(node);
    const auto owner = breakable ? std::optional{at.id} : at.breakable;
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
      if ((breakable && (!ordinary_loop || !awaiting_loop)) ||
          (protection && protection->finalizer) || Projected(at.id, bindings, nullish, loops)) {
        tail.reset();
      } else if (awaiting_loop && !ordinary_loop && !std::holds_alternative<IfStmt>(node) && !protection) {
        const auto* block = std::get_if<BlockStmt>(&node);
        if (block && !block->label && block->child_count)
          last = tree.children[block->first_child + block->child_count - 1];
        else tail.reset();
      }
    }
    // A block's last child and both arms of an if inherit its normal
    // successor. A loop, switch or handler always starts a fresh path.
    // Resumable functions may share this proof only inside an uninterrupted
    // segment. Never bypass a frame write on the jump or an enclosing node.
    auto successor = no_iteration;
    if (!tree.labels.empty() && (list || std::holds_alternative<IfStmt>(node)) &&
        ((list && list->label) || at.fallthrough != no_iteration) && branches.Clear(at.id)) {
      const auto candidate = list && list->label ? at.id : at.fallthrough;
      if (structured || (!tree.script_scope &&
          (!tree.generator_invocation_end || IsGeneratorCallable(tree.callable)) &&
          !std::ranges::binary_search(bindings.frame_resets_after,at.id) &&
          !std::ranges::binary_search(bindings.frame_predicate_resets,at.id) &&
          !std::ranges::binary_search(bindings.frame_capture_handlers,at.id)))
        successor = candidate;
    }
    const auto site = successor != no_iteration && list ? completion_site(*list) : std::nullopt;
    if (site && transparent) control.ProgramTail(*list,*site,successor);
    StatementChildren(tree, at.id, [&](StmtId child) {
      RequireTree(stack.size() < count, TreeStructureError::kOwnership);
      if (ark_retained_cleanup)
        tails[stack.size()] = !last || last == child ? tail.value_or(no_iteration) : no_iteration;
      auto fallthrough = no_iteration;
      if (successor != no_iteration && (!list || child == site) &&
          (structured || (!std::ranges::binary_search(bindings.frame_markers,child) &&
           !std::ranges::binary_search(bindings.frame_resets_before,child) &&
           !std::ranges::binary_search(bindings.frame_transfers_before,child) &&
           !std::ranges::binary_search(bindings.frame_resets_after,child))))
        fallthrough = successor;
      if (regions) control.facts[child.value].parent = at.id;
      stack.push_back({child, owner, fallthrough});
    });
  }
  if (regions) {
    control.Summarize(removed_uses);
    if (tree.labels.size() >= 3 && !ark_retained_cleanup && tree.native_capture_slots.empty())
      for (const auto id : tree.labels)
        branches.FallthroughCases(id, label_uses, removed_uses, run);
    // Only Fold assigns this style to an if. Recheck those sites once
    // all sibling folds have contributed their removed label uses.
    run.clear();
    for (const auto id : control.order) {
      if (const auto* list = control.Get<BlockStmt>(id)) {
        if (auto guard = branches.Fold(id, *list, removed_uses)) run.push_back(*guard);
      }
    }
    // A guard that leaves other transfers to its label alive saves no
    // scope. Keep its short jump rather than indent a deep continuation.
    for (auto id : run) {
      if (control.Row(id).branch != ReadableBranch::kGuardSuffix) continue;
      const auto parent = control.facts[id.value].parent;
      const auto label = control.Get<BlockStmt>(parent)->label->value;
      if (removed_uses[label] < label_uses[label] && control.facts[parent.value].depth >= 3) {
        control.Row(id).branch = ReadableBranch::kKeep;
        --removed_uses[label];
      }
    }
    run.clear();
    std::pmr::vector<StmtId> label_sites(label_uses.size(),tree.body,&scratch);
    Continuations::IncomingExits incoming{std::pmr::vector<std::size_t>(&scratch),
                                          std::pmr::vector<StmtId>(&scratch)};
    Continuations::GuardList guard_steps{&scratch};
    control.Exits(label_uses,removed_uses,run,label_sites,incoming);
    if (!label_uses.empty()) {
      control.MoveTerminalExpressions(label_uses,removed_uses,label_sites,run,incoming);
      control.ReturnExits(removed_uses);
    }
    if (!label_uses.empty()) control.TerminalGuards(label_uses);
    if (!label_uses.empty()) {
      control.JoinGuards(label_uses,removed_uses,guard_steps);
      control.SharedJoins(label_uses,removed_uses,run);
    }
    if (!ark_retained_cleanup) control.TailResults();
    control.Guards();
    for (const auto id : control.order) {
      const auto* b = control.Get<IfStmt>(id);
      if (!b || !b->alternate || !control.Simple(id)) continue;
      plan_arms(id,*b);
    }
    if (!label_uses.empty()) {
      Continuations::AlternativeList alternatives(run.get_allocator());
      control.NormalExits(label_uses,removed_uses,alternatives,label_sites,tails);
      // Visit the relocated source before its enclosing continuation.
      for (auto it = control.order.rbegin(); it != control.order.rend(); ++it) {
        const auto id = *it;
        const auto style = control.Row(id).branch;
        if (style == ReadableBranch::kRelocateJoin || style == ReadableBranch::kJoinedArmsExit) {
          control.RejoinSuffix(id,tails,removed_uses);
          auto& target = control.facts[out.continuation[id.value].value];
          if (control.Row(id).branch == style && target.suffix_completion == ReadableBranch::kKeep)
            target.suffix_completion = ReadableBranch::kDetached;
        }
        if (style == ReadableBranch::kEndThen)
          branches.TransferCases(id,run);
        if (control.Row(id).branch == ReadableBranch::kEndThen ||
            control.Row(id).branch == ReadableBranch::kEndElse)
          control.RejoinLiftedArm(id,tails,removed_uses);
        if (const auto* list = control.Get<BlockStmt>(id))
          branches.GuardCases(id,*list,run,label_uses,removed_uses);
      }
      // Leave dispatch chains intact until GuardCases has selected switches.
      control.Alternatives(label_uses,removed_uses,alternatives,true);
      control.NestedGuards(label_uses,removed_uses,label_sites,guard_steps,tails,run);
      if (has_loop) control.SearchLoops(label_uses,removed_uses,label_sites,incoming);
      control.ProjectedTails(removed_uses,tails,label_sites,run);
    }
    if (!ark_retained_cleanup) {
      control.CompletionGuards(run);
      control.ForwardExits(label_uses, removed_uses, label_sites, run, incoming, tails);
    }
  }
  if (!label_uses.empty()) for(std::size_t i=0;i<count;++i){
    if (const auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement); block && block->label && block->label->value < label_uses.size())
      out.statements[i].omit_label = removed_uses[block->label->value] &&
          label_uses[block->label->value] == removed_uses[block->label->value];
    if (regions && control.facts[i].suffix_completion != ReadableBranch::kKeep)
      out.statements[i].branch = control.facts[i].suffix_completion;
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
    if (out.statements[i].plain_break) {
      if (const auto* b = std::get_if<BreakStmt>(&tree.statements[i].statement); b && b->label)
        out.statements[i].plain_break = label_uses[b->label->value] == removed_uses[b->label->value];
    }
  }
  if (regions && !label_uses.empty() && !ark_retained_cleanup)
    control.RetireAbruptJoins(label_uses,removed_uses,tails,has_loop);
#ifdef ABCD_TRACE_EXIT_RECOVERY
  for (std::size_t i = 0; i < label_uses.size(); ++i)
    out.exit_evidence[i].remaining = static_cast<long long>(label_uses[i]) - removed_uses[i];
#endif
  CollectReceiverInitializers(tree, bindings, nullish, loops, out);
  return out;
}
bool VerifyReadableStatements(const FunctionTree& t,const BindingInitializers& b,
    const NullishSyntax& n,const LoopSyntax& l,const OriginalFlow* original,
    const ReadableStatements& plan){
  return plan==BuildReadableStatements(t,b,n,l,original);
}
}

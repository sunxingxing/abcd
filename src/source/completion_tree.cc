// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "completion_tree.h"
#include "concurrent_completion.h"
#include "../analysis/phased_availability_scope.h"
#include "statement_children.h"
#include "tree_correspondence.h"

#include <algorithm>
#include <map>
#include <string_view>

namespace abcd::source {
namespace {
void Require(bool value) {
  if (!value) throw TreeFlowError::kControl;
}
using Lists = std::vector<std::vector<StmtId>>;
Lists Children(const FunctionTree& tree) {
  Lists lists;
  lists.resize(tree.statements.size());
  for (std::size_t i = 0; i < tree.statements.size(); ++i) {
    if (const auto* block =
            std::get_if<BlockStmt>(&tree.statements[i].statement))
      lists[i].assign(
          tree.children.begin() + block->first_child,
          tree.children.begin() + block->first_child + block->child_count);
  }
  return lists;
}
struct Position {
  StmtId block;
  std::uint32_t index;
};
struct SequenceEdit {
  StmtId block;
  std::uint32_t first, end;
  std::vector<StmtId> replacement;
};
void EditSequences(Lists& lists, std::vector<SequenceEdit>& edits) {
  std::sort(edits.begin(), edits.end(), [&](const auto& a, const auto& b) {
    if (a.block != b.block) return a.block < b.block;
    if (a.first != b.first) return a.first < b.first;
    return a.end < b.end;
  });
  // Rebuild each touched sibling sequence once, rather than shifting its
  // entire remaining suffix for every recovered try. O(C + R log R).
  for (std::size_t first = 0; first < edits.size();) {
    const auto block = edits[first].block;
    const auto& before = lists[block.value];
    auto end = first;
    std::size_t size = before.size();
    while (end < edits.size() && edits[end].block == block) {
      const auto& edit = edits[end++];
      Require(edit.first <= edit.end && edit.end <= before.size());
      size -= edit.end - edit.first;
      size += edit.replacement.size();
    }
    std::vector<StmtId> after;
    after.reserve(size);
    std::size_t cursor = 0;
    for (auto i = first; i < end; ++i) {
      const auto& edit = edits[i];
      Require(cursor <= edit.first);
      after.insert(after.end(), before.begin() + cursor,
                   before.begin() + edit.first);
      after.insert(after.end(), edit.replacement.begin(),
                   edit.replacement.end());
      cursor = edit.end;
    }
    after.insert(after.end(), before.begin() + cursor, before.end());
    lists[block.value] = std::move(after);
    first = end;
  }
}
std::vector<std::optional<Position>> Positions(const Lists& lists) {
  std::vector<std::optional<Position>> positions;
  positions.resize(lists.size());
  for (std::size_t b = 0; b < lists.size(); ++b) {
    for (std::size_t i = 0; i < lists[b].size(); ++i) {
      const auto statement = lists[b][i];
      Require(statement.value < positions.size() &&
              !positions[statement.value]);
      positions[statement.value] = Position{
          StmtId{static_cast<std::uint32_t>(b)}, static_cast<std::uint32_t>(i)};
    }
  }
  return positions;
}
// One Euler traversal answers syntax ownership in O(1), including loops and
// try/catch/finally. Containment never declares those constructs transparent:
// a preserving RETURN becomes an explicit break at its original execution site.
class StatementAncestry {
 public:
  StatementAncestry(const FunctionTree& tree, const Lists& lists) {
    struct Frame { StmtId statement; std::size_t next = 0; };
    std::vector<Frame> stack;
    intervals_.resize(tree.statements.size()); stack.resize(tree.statements.size());
    std::size_t depth = 1, clock = 0;
    Require(tree.body.value < intervals_.size());
    intervals_[tree.body.value].begin = clock++; stack[0] = {tree.body};
    while (depth) {
      auto& frame = stack[depth - 1];
      const auto child = StatementChild(tree.statements[frame.statement.value].statement, frame.next++,
          [&](const BlockStmt&) { return std::span<const StmtId>(lists[frame.statement.value]); });
      if (!child) { intervals_[frame.statement.value].end = clock; --depth; continue; }
      Require(child->value < intervals_.size() && !intervals_[child->value].begin && depth < stack.size());
      intervals_[child->value].begin = clock++; stack[depth++] = {*child};
    }
  }
  std::size_t Before(StmtId statement) const {
    Require(statement.value < intervals_.size() && intervals_[statement.value].begin);
    return *intervals_[statement.value].begin;
  }
  bool Contains(StmtId parent, StmtId child) const {
    Require(parent.value < intervals_.size() && child.value < intervals_.size());
    const auto& outer = intervals_[parent.value]; const auto& inner = intervals_[child.value];
    return outer.begin && inner.begin && *outer.begin <= *inner.begin && *inner.begin < outer.end;
  }
 private:
  struct Interval { std::optional<std::size_t> begin; std::size_t end = 0; };
  std::vector<Interval> intervals_;
};
AnchorPosition Remap(const AnchorPosition& position, const Lists& before,
                     const std::vector<std::optional<Position>>& after) {
  const auto* boundary = std::get_if<BlockBoundary>(&position);
  if (!boundary) return position;
  const auto& children = before[boundary->block.value];
  Require(boundary->index <= children.size());
  if (children.empty()) return position;
  const bool end = boundary->index == children.size();
  const auto statement = children[end ? boundary->index - 1 : boundary->index];
  Require(after[statement.value].has_value());
  const auto target = *after[statement.value];
  return BlockBoundary{target.block, target.index + (end ? 1U : 0U)};
}
std::vector<StmtId> Roots(const FinalizerRegion& region, const TreeFlow& flow,
                          bool exceptional) {
  std::vector<StmtId> roots;
  roots.reserve(region.cleanup.size() + (region.transfer ? 1 : 0));
  for (const auto& pair : region.cleanup) {
    const auto op = exceptional ? pair.exceptional : pair.normal;
    if (flow.statements[op.value]) roots.push_back(*flow.statements[op.value]);
  }
  if (region.transfer) {
    const auto id = exceptional ? region.transfer->exceptional : region.transfer->normal;
    Require(id.value >= flow.first_control.value &&
        id.value - flow.first_control.value < flow.control_statements.size());
    roots.push_back(flow.control_statements[id.value - flow.first_control.value]);
  }
  return roots;
}
bool Leaf(const FunctionTree& tree, ExprId id) {
  const auto& expression = tree.expressions[id.value].expression;
  return std::holds_alternative<SymbolExpr>(expression) ||
         std::holds_alternative<TreeLiteral>(expression);
}
// A fresh wrapper has no bindings of its own. Only the immediate lexical
// children change parent; their internal cells and occurrence IDs stay put.
void Reparent(FunctionTree& tree, StmtId id, ScopeId parent) {
  const auto block = [&](StmtId child) {
    const auto& value =
        std::get<BlockStmt>(tree.statements[child.value].statement);
    tree.scopes[value.scope.value].parent = parent;
  };
  const auto& statement = tree.statements[id.value].statement;
  if (std::holds_alternative<BlockStmt>(statement))
    block(id);
  else
    StatementChildren(tree, id, block);
}
bool LeafCompletion(const FunctionTree& tree, StmtId id) {
  const auto& statement = tree.statements[id.value].statement;
  if (const auto* returned = std::get_if<ReturnStmt>(&statement))
    return !returned->value || Leaf(tree, *returned->value);
  if (const auto* thrown = std::get_if<ThrowStmt>(&statement)) return Leaf(tree, thrown->value);
  return false;
}
struct RetainedReturnSite {
  BlockBoundary close;
  StmtId terminal;
  analysis::OpId terminal_operation;
  std::optional<analysis::TryId> region;
  std::uint32_t end;
  std::optional<StmtId> wrapper;
  std::optional<StmtId> return_arm;
};
// A guarded return can leave the final test only when its sibling throws.
// Recheck the same partition when projecting the original tree for verification.
StmtId ReturnArm(const FunctionTree& tree, const Lists& children, StmtId guard, std::optional<StmtId> terminal) {
  const auto* test = std::get_if<IfStmt>(&tree.statements[guard.value].statement);
  Require(test && test->alternate);
  const auto returns = [&](StmtId block) {
    const auto& arm = children[block.value];
    return terminal ? arm.size() == 1 && arm.front() == terminal : arm.empty();
  };
  const bool first = returns(test->consequent);
  Require(first != returns(*test->alternate));
  const auto& other = children[(first ? *test->alternate : test->consequent).value];
  Require(!other.empty() && std::holds_alternative<ThrowStmt>(tree.statements[other.back().value].statement));
  return first ? test->consequent : *test->alternate;
}
bool AvailableRetainedPayload(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const TreeFlow& flow, const FunctionTree& tree, const CompletionPlan::RetainedReturn& route,
    ExprId expression, analysis::EdgeId edge) {
  using namespace analysis;
  const auto& syntax = tree.expressions[expression.value].expression;
  // A canonical constant may still have a materialized copy. Prove the
  // emitted binding itself dominates close, even when its input is literal.
  const auto& payload = route.payload;
  const auto* value = std::get_if<ValueId>(&payload);
  if (!value && std::holds_alternative<SymbolExpr>(syntax)) {
    const auto& terminal = graph.ops[route.terminal.value];
    if (!terminal.use_count || terminal.first_use.value >= graph.uses.size()) return false;
    value = std::get_if<ValueId>(&graph.uses[terminal.first_use.value].operand);
  }
  if (!value) {
    const auto* literal = std::get_if<TreeLiteral>(&syntax);
    return literal && SameLiteral(*literal, payload);
  }
  const auto source = graph.edges[edge.value].source;
  const auto alias = evaluation.aliases.empty() ? *value : evaluation.aliases[value->value];
  if (!MatchesTreeValue(graph, tree, flow, alias, syntax)) return false;
  const auto& origin = graph.values[alias.value].origin;
  if (std::holds_alternative<EntryDefinition>(origin)) return true;
  std::optional<WorkBlockId> point;
  if (const auto* result = std::get_if<OpResult>(&origin)) point = result->commit;
  else if (const auto* phi = std::get_if<PhiDefinition>(&origin)) point = phi->block;
  else if (const auto* caught = std::get_if<CatchDefinition>(&origin)) point = caught->block;
  if (!point) return false;
  // The source expression moves from after cleanup to the original close
  // entry. Entry/Commit availability must apply on exceptional predecessors too.
  const auto* dominance = PhasedAvailabilityScope::Dominators(graph);
  return dominance && dominance->Dominates({point->value}, {source.value});
}
std::optional<StmtId> RetainedTerminal(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const TreeFlow& flow, const FunctionTree& tree,
    const CompletionPlan::RetainedReturn& route) {
  Require(route.terminal.value < flow.statements.size());
  const auto terminal = flow.statements[route.terminal.value];
  Require(terminal && terminal->value < tree.statements.size() &&
      std::holds_alternative<ReturnStmt>(tree.statements[terminal->value].statement) &&
      LeafCompletion(tree, *terminal));
  const auto* close = flow.for_of->view.closes[route.close.value];
  const auto payload = flow.expressions[route.terminal.value];
  Require(close && payload && AvailableRetainedPayload(graph, evaluation, flow, tree,
      route, *payload, close->edge));
  return terminal;
}
std::vector<RetainedReturnSite> BindRetainedReturns(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const CompletionPlan& plan,
    const TreeFlow& flow, const FunctionTree& tree, const StatementAncestry& ancestry,
    const Lists& children, std::span<const std::optional<Position>> positions) {
  if (plan.retained_returns.empty()) return {};
  Require(flow.for_of &&
      flow.for_of->retained_close_sites.size() == plan.retained_returns.size());
  std::vector<ForOfTreeFlow::RetainedCloseSite> sites;
  sites.resize(flow.for_of->retained_close_sites.size());
  std::ranges::copy(flow.for_of->retained_close_sites, sites.begin());
  std::sort(sites.begin(), sites.end(), [&](const auto& a, const auto& b) {
    return a.close < b.close;
  });
  std::vector<RetainedReturnSite> bound;
  bound.resize(sites.size());
  for (std::size_t i = 0; i < sites.size(); ++i) {
    const auto& route = plan.retained_returns[i];
    const auto& site = sites[i];
    Require(route.close == site.close);
    const auto terminal = RetainedTerminal(graph, evaluation, flow, tree, route);
    Require(terminal->value < positions.size() && positions[terminal->value]);
    std::optional<StmtId> wrapper;
    std::optional<analysis::TryId> region;
    if (route.finalizer) {
      const auto& owner = plan.retained_handlers[*route.finalizer];
      region = owner.region;
      wrapper = flow.tries[owner.region.value];
      const auto rethrow = flow.statements[owner.rethrow.value];
      Require(wrapper && rethrow && std::holds_alternative<ThrowStmt>(tree.statements[rethrow->value].statement));
      const auto* protected_region = std::get_if<TryStmt>(&tree.statements[wrapper->value].statement);
      Require(protected_region && protected_region->handler && ancestry.Contains(protected_region->body, *terminal));
      if (owner.placement == CleanupPlacement::kBodyTail)
        Require(ancestry.Contains(protected_region->handler->body, *rethrow));
      else {
        auto boundary = *wrapper;
        if (owner.forward_scope) {
          Require(owner.forward_scope->value >= flow.first_control.value);
          const auto index = owner.forward_scope->value - flow.first_control.value;
          Require(index < flow.control_statements.size());
          boundary = flow.control_statements[index];
          Require(ancestry.Contains(boundary, *wrapper));
        }
        Require(positions[boundary.value].has_value());
        const auto after = *positions[boundary.value];
        Require(ancestry.Contains(after.block, *rethrow) && !ancestry.Contains(boundary, *rethrow));
      }
    }
    auto end = *positions[terminal->value];
    std::optional<StmtId> return_arm;
    if (route.return_guard) {
      const auto& sequence = children[site.boundary.block.value];
      Require(site.boundary.index < sequence.size());
      if (std::holds_alternative<ThrowStmt>(tree.statements[sequence.back().value].statement)) {
        Require(end.index + 1 == children[end.block.value].size() &&
            ancestry.Contains(site.boundary.block, end.block) &&
            ancestry.Before(sequence[site.boundary.index]) <= ancestry.Before(end.block));
        return_arm = end.block;
      } else return_arm = ReturnArm(tree, children, sequence.back(), *terminal);
      Require(end.block == return_arm);
      end = {site.boundary.block, static_cast<std::uint32_t>(sequence.size())};
    }
    Require(end.block == site.boundary.block && site.boundary.index <= end.index);
    for (const auto operation : route.cleanup) {
      Require(operation.value < flow.statements.size());
      const auto statement = flow.statements[operation.value];
      if (!statement) continue;
      Require(statement->value < positions.size() && positions[statement->value]);
      // A conditional cleanup's effects can be nested in either arm. The
      // moved interval consists of complete statements and all descendants.
      Require(site.boundary.index < end.index &&
          ancestry.Before(children[end.block.value][site.boundary.index]) <= ancestry.Before(*statement) &&
          (return_arm ? ancestry.Contains(site.boundary.block, *statement) :
                        ancestry.Before(*statement) < ancestry.Before(*terminal)));
    }
    bound[i] = {site.boundary, *terminal, route.terminal, region, end.index, wrapper, return_arm};
  }
  return bound;
}
bool Tail(const std::vector<StmtId>& children, std::size_t first,
          const std::vector<StmtId>& cleanup, StmtId exit) {
  return first + cleanup.size() + 1 == children.size() &&
         children.back() == exit &&
         std::equal(cleanup.begin(), cleanup.end(), children.begin() + first);
}
bool SnapshotCopies(std::span<const StmtId> copies,
                    const FinalizerRegion& region, const TreeFlow& flow,
                    const FunctionTree& tree, std::vector<std::size_t>& writes) {
  const auto stamp = std::size_t(region.region.value) + 1;
  for (const auto& pair : region.cleanup) {
    if (const auto target = flow.snapshots[pair.normal.value])
      writes[target->value] = stamp;
  }
  const auto private_symbol = [&](SymbolId id) {
    const auto& symbol = tree.symbols[id.value];
    return symbol.kind == BindingKind::kCompilerTemporary &&
           symbol.scope == tree.body_scope &&
           symbol.declaration == DeclarationKind::kLet;
  };
  for (const auto id : copies) {
    const auto* statement =
        std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
    if (!statement) return false;
    const auto* assignment = std::get_if<AssignmentExpr>(
        &tree.expressions[statement->expression.value].expression);
    if (!assignment) return false;
    const auto* target = std::get_if<SymbolTarget>(&assignment->target);
    if (!target || !private_symbol(target->symbol)) return false;
    const auto reason = tree.symbols[target->symbol.value].temporary;
    // Only single-definition snapshots, not mutable join/staging slots. Fresh
    // operand checks still prove their exact input SSA identity and dominance.
    if (!reason || reason == TemporaryReason::kPhiJoin ||
        reason == TemporaryReason::kParallelCopyCycle ||
        reason == TemporaryReason::kExceptionSnapshot ||
        writes[target->symbol.value] == stamp)
      return false;
    const auto& value = tree.expressions[assignment->value.value].expression;
    if (const auto* source = std::get_if<SymbolExpr>(&value)) {
      if ((!private_symbol(source->symbol) &&
           tree.symbols[source->symbol.value].kind !=
               BindingKind::kParameter) ||
          writes[source->symbol.value] == stamp)
        return false;
    } else if (!std::holds_alternative<TreeLiteral>(value))
      return false;
  }
  return true;
}
}  // namespace

void BindNotifiedReturns(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const CompletionPlan& plan, TreeFlow& flow, const FunctionTree& tree) {
  if (!flow.for_of || !evaluation.concurrent || plan.retained_returns.empty() ||
      !tree.finalizers.empty() || !plan.finalizers.empty() || !plan.yield_returns.empty()) return;
  // A notification belongs to the surviving return itself. No user cleanup
  // can be moved before IteratorClose or silently converted to a directive.
  const auto& proof = *evaluation.concurrent;
  for (const auto& route : plan.retained_returns) {
    if (route.finalizer || route.cleanup.empty()) return;
    for (auto op : route.cleanup) {
      Require(op.value < proof.members.size());
      const auto port = proof.members[op.value];
      if (!port || *port >= proof.returns.size() || proof.returns[*port].returned != route.terminal) return;
    }
  }
  auto& sites = flow.for_of->retained_close_sites;
  Require(sites.size() == plan.retained_returns.size());
  std::ranges::sort(sites, {}, &ForOfTreeFlow::RetainedCloseSite::close);
  for (std::size_t i = 0; i < sites.size(); ++i) {
    const auto& route = plan.retained_returns[i];
    const auto& boundary = sites[i].boundary;
    Require(sites[i].close == route.close && boundary.block.value < tree.statements.size());
    const auto terminal = RetainedTerminal(graph, evaluation, flow, tree, route);
    const auto* block = std::get_if<BlockStmt>(&tree.statements[boundary.block.value].statement);
    Require(block && boundary.index < block->child_count &&
        tree.children[block->first_child + boundary.index] == terminal);
    flow.for_of->closes[route.close.value] = terminal;
  }
}

void RecoverFinalizers(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
                       const CompletionPlan& plan, const TreeFlow& flow,
                       FunctionTree& tree) {
  if (plan.finalizers.empty() && plan.yield_returns.empty() && plan.retained_returns.empty()) return;
  Require(tree.finalizers.empty() && tree.yield_returns.empty());
  const auto before = Children(tree);
  auto lists = Children(tree);
  const auto positions = Positions(before);
  std::optional<StatementAncestry> retained_ancestry;
  std::vector<RetainedReturnSite> retained_returns;
  if (!plan.retained_returns.empty()) {
    retained_ancestry.emplace(tree, before);
    retained_returns = BindRetainedReturns(graph, evaluation, plan, flow, tree, *retained_ancestry, before, positions);
  }
  std::vector<std::size_t> cleanup_writes;
  cleanup_writes.resize(tree.symbols.size());
  // Reserve before taking views: moving an SSO string invalidates its view.
  // Monotone suffixes keep generated names unique; only input names need an
  // index. Sorted lookup has no attacker-controlled hash collision behavior.
  const auto new_names = plan.finalizers.size() + 2 * plan.yield_returns.size() + plan.retained_handlers.size();
  tree.names.reserve(tree.names.size() + new_names);
  std::vector<std::u16string_view> names;
  names.resize(tree.names.size());
  for (std::size_t i = 0; i < names.size(); ++i) names[i] = tree.names[i];
  std::sort(names.begin(), names.end(), [&](auto left, auto right) {
    return left < right;
  });
  std::size_t suffix = 0;
  const auto statement = [&](TreeStatement value, TreeOriginId origin) {
    const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};
    tree.statements.push_back({std::move(value), origin});
    lists.emplace_back();
    return id;
  };
  const auto block = [&](ScopeId parent, TreeOriginId origin,
                         std::vector<StmtId> children) {
    const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};
    tree.scopes.push_back({ScopeKind::kBlock, parent});
    const auto id = statement(BlockStmt{scope, 0, 0}, origin);
    lists[id.value] = std::move(children);
    return id;
  };
  const auto scope = [&](StmtId id) {
    return std::get<BlockStmt>(tree.statements[id.value].statement).scope;
  };
  const auto expression = [&](TreeExpression value, TreeOriginId origin) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(value), origin});
    return id;
  };
  const auto completion_symbol = [&](ScopeId owner) {
    std::u16string name;
    do {
      name = u"completion";
      const auto digits = std::to_string(suffix++);
      name.append(digits.begin(), digits.end());
    } while (std::binary_search(names.begin(), names.end(), name));
    const NameId name_id{static_cast<std::uint32_t>(tree.names.size())};
    const SymbolId flag{static_cast<std::uint32_t>(tree.symbols.size())};
    tree.names.push_back(std::move(name));
    tree.symbols.push_back({owner, name_id, BindingKind::kCompilerTemporary,
        DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kPendingCompletion});
    return flag;
  };
  const bool retained_edited = [&] {
    if (retained_returns.empty()) return false;
    // Until the inverse is checked together with the other completion edits,
    // the provisional selected-finally syntax has one projection owner.
    if (!plan.finalizers.empty() || !plan.yield_returns.empty()) return false;
    const auto& ancestry = *retained_ancestry;
    std::vector<const RetainedReturnSite*> sites;
    sites.reserve(retained_returns.size());
    std::vector<bool> moved(before.size());
    for (const auto& site : retained_returns) {
      if (!site.wrapper || site.close.index == site.end) return false;
      const auto& children = before[site.close.block.value];
      for (const auto id : std::span(children).subspan(site.close.index, site.end - site.close.index)) {
        // Catches inside a moved subtree run after selection. Only handlers
        // left in the protected body can cancel the pending return.
        if (moved[id.value]) return false;
        moved[id.value] = true;
        // Existing source bindings retain their original lexical declarations.
        if (std::holds_alternative<DeclarationStmt>(tree.statements[id.value].statement)) return false;
      }
      sites.push_back(&site);
    }
    std::sort(sites.begin(), sites.end(), [&](const auto* a, const auto* b) {
      if (a->wrapper != b->wrapper) return ancestry.Before(*a->wrapper) < ancestry.Before(*b->wrapper);
      return ancestry.Before(a->terminal) < ancestry.Before(b->terminal);
    });
    std::vector<SequenceEdit> edits;
    edits.reserve(sites.size());
    StmtId previous;
    for (std::size_t first = 0; first < sites.size();) {
      const auto wrapper = *sites[first]->wrapper;
      Require(first == 0 || !ancestry.Contains(previous, wrapper));
      previous = wrapper;
      const auto location = *positions[wrapper.value];
      const auto origin = tree.statements[wrapper.value].origin;
      const auto enclosure = block(scope(location.block), origin, {});
      const auto body = block(scope(enclosure), origin, {wrapper});
      const auto finalizer = block(scope(enclosure), origin, {});
      Reparent(tree, wrapper, scope(body));
      const auto flag = completion_symbol(scope(enclosure));
      FinalizerComposition composition{*sites[first]->region, enclosure};
      const auto literal = [&](std::int32_t value) { return expression(TreeLiteral{IntegerLiteral{value}}, origin); };
      const auto assign = [&](std::int32_t value) {
        return statement(ExpressionStmt{expression(AssignmentExpr{SymbolTarget{flag}, literal(value)}, origin)}, origin);
      };
      auto end = first;
      while (end != sites.size() && sites[end]->wrapper == wrapper) {
        Require(end - first < static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()));
        const auto selector = static_cast<std::int32_t>(end - first + 1);
        const auto& site = *sites[end++];
        Require(site.region == composition.region);
        composition.retained_returns.push_back({site.terminal_operation, site.terminal});
        const auto& sequence = before[site.close.block.value];
        const auto cleanup = block(scope(finalizer), origin,
            {sequence.begin() + site.close.index, sequence.begin() + site.end});
        for (const auto id : lists[cleanup.value]) {
          Reparent(tree, id, scope(cleanup));
        }
        const auto condition = expression(BinaryExpr{analysis::BinaryOperator::kStrictEqual,
            expression(SymbolExpr{flag}, origin), literal(selector)}, origin);
        const auto arm = statement(IfStmt{condition, cleanup, {}}, origin);
        lists[finalizer.value].push_back(arm);
        SequenceEdit edit{site.close.block, site.close.index, site.end, {assign(selector)}};
        if (site.return_arm) {
          const auto index = positions[site.terminal.value]->index;
          SequenceEdit detach{*site.return_arm, index, index + 1, {}};
          // A forward guard may skip the throw via a labeled block. Leave
          // that successful path before it can fall into the rethrow tail.
          if (std::holds_alternative<ThrowStmt>(tree.statements[sequence.back().value].statement))
            detach.replacement.push_back(statement(BreakStmt{cleanup, {}}, origin));
          edits.push_back(std::move(detach));
          edit.replacement.push_back(site.terminal);
        }
        edits.push_back(std::move(edit));
      }
      std::vector<StmtId> pending{wrapper};
      while (!pending.empty()) {
        const auto id = pending.back(); pending.pop_back();
        if (moved[id.value]) continue;
        const auto& syntax = tree.statements[id.value].statement;
        if (const auto* nested = std::get_if<TryStmt>(&syntax); nested && nested->handler) {
          const auto caught = nested->handler->body;
          edits.push_back({caught, 0, 0, {assign(0)}});
        }
        // Inserting resets must not change which old source subtrees we visit.
        const auto& original = tree.statements[id.value].statement;
        for (std::size_t i = 0;; ++i) {
          const auto child = StatementChild(original, i,
              [&](const BlockStmt&) { return std::span<const StmtId>(before[id.value]); });
          if (!child) break;
          pending.push_back(*child);
        }
      }
      const auto outer = statement(TryStmt{body, {}, finalizer}, origin);
      const TreeOriginId binding{static_cast<std::uint32_t>(tree.origins.size())};
      tree.origins.push_back(BindingOrigin{flag});
      lists[enclosure.value] = {statement(DeclarationStmt{flag, literal(0)}, binding), outer};
      lists[location.block.value][location.index] = enclosure;
      tree.finalizers.push_back(std::move(composition));
      first = end;
    }
    EditSequences(lists, edits);
    return true;
  }();
  // Paired and shared shapes have different source sequences. Finish paired
  // edits first; shared edits then use fresh positions and batch sibling spans.
  std::vector<SequenceEdit> shared_edits;
  std::vector<std::optional<Position>> shared_positions;
  for (const bool shared_pass : {false, true}) {
    if (plan.finalizers.empty()) break;
    if (shared_pass) shared_positions = Positions(lists);
    for (const auto& region : plan.finalizers) {
      if (region.shared_guard.has_value() != shared_pass) continue;
      const auto original = flow.tries[region.region.value];
      if (region.shared_guard) {
        const auto guard = flow.statements[region.shared_guard->value];
        if (!original || !guard || !shared_positions[original->value] ||
            !shared_positions[guard->value])
          continue;
        const auto location = *shared_positions[original->value],
                   end = *shared_positions[guard->value];
        if (location.block != end.block || location.index + 1 >= end.index)
          continue;
        const auto& following = lists[location.block.value];
        if (end.index >= following.size() ||
            following[location.index] != *original ||
            following[end.index] != *guard)
          continue;
        bool declarations = false;
        for (auto i = location.index + 1; i < end.index; ++i) {
          declarations |= std::holds_alternative<DeclarationStmt>(
              tree.statements[following[i].value].statement);
        }
        if (declarations) continue;
        const auto origin = tree.statements[original->value].origin;
        std::vector<StmtId> cleanup(following.begin() + location.index + 1,
                                    following.begin() + end.index);
        const auto enclosure = block(scope(location.block), origin, {});
        const auto body = block(scope(enclosure), origin, {*original});
        const auto finalizer =
            block(scope(enclosure), origin, std::move(cleanup));
        Reparent(tree, *original, scope(body));
        for (const auto id : lists[finalizer.value]) {
          Reparent(tree, id, scope(finalizer));
        }
        const auto outer = statement(TryStmt{body, {}, finalizer}, origin);
        lists[enclosure.value] = {outer};
        shared_edits.push_back(
            {location.block, location.index, end.index, {enclosure}});
        tree.finalizers.push_back({region.region, enclosure});
        continue;
      }
      const auto normal = Roots(region, flow, false);
      const auto exceptional = Roots(region, flow, true);
      const auto returning =
          region.transfer && !normal.empty() ? std::optional{normal.back()}
          : region.normal_exit ? flow.statements[region.normal_exit->value]
                               : std::nullopt;
      const auto throwing =
          region.transfer && !exceptional.empty()
              ? std::optional{exceptional.back()}
          : region.exceptional_exit
              ? flow.statements[region.exceptional_exit->value]
              : std::nullopt;
      if (!original || !returning || !throwing || !positions[original->value])
        continue;
      const auto inner =
          std::get<TryStmt>(tree.statements[original->value].statement);
      const auto handler = inner.handler->body;
      const auto location = *positions[original->value];
      const bool replaces = region.replacement.has_value();
      const bool body_tail = region.placement == CleanupPlacement::kBodyTail;
      const bool falls_through =
          !replaces && std::holds_alternative<NormalCompletion>(region.normal);
      const auto& following = lists[location.block.value];
      const auto cleanup_end = location.index + 1 + normal.size();
      // Normal completion may end this block and enter its enclosing region.
      // A preserved return/throw requires a trailing statement in the same
      // block.
      if (body_tail) {
        if (!replaces || !region.transfer || !region.cleanup.empty() ||
            normal.size() != 1 || lists[inner.body.value].empty() ||
            lists[inner.body.value].back() != normal.front() ||
            location.index + 1 != following.size())
          continue;
      } else if (normal.empty() || exceptional.empty() ||
                 cleanup_end > following.size() ||
                 (!replaces && !falls_through &&
                  cleanup_end == following.size()) ||
                 (!falls_through && following.back() != *returning) ||
                 !std::equal(normal.begin(), normal.end(),
                             following.begin() + location.index + 1))
        continue;
      std::vector<StmtId> protected_children{*original};
      if (replaces) {
        if ((!body_tail && cleanup_end != following.size()) ||
            normal.back() != *returning || exceptional.back() != *throwing)
          continue;
      } else if (!falls_through) {
        const auto copies = std::span<const StmtId>(following).subspan(
            cleanup_end, following.size() - cleanup_end - 1);
        if (!SnapshotCopies(copies, region, flow, tree, cleanup_writes))
          continue;
        protected_children.insert(protected_children.end(), copies.begin(),
                                  copies.end());
        protected_children.push_back(*returning);
      }
      const auto& caught = lists[handler.value];
      const auto preserved_exit = replaces ? 0U : 1U;
      if (caught.size() < exceptional.size() + preserved_exit) continue;
      const auto prefix = caught.size() - exceptional.size() - preserved_exit;
      if (replaces) {
        if (!std::equal(exceptional.begin(), exceptional.end(),
                        caught.begin() + prefix))
          continue;
      } else if (!Tail(caught, prefix, exceptional, *throwing))
        continue;
      // Moving completion before cleanup cannot introduce a GetValue or throw.
      // The plan has separately established payload availability/identity.
      if (!replaces && !falls_through) {
        if (!LeafCompletion(tree, *returning) ||
            !LeafCompletion(tree, *throwing))
          continue;
      }
      if (falls_through &&
          !Leaf(tree,
                std::get<ThrowStmt>(tree.statements[throwing->value].statement)
                    .value))
        continue;
      std::vector<StmtId> continuation;
      if (falls_through)
        continuation.assign(following.begin() + cleanup_end, following.end());
      const auto origin = tree.statements[original->value].origin;
      const auto enclosure = block(scope(location.block), origin, {});
      const auto body =
          block(scope(enclosure), origin, std::move(protected_children));
      const auto finalizer = block(scope(enclosure), origin, {});
      const auto normal_body = block(scope(finalizer), origin, normal);
      const auto exceptional_body =
          block(scope(finalizer), origin, exceptional);
      tree.scopes[scope(inner.body).value].parent = scope(body);
      tree.scopes[scope(handler).value].parent = scope(body);
      const auto flag = completion_symbol(scope(enclosure));
      const auto reset = expression(TreeLiteral{BooleanLiteral{false}}, origin);
      const auto set = expression(TreeLiteral{BooleanLiteral{true}}, origin);
      const auto assign =
          expression(AssignmentExpr{SymbolTarget{flag}, set}, origin);
      const auto condition = expression(SymbolExpr{flag}, origin);
      const auto route =
          statement(IfStmt{condition, exceptional_body, normal_body}, origin);
      lists[finalizer.value] = {route};
      const auto outer = statement(TryStmt{body, {}, finalizer}, origin);
      const TreeOriginId binding{
          static_cast<std::uint32_t>(tree.origins.size())};
      tree.origins.push_back(BindingOrigin{flag});
      const auto declaration = statement(DeclarationStmt{flag, reset}, binding);
      const auto pending = statement(ExpressionStmt{assign}, origin);
      lists[enclosure.value] = {declaration, outer};
      lists[handler.value].resize(prefix);
      lists[handler.value].push_back(pending);
      if (!replaces) lists[handler.value].push_back(*throwing);
      if (body_tail) lists[inner.body.value].pop_back();
      lists[location.block.value].resize(location.index);
      lists[location.block.value].push_back(enclosure);
      lists[location.block.value].insert(lists[location.block.value].end(),
                                         continuation.begin(),
                                         continuation.end());
      tree.finalizers.push_back({region.region, enclosure});
    }
  }
  EditSequences(lists, shared_edits);
  std::vector<std::optional<Position>> yield_positions;
  std::optional<StatementAncestry> yield_ancestry;
  if (!plan.yield_returns.empty()) {
    yield_positions = Positions(lists);
    yield_ancestry.emplace(tree, lists);
  }
  std::vector<SequenceEdit> yield_edits;
  for (const auto& route : plan.yield_returns) {
    const auto yielded = flow.statements[route.yield.value],
               branch = flow.statements[route.branch.value],
               completion = route.completion ? flow.statements[route.completion->value] : std::nullopt;
    Require(yielded && branch && (!route.completion || completion) &&
        yield_positions[yielded->value] && yield_positions[branch->value]);
    const auto location = *yield_positions[yielded->value], guard_location = *yield_positions[branch->value];
    // A forward label may begin between the yield and its dispatch.
    // Climb only ordinary block children, never a try or selection arm.
    // The protocol owner already sealed the control edge and all entries.
    auto dispatch = guard_location;
    while (dispatch.block != location.block) {
      const auto& parent = yield_positions[dispatch.block.value];
      Require(parent.has_value());
      dispatch = *parent;
    }
    Require(location.index < dispatch.index);
    const auto* guard = std::get_if<IfStmt>(&tree.statements[branch->value].statement);
    Require(guard != nullptr);
    // The pinned resume adapter identifies RETURN as the original fallthrough
    // outcome. Native If may invert that predicate; use fresh TreeFlow polarity
    // rather than treating consequent/alternate positions as semantic roles.
    const auto return_arm = flow.branch_polarity[route.branch.value] == BranchPolarity::kFallthrough
        ? std::optional{guard->consequent} : guard->alternate;
    const auto next_arm = flow.branch_polarity[route.branch.value] == BranchPolarity::kTaken
        ? std::optional{guard->consequent} : guard->alternate;
    auto placement = YieldCleanupPlacement::kBranchArm;
    std::optional<StmtId> cleanup_arm;
    std::optional<StmtId> completion_block;
    std::optional<Position> completion_site;
    if (completion) {
      Require(yield_positions[completion->value].has_value());
      completion_site = *yield_positions[completion->value];
      completion_block = completion_site->block;
    }
    std::vector<StmtId> cleanup;
    std::uint32_t cleanup_first = 0;
    if (return_arm && !lists[return_arm->value].empty()) {
      if (completion) Require(yield_ancestry->Contains(*return_arm, *completion));
      cleanup_arm = return_arm;
      auto& arm = lists[return_arm->value];
      cleanup = std::move(arm); arm = completion ? std::vector<StmtId>{*completion} : std::vector<StmtId>{};
    } else {
      // An early-exiting NEXT arm can leave the RETURN corridor as the
      // following sequence. Consume that existing placement, not a different
      // control algorithm or an artificial else branch.
      Require(!return_arm || lists[return_arm->value].empty());
      Require(!completion || yield_positions[completion->value].has_value());
      // With no preserving completion the entire RETURN suffix is abrupt;
      // all its real return/throw nodes move into native finally, not just
      // their preceding effects. The inverse projection restores every root.
      const Position end{guard_location.block, static_cast<std::uint32_t>(lists[guard_location.block.value].size())};
      Require(end.index > guard_location.index);
      if (completion) Require(yield_ancestry->Contains(end.block, *completion) &&
          (!next_arm || !yield_ancestry->Contains(*next_arm, *completion)));
      const auto& following = lists[end.block.value];
      cleanup_first = guard_location.index + 1;
      cleanup.assign(following.begin() + cleanup_first, following.end());
      yield_edits.push_back({end.block, guard_location.index + 1, end.index,
          completion ? std::vector<StmtId>{*completion} : std::vector<StmtId>{}});
      placement = YieldCleanupPlacement::kFollowing;
    }
    // Keep the certified NEXT-only dispatch/terminal in the AST for SSA audit;
    // it is unreachable for native RETURN. Move its real cleanup roots once,
    // rather than duplicating effects or inventing access to RETURN's payload.
    const auto origin = tree.statements[yielded->value].origin;
    const auto enclosure = block(scope(location.block), origin, {});
    const auto protected_body = block(scope(enclosure), origin, {});
    const auto yield_body = block(scope(protected_body), origin, {*yielded});
    const auto catch_body = block(scope(protected_body), origin, {});
    tree.scopes[scope(catch_body).value].kind = ScopeKind::kCatch;
    const auto finalizer = block(scope(enclosure), origin, {});
    const auto cleanup_body = block(scope(finalizer), origin, std::move(cleanup));
    std::optional<StmtId> preserving_exit;
    if (completion) {
      const auto terminal_origin = tree.statements[completion->value].origin;
      preserving_exit = statement(BreakStmt{cleanup_body, {}}, terminal_origin);
      // The original terminal remains an owned NEXT-audit marker outside this
      // cleanup. Break leaves precisely this native finalizer region, executes
      // intervening finally blocks and preserves the caller's pending RETURN.
      auto& roots = completion_site->block == guard_location.block ||
          (placement == YieldCleanupPlacement::kBranchArm && cleanup_arm == completion_site->block)
          ? lists[cleanup_body.value] : lists[completion_site->block.value];
      const auto index = completion_site->block == guard_location.block ? completion_site->index - cleanup_first : completion_site->index;
      Require(index < roots.size() && roots[index] == *completion); roots[index] = *preserving_exit;
    }
    for (const auto child : lists[cleanup_body.value]) { Reparent(tree, child, scope(cleanup_body)); }
    const auto symbol = [&](ScopeId owner, bool caught) {
      std::u16string name;
      do {
        name = caught ? u"resumeError" : u"returnPending";
        const auto digits = std::to_string(suffix++); name.append(digits.begin(), digits.end());
      } while (std::binary_search(names.begin(), names.end(), name));
      const NameId name_id{static_cast<std::uint32_t>(tree.names.size())};
      const SymbolId id{static_cast<std::uint32_t>(tree.symbols.size())};

      tree.names.push_back(std::move(name));
      tree.symbols.push_back({owner, name_id, caught ? BindingKind::kCatchParameter : BindingKind::kCompilerTemporary,
          caught ? DeclarationKind::kCatchParameter : DeclarationKind::kLet, NameEvidence::kSynthesized,
          caught ? std::nullopt : std::optional{TemporaryReason::kPendingCompletion}});
      return id;
    };
    const auto flag = symbol(scope(enclosure), false), caught = symbol(scope(catch_body), true);
    const auto clear = [&] {
      const auto value = expression(TreeLiteral{BooleanLiteral{false}}, origin);
      return statement(ExpressionStmt{expression(AssignmentExpr{SymbolTarget{flag}, value}, origin)}, origin);
    };
    const auto caught_value = expression(SymbolExpr{caught}, origin);
    lists[catch_body.value] = {clear(), statement(ThrowStmt{caught_value}, origin)};
    const auto inner = statement(TryStmt{yield_body, CatchClause{caught, catch_body}, {}}, origin);
    lists[protected_body.value] = {inner, clear()};
    const auto condition = expression(SymbolExpr{flag}, origin);
    lists[finalizer.value] = {statement(IfStmt{condition, cleanup_body, {}}, origin)};
    const auto outer = statement(TryStmt{protected_body, {}, finalizer}, origin);
    const auto initial = expression(TreeLiteral{BooleanLiteral{true}}, origin);
    const TreeOriginId binding{static_cast<std::uint32_t>(tree.origins.size())};
    tree.origins.push_back(BindingOrigin{flag});
    lists[enclosure.value] = {statement(DeclarationStmt{flag, initial}, binding), outer};
    lists[location.block.value][location.index] = enclosure;
    tree.yield_returns.push_back({route.yield, enclosure, *branch, completion, placement, completion_block, preserving_exit, cleanup_arm});
  }
  EditSequences(lists, yield_edits);
  if (!retained_edited && tree.finalizers.empty() && tree.yield_returns.empty()) return;
  const auto after = Positions(lists);
  for (auto& anchor : tree.anchors) {
    anchor.position = Remap(anchor.position, before, after);
  }
  tree.children.clear();
  for (std::size_t i = 0; i < lists.size(); ++i) {
    if (auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement)) {
      block->first_child = static_cast<std::uint32_t>(tree.children.size());
      block->child_count = static_cast<std::uint32_t>(lists[i].size());
      tree.children.insert(tree.children.end(), lists[i].begin(),
                           lists[i].end());
    }
  }
}

CompletionTreeView::CompletionTreeView(const FunctionTree& tree,
                                       const CompletionPlan& plan)
    : tree_(tree) {
  if (tree.finalizers.empty() && tree.yield_returns.empty()) return;
  auto lists = Children(tree);
  const auto before = Children(tree);
  const auto positions = Positions(lists);
  blocks_.resize(tree.statements.size());
  parents_.resize(tree.statements.size());
  children_.reserve(tree.children.size());
  const auto symbol_count = tree.finalizers.size() + 2 * tree.yield_returns.size();
  symbols_.reserve(symbol_count);
  corridors_.reserve(tree.finalizers.size());
  constexpr std::size_t kRoutingExpressions =
      4;  // reset, set, assignment, condition
  constexpr std::size_t kYieldRoutingExpressions =
      7;  // initial flag, two clears/assignments, caught value, condition
  const auto expression_count = tree.finalizers.size() * kRoutingExpressions +
      tree.yield_returns.size() * kYieldRoutingExpressions;
  expressions_.reserve(expression_count);
  yield_routes_.reserve(tree.yield_returns.size());
  std::vector<const FinalizerRegion*> regions;
  std::size_t region_count = 0;
  for (const auto& region : plan.finalizers)
    region_count = std::max(region_count, std::size_t(region.region.value) + 1);
  regions.resize(region_count);
  std::vector<std::uint8_t> consumed;
  consumed.resize(region_count);
  for (const auto& region : plan.finalizers)
    regions[region.region.value] = &region;
  const auto block = [&](StmtId id) -> const BlockStmt& {
    Require(id.value < tree.statements.size());
    const auto* node =
        std::get_if<BlockStmt>(&tree.statements[id.value].statement);
    Require(node != nullptr);
    return *node;
  };
  // Restoring the original sibling sequence does not undo Reparent.
  // Verify direct try and labeled block roots against their actual cleanup scope.
  const auto cleanup_parents = [&](StmtId cleanup) {
    const auto scope = block(cleanup).scope;
    for (const auto id : lists[cleanup.value]) {
      if (std::holds_alternative<TryStmt>(tree.statements[id.value].statement) ||
          std::holds_alternative<BlockStmt>(tree.statements[id.value].statement))
        parents_[id.value] = scope;
    }
  };
  const auto boolean = [&](ExprId id, bool value, TreeOriginId origin) {
    const auto* literal =
        std::get_if<TreeLiteral>(&tree.expressions[id.value].expression);
    Require(literal && std::holds_alternative<BooleanLiteral>(*literal) &&
            std::get<BooleanLiteral>(*literal).value == value &&
            tree.expressions[id.value].origin == origin);
  };
  std::vector<SequenceEdit> retained_edits;
  std::map<StmtId, std::optional<StmtId>> breaks;
  if (std::ranges::any_of(plan.retained_returns, [](const auto& r) { return r.return_guard.has_value(); })) {
    for (std::uint32_t i = 0; i < tree.statements.size(); ++i) {
      if (const auto* jump = std::get_if<BreakStmt>(&tree.statements[i].statement)) {
        auto [it, inserted] = breaks.emplace(jump->target, StmtId{i});
        if (!inserted) it->second.reset();
      }
    }
  }
  std::vector<const CompletionPlan::RetainedReturn*> retained_routes;
  if (std::ranges::any_of(tree.finalizers, [](const auto& region) { return !region.retained_returns.empty(); })) {
    retained_routes.resize(plan.retained_returns.size());
    for (std::size_t i = 0; i < retained_routes.size(); ++i) {
      retained_routes[i] = &plan.retained_returns[i];
    }
    std::sort(retained_routes.begin(), retained_routes.end(), [&](const auto* a, const auto* b) {
      return a->terminal < b->terminal;
    });
    retained_.resize(retained_routes.size());
  }
  const auto restore_retained = [&](const FinalizerComposition& recovered) {
    const auto enclosure = recovered.enclosure;
    Require(enclosure.value < positions.size() && positions[enclosure.value] && lists[enclosure.value].size() == 2);
    const auto declaration_id = lists[enclosure.value].front();
    const auto outer_id = lists[enclosure.value].back();
    const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[declaration_id.value].statement);
    const auto* outer = std::get_if<TryStmt>(&tree.statements[outer_id.value].statement);
    Require(declaration && declaration->initializer && outer && !outer->handler && outer->finalizer &&
        lists[outer->body.value].size() == 1);
    const auto flag = declaration->symbol;
    const auto& symbol = tree.symbols[flag.value];
    Require(symbol.scope == block(enclosure).scope && symbol.kind == BindingKind::kCompilerTemporary &&
        symbol.declaration == DeclarationKind::kLet && symbol.temporary == TemporaryReason::kPendingCompletion);
    const auto original = lists[outer->body.value].front();
    const auto* inner = std::get_if<TryStmt>(&tree.statements[original.value].statement);
    const auto* try_origin = std::get_if<TryOrigin>(&tree.origins[tree.statements[original.value].origin.value]);
    Require(inner && inner->handler && !inner->finalizer && try_origin && try_origin->region == recovered.region);
    const auto literal = [&](ExprId id, std::int32_t expected) {
      const auto* value = std::get_if<TreeLiteral>(&tree.expressions[id.value].expression);
      const auto* scalar = value ? std::get_if<IntegerLiteral>(value) : nullptr;
      Require(scalar && scalar->value == expected);
      expressions_.push_back(id);
    };
    const auto assignment = [&](StmtId id, std::int32_t expected) {
      const auto* expression = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
      Require(expression != nullptr);
      const auto* assign = std::get_if<AssignmentExpr>(&tree.expressions[expression->expression.value].expression);
      const auto* target = assign ? std::get_if<SymbolTarget>(&assign->target) : nullptr;
      Require(target && target->symbol == flag);
      expressions_.push_back(expression->expression);
      literal(assign->value, expected);
    };
    literal(*declaration->initializer, 0);
    symbols_.push_back(flag);
    const auto& cleanup_tests = lists[outer->finalizer->value];
    Require(cleanup_tests.size() == recovered.retained_returns.size());
    for (std::size_t i = 0; i < cleanup_tests.size(); ++i) {
      const auto& receipt = recovered.retained_returns[i];
      Require(i < static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()));
      const auto selector = static_cast<std::int32_t>(i + 1);
      const auto found = std::lower_bound(retained_routes.begin(), retained_routes.end(), receipt.terminal,
          [&](const auto* candidate, auto value) { return candidate->terminal < value; });
      Require(found != retained_routes.end() && (*found)->terminal == receipt.terminal && (*found)->finalizer &&
          plan.retained_handlers[*(*found)->finalizer].region == recovered.region);
      auto& bound = retained_[found - retained_routes.begin()];
      Require(!bound.plan && receipt.statement.value < positions.size() && positions[receipt.statement.value] &&
          std::holds_alternative<ReturnStmt>(tree.statements[receipt.statement.value].statement) &&
          LeafCompletion(tree, receipt.statement));
      const auto* test = std::get_if<IfStmt>(&tree.statements[cleanup_tests[i].value].statement);
      Require(test && !test->alternate);
      const auto* compared = std::get_if<BinaryExpr>(&tree.expressions[test->condition.value].expression);
      Require(compared && compared->operation == analysis::BinaryOperator::kStrictEqual);
      const auto* read = std::get_if<SymbolExpr>(&tree.expressions[compared->left.value].expression);
      Require(read && read->symbol == flag);
      expressions_.push_back(test->condition); expressions_.push_back(compared->left);
      literal(compared->right, selector);
      const auto placement = *positions[receipt.statement.value];
      Require(placement.index > 0);
      assignment(before[placement.block.value][placement.index - 1], selector);
      cleanup_parents(test->consequent);
      auto end = placement.index;
      if ((*found)->return_guard) {
        const auto& cleanup = before[test->consequent.value];
        Require(!cleanup.empty());
        if (std::holds_alternative<ThrowStmt>(tree.statements[cleanup.back().value].statement)) {
          const auto found_break = breaks.find(test->consequent);
          Require(found_break != breaks.end() && found_break->second && positions[found_break->second->value]);
          const auto at = *positions[found_break->second->value];
          Require(at.index + 1 == before[at.block.value].size());
          retained_edits.push_back({at.block, at.index, at.index + 1, {receipt.statement}});
        } else {
          const auto arm = ReturnArm(tree, before, cleanup.back(), {});
          retained_edits.push_back({arm, 0, 0, {receipt.statement}});
        }
        ++end;
      }
      retained_edits.push_back({placement.block, placement.index - 1, end, std::move(lists[test->consequent.value])});
      bound = {*found, recovered.region, original, outer_id, receipt.statement, cleanup_tests[i], test->consequent};
    }
    std::vector<StmtId> pending{original};
    while (!pending.empty()) {
      const auto id = pending.back(); pending.pop_back();
      const auto& syntax = tree.statements[id.value].statement;
      if (const auto* nested = std::get_if<TryStmt>(&syntax); nested && nested->handler) {
        const auto caught = nested->handler->body;
        Require(!before[caught.value].empty());
        assignment(before[caught.value].front(), 0);
        retained_edits.push_back({caught, 0, 1, {}});
      }
      for (std::size_t i = 0;; ++i) {
        const auto child = StatementChild(syntax, i,
            [&](const BlockStmt&) { return std::span<const StmtId>(before[id.value]); });
        if (!child) break;
        pending.push_back(*child);
      }
    }
    const auto location = *positions[enclosure.value];
    lists[location.block.value][location.index] = original;
    parents_[original.value] = block(outer->body).scope;
    lists[enclosure.value].clear();
    lists[outer->body.value].clear();
    lists[outer->finalizer->value].clear();
  };
  for (const auto& recovered : tree.finalizers) {
    if (!recovered.retained_returns.empty()) restore_retained(recovered);
  }
  EditSequences(lists, retained_edits);
  std::vector<SequenceEdit> shared_edits;
  std::vector<std::optional<Position>> shared_positions;
  for (const bool shared_pass : {false, true}) {
    if (shared_pass) shared_positions = Positions(lists);
    for (const auto& recovered : tree.finalizers) {
      if (!recovered.retained_returns.empty()) continue;
      Require(recovered.region.value < regions.size() &&
              regions[recovered.region.value]);
      const auto* region = regions[recovered.region.value];
      if (region->shared_guard.has_value() != shared_pass) continue;
      Require(!consumed[recovered.region.value]);
      consumed[recovered.region.value] = 1;
      if (region->shared_guard) {
        const auto enclosure = recovered.enclosure;
        const auto enclosure_scope = block(enclosure).scope;
        Require(shared_positions[enclosure.value].has_value() &&
                lists[enclosure.value].size() == 1);
        const auto outer_id = lists[enclosure.value].front();
        const auto* outer =
            std::get_if<TryStmt>(&tree.statements[outer_id.value].statement);
        Require(outer && !outer->handler && outer->finalizer &&
                lists[outer->body.value].size() == 1);
        const auto inner_id = lists[outer->body.value].front();
        const auto* inner =
            std::get_if<TryStmt>(&tree.statements[inner_id.value].statement);
        Require(inner && inner->handler && !inner->finalizer);
        const auto origin = tree.statements[inner_id.value].origin;
        const auto* source =
            std::get_if<TryOrigin>(&tree.origins[origin.value]);
        Require(source && source->region == recovered.region);
        const auto finalizer = *outer->finalizer;
        Require(!lists[finalizer.value].empty() &&
                tree.scopes[block(outer->body).scope.value].parent ==
                    enclosure_scope &&
                tree.scopes[block(finalizer).scope.value].parent ==
                    enclosure_scope);
        for (const auto id : {enclosure, outer_id, outer->body, finalizer})
          Require(tree.statements[id.value].origin == origin);
        const auto location = *shared_positions[enclosure.value];
        auto& parent = lists[location.block.value];
        Require(location.index + 1 < parent.size());
        const auto guard = parent[location.index + 1];
        Require(std::holds_alternative<IfStmt>(
            tree.statements[guard.value].statement));
        std::vector<StmtId> expanded{inner_id};
        expanded.insert(expanded.end(), lists[finalizer.value].begin(),
                        lists[finalizer.value].end());
        shared_edits.push_back({location.block, location.index,
                                location.index + 1, std::move(expanded)});
        parents_[inner_id.value] = block(outer->body).scope;
        cleanup_parents(finalizer);
        shared_.push_back(
            {*region->shared_guard, guard, recovered.region, inner_id});
        lists[enclosure.value].clear();
        lists[outer->body.value].clear();
        lists[finalizer.value].clear();
        continue;
      }
      const bool replaces = region->replacement.has_value();
      const bool falls_through =
          !replaces && std::holds_alternative<NormalCompletion>(region->normal);
      const auto enclosure = recovered.enclosure;
      const auto enclosure_scope = block(enclosure).scope;
      Require(positions[enclosure.value].has_value() &&
              lists[enclosure.value].size() == 2);
      const auto declaration_id = lists[enclosure.value][0];
      const auto* declaration = std::get_if<DeclarationStmt>(
          &tree.statements[declaration_id.value].statement);
      const auto outer_id = lists[enclosure.value][1];
      const auto* outer =
          std::get_if<TryStmt>(&tree.statements[outer_id.value].statement);
      Require(declaration && declaration->initializer && outer &&
              !outer->handler && outer->finalizer);
      const auto flag = declaration->symbol;
      const auto& symbol = tree.symbols[flag.value];
      Require(symbol.scope == enclosure_scope &&
              symbol.kind == BindingKind::kCompilerTemporary &&
              symbol.declaration == DeclarationKind::kLet &&
              symbol.temporary == TemporaryReason::kPendingCompletion);
      const auto body_scope = block(outer->body).scope;
      Require(replaces || falls_through ? lists[outer->body.value].size() == 1
                                        : lists[outer->body.value].size() >= 2);
      const auto inner_id = lists[outer->body.value][0];
      const auto return_id =
          replaces || falls_through
              ? std::optional<StmtId>{}
              : std::optional{lists[outer->body.value].back()};
      const auto* inner =
          std::get_if<TryStmt>(&tree.statements[inner_id.value].statement);
      Require(inner && inner->handler && !inner->finalizer);
      if (return_id) {
        Require(LeafCompletion(tree, *return_id));
      }
      const auto origin = tree.statements[inner_id.value].origin;
      const auto* source = std::get_if<TryOrigin>(&tree.origins[origin.value]);
      Require(source && source->region == recovered.region);
      const auto handler = inner->handler->body;
      const auto pending_tail = replaces ? 1U : 2U;
      Require(lists[handler.value].size() >= pending_tail);
      const auto pending_id =
          lists[handler.value][lists[handler.value].size() - pending_tail];
      const auto throw_id = replaces
                                ? std::optional<StmtId>{}
                                : std::optional{lists[handler.value].back()};
      const auto* pending = std::get_if<ExpressionStmt>(
          &tree.statements[pending_id.value].statement);
      Require(pending != nullptr);
      if (throw_id) {
        const auto* throwing =
            std::get_if<ThrowStmt>(&tree.statements[throw_id->value].statement);
        Require(throwing && Leaf(tree, throwing->value));
      }
      const auto* assignment = std::get_if<AssignmentExpr>(
          &tree.expressions[pending->expression.value].expression);
      Require(assignment &&
              std::holds_alternative<SymbolTarget>(assignment->target) &&
              std::get<SymbolTarget>(assignment->target).symbol == flag);
      const auto finalizer = *outer->finalizer;
      const auto finalizer_scope = block(finalizer).scope;
      Require(lists[finalizer.value].size() == 1);
      const auto route_id = lists[finalizer.value][0];
      const auto* route =
          std::get_if<IfStmt>(&tree.statements[route_id.value].statement);
      Require(route && route->alternate);
      const auto exceptional = route->consequent;
      const auto normal = *route->alternate;
      const auto* condition = std::get_if<SymbolExpr>(
          &tree.expressions[route->condition.value].expression);
      Require(condition && condition->symbol == flag &&
              tree.expressions[route->condition.value].origin == origin &&
              tree.expressions[pending->expression.value].origin == origin);
      boolean(*declaration->initializer, false, origin);
      boolean(assignment->value, true, origin);
      for (const auto id : {enclosure, outer->body, finalizer, normal,
                            exceptional, outer_id, pending_id, route_id})
        Require(tree.statements[id.value].origin == origin);
      Require(tree.scopes[body_scope.value].parent == enclosure_scope &&
              tree.scopes[finalizer_scope.value].parent == enclosure_scope &&
              tree.scopes[block(normal).scope.value].parent ==
                  finalizer_scope &&
              tree.scopes[block(exceptional).scope.value].parent ==
                  finalizer_scope);
      const auto location = *positions[enclosure.value];
      auto& parent = lists[location.block.value];
      Require(falls_through || location.index + 1 == parent.size());
      std::vector<StmtId> continuation(parent.begin() + location.index + 1,
                                       parent.end());
      parent.resize(location.index);
      parent.push_back(inner_id);
      if (region->placement == CleanupPlacement::kBodyTail) {
        Require(replaces && region->transfer && region->cleanup.empty() &&
                lists[normal.value].size() == 1);
        lists[inner->body.value].push_back(lists[normal.value].front());
      } else {
        parent.insert(parent.end(), lists[normal.value].begin(),
                      lists[normal.value].end());
      }
      if (return_id) {
        parent.insert(parent.end(), lists[outer->body.value].begin() + 1,
                      lists[outer->body.value].end() - 1);
        parent.push_back(*return_id);
      }
      parent.insert(parent.end(), continuation.begin(), continuation.end());
      auto& caught = lists[handler.value];
      caught.resize(caught.size() - pending_tail);
      caught.insert(caught.end(), lists[exceptional.value].begin(),
                    lists[exceptional.value].end());
      if (throw_id) caught.push_back(*throw_id);
      parents_[inner_id.value] = body_scope;
      symbols_.push_back(flag);
      expressions_.insert(expressions_.end(),
                          {*declaration->initializer, assignment->value,
                           pending->expression, route->condition});
      corridors_.push_back({region, normal, exceptional, outer->body});
      for (const auto id :
           {enclosure, outer->body, finalizer, normal, exceptional})
        lists[id.value].clear();
    }
  }
  std::size_t retained_effects = 0;
  for (const auto& route : retained_) {
    Require(route.plan != nullptr);
    retained_effects += route.plan->cleanup.size();
  }
  for (const auto& corridor : corridors_) retained_effects += corridor.plan->cleanup.size();
  retained_effects_.reserve(retained_effects);
  for (const auto& route : retained_) {
    const auto cleanup_scope = block(route.cleanup).scope;
    for (const auto operation : route.plan->cleanup) {
      retained_effects_.push_back({operation, cleanup_scope, route.plan->protection});
    }
  }
  // Pair already checked the original throw destinations and effects.
  // Only the exceptional copy leaves its handler for the selected finally
  // arm. Finish independently checks the exact roots of both copies.
  for (const auto& corridor : corridors_) {
    const auto scope = block(corridor.exceptional).scope;
    const analysis::CatchScope handler{corridor.plan->region, analysis::CatchPart::kHandler};
    for (const auto& pair : corridor.plan->cleanup)
      retained_effects_.push_back({pair.exceptional, scope, handler});
  }
  std::sort(retained_effects_.begin(), retained_effects_.end(), [&](const auto& a, const auto& b) {
    return a.operation < b.operation;
  });
  EditSequences(lists, shared_edits);
  // Reverse only the checked syntax routing around native yield. The original
  // RETURN guard/terminal remain owned nodes; restore their cleanup prefix for
  // the same SSA/edge checker, without maintaining a second source tree.
  const auto yield_positions = Positions(lists);
  Require(tree.yield_returns.size() == plan.yield_returns.size());
  const StatementAncestry yield_ancestry(tree, lists);
  std::vector<SequenceEdit> yield_edits;
  for (std::size_t i = 0; i < tree.yield_returns.size(); ++i) {
    const auto& recovered = tree.yield_returns[i]; const auto& route = plan.yield_returns[i];
    Require(recovered.enclosure.value < lists.size() && recovered.branch.value < lists.size() &&
        (!recovered.completion || recovered.completion->value < lists.size()) &&
        (!recovered.completion_block || recovered.completion_block->value < lists.size()) &&
        (!recovered.preserving_exit || recovered.preserving_exit->value < lists.size()) &&
        (!recovered.cleanup_arm || recovered.cleanup_arm->value < lists.size()));
    Require(recovered.yield == route.yield && yield_positions[recovered.enclosure.value] &&
        recovered.completion.has_value() == route.completion.has_value());
    const auto enclosure = recovered.enclosure;
    const auto& header = lists[enclosure.value]; Require(header.size() == 2);
    const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[header[0].value].statement);
    const auto* outer = std::get_if<TryStmt>(&tree.statements[header[1].value].statement);
    Require(declaration && declaration->form == DeclarationForm::kVariable && declaration->initializer &&
        outer && !outer->handler && outer->finalizer);
    const auto flag = declaration->symbol;
    Require(tree.symbols[flag.value].scope == block(enclosure).scope &&
        tree.symbols[flag.value].kind == BindingKind::kCompilerTemporary &&
        tree.symbols[flag.value].declaration == DeclarationKind::kLet &&
        tree.symbols[flag.value].temporary == TemporaryReason::kPendingCompletion);
    const auto& body = lists[outer->body.value]; Require(body.size() == 2);
    const auto* inner = std::get_if<TryStmt>(&tree.statements[body.front().value].statement);
    Require(inner && inner->handler && !inner->finalizer && lists[inner->body.value].size() == 1);
    const auto yielded = lists[inner->body.value].front();
    const auto origin = tree.statements[yielded.value].origin;
    boolean(*declaration->initializer, true, origin);
    const auto clear = [&](StmtId id) {
      const auto* root = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement); Require(root != nullptr);
      const auto* assign = std::get_if<AssignmentExpr>(&tree.expressions[root->expression.value].expression);
      Require(assign && std::holds_alternative<SymbolTarget>(assign->target) && std::get<SymbolTarget>(assign->target).symbol == flag);
      boolean(assign->value, false, origin);
      expressions_.push_back(assign->value); expressions_.push_back(root->expression);
      return std::pair{assign->value, root->expression};
    };
    const auto [next_value, next_write] = clear(body.back());
    const auto& caught = lists[inner->handler->body.value]; Require(caught.size() == 2);
    const auto [throw_value, throw_write] = clear(caught.front());
    const auto* rethrow = std::get_if<ThrowStmt>(&tree.statements[caught.back().value].statement); Require(rethrow != nullptr);
    const auto* caught_value = std::get_if<SymbolExpr>(&tree.expressions[rethrow->value.value].expression);
    Require(caught_value && caught_value->symbol == inner->handler->parameter);
    const auto& catch_symbol = tree.symbols[caught_value->symbol.value];
    Require(catch_symbol.kind == BindingKind::kCatchParameter && catch_symbol.scope == block(inner->handler->body).scope);
    const auto& finalizer = lists[outer->finalizer->value]; Require(finalizer.size() == 1);
    const auto* condition = std::get_if<IfStmt>(&tree.statements[finalizer.front().value].statement);
    Require(condition && !condition->alternate);
    const auto* test = std::get_if<SymbolExpr>(&tree.expressions[condition->condition.value].expression);
    Require(test && test->symbol == flag);
    const auto* guard = std::get_if<IfStmt>(&tree.statements[recovered.branch.value].statement);
    Require(guard && (!recovered.completion ||
        std::holds_alternative<ReturnStmt>(tree.statements[recovered.completion->value].statement)));
    const auto& cleanup = lists[condition->consequent.value];
    cleanup_parents(condition->consequent);
    Require(recovered.completion.has_value() == recovered.preserving_exit.has_value() &&
        recovered.completion.has_value() == recovered.completion_block.has_value());
    if (recovered.preserving_exit) {
      Require(yield_positions[recovered.preserving_exit->value] &&
          yield_ancestry.Contains(condition->consequent, *recovered.preserving_exit));
      const auto* exit = std::get_if<BreakStmt>(&tree.statements[recovered.preserving_exit->value].statement);
      Require(exit && exit->target == condition->consequent && exit->label &&
          block(condition->consequent).label == exit->label &&
          tree.statements[recovered.preserving_exit->value].origin == tree.statements[recovered.completion->value].origin);
      const auto at = *yield_positions[recovered.preserving_exit->value];
      Require(at.index < lists[at.block.value].size() && lists[at.block.value][at.index] == *recovered.preserving_exit);
      lists[at.block.value][at.index] = *recovered.completion;
    }
    switch (recovered.cleanup) {
      case YieldCleanupPlacement::kBranchArm: {
        Require(recovered.cleanup_arm && (guard->consequent == recovered.cleanup_arm || guard->alternate == recovered.cleanup_arm));
        auto& arm = lists[recovered.cleanup_arm->value];
        Require(recovered.completion ? arm.size() == 1 && arm.back() == *recovered.completion : arm.empty());
        arm.assign(cleanup.begin(), cleanup.end());
        break;
      }
      case YieldCleanupPlacement::kFollowing: {
        Require(!recovered.cleanup_arm);
        Require(yield_positions[recovered.branch.value] &&
            (!recovered.completion || yield_positions[recovered.completion->value]));
        const auto branch = *yield_positions[recovered.branch.value];
        const auto end = recovered.completion ? *yield_positions[recovered.completion->value] :
            Position{branch.block, static_cast<std::uint32_t>(lists[branch.block.value].size())};
        Require(branch.block == end.block && end.index == branch.index + 1);

        yield_edits.push_back({end.block, end.index, end.index + (recovered.completion ? 1U : 0U), cleanup});
        break;
      }
      default: Require(false);
    }
    const auto location = *yield_positions[enclosure.value]; lists[location.block.value][location.index] = yielded;
    symbols_.push_back(flag); symbols_.push_back(caught_value->symbol);
    expressions_.insert(expressions_.end(), {*declaration->initializer, rethrow->value, condition->condition});
    yield_routes_.push_back({route, yielded, recovered.branch, recovered.completion, recovered.cleanup_arm,
        {header[1], inner->handler->body,
         {enclosure, header[0], header[1], outer->body, body.front(), inner->body, body.back(),
          inner->handler->body, caught.front(), caught.back(), *outer->finalizer, finalizer.front()},
         {*declaration->initializer, next_value, next_write, throw_value, throw_write,
          rethrow->value, condition->condition}, flag, caught_value->symbol}});
    for (const auto id : {enclosure, outer->body, inner->body, inner->handler->body, *outer->finalizer, condition->consequent})
      lists[id.value].clear();
  }
  EditSequences(lists, yield_edits);
  const auto after = Positions(lists);
  for (const auto& recovered : tree.yield_returns) {
    if (recovered.completion) Require(after[recovered.completion->value] &&
        after[recovered.completion->value]->block == recovered.completion_block);
  }
  anchors_.resize(tree.anchors.size());
  for (std::size_t i = 0; i < tree.anchors.size(); ++i) {
    anchors_[i] = Remap(tree.anchors[i].position, before, after);
  }
  for (std::size_t i = 0; i < lists.size(); ++i) {
    if (const auto* node =
            std::get_if<BlockStmt>(&tree.statements[i].statement)) {
      blocks_[i] = {node->scope, static_cast<std::uint32_t>(children_.size()),
                    static_cast<std::uint32_t>(lists[i].size())};
      children_.insert(children_.end(), lists[i].begin(), lists[i].end());
    }
  }
}
const BlockStmt& CompletionTreeView::Block(StmtId id) const {
  return blocks_.empty()
             ? std::get<BlockStmt>(tree_.statements[id.value].statement)
             : blocks_[id.value];
}
StmtId CompletionTreeView::Child(std::uint32_t index) const {
  return blocks_.empty() ? tree_.children[index] : children_[index];
}
const AnchorPosition& CompletionTreeView::Anchor(AnchorId id) const {
  return blocks_.empty() ? tree_.anchors[id.value].position
                         : anchors_[id.value];
}
ScopeId CompletionTreeView::TryParent(StmtId id, ScopeId parent) const {
  return parents_.empty() ? parent : parents_[id.value].value_or(parent);
}
std::vector<std::optional<ScopeId>> CompletionTreeView::RetainedBoundaries() const {
  if (retained_.empty()) return {};
  std::vector<std::optional<ScopeId>> roots(tree_.scopes.size());
  for (const auto& route : retained_) {
    const auto scope = std::get<BlockStmt>(tree_.statements[route.cleanup.value].statement).scope;
    roots[scope.value] = scope;
  }
  return roots;
}
bool CompletionTreeView::RetainedProtection(analysis::OpId operation, ScopeId scope,
    std::optional<analysis::CatchScope> expected) const {
  if (retained_effects_.empty() || !expected) return false;
  const auto found = std::lower_bound(retained_effects_.begin(), retained_effects_.end(), operation,
      [&](const auto& effect, analysis::OpId value) { return effect.operation < value; });
  if (found == retained_effects_.end() || found->operation != operation || found->source != scope ||
      found->protection != *expected) return false;
  const auto after = std::next(found);
  return after == retained_effects_.end() || after->operation != operation;
}
void CompletionTreeView::Finish(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const ForOfEmissionView* iteration, TreeFlow& flow) const {
  if (!retained_.empty()) {
    Require(iteration && flow.for_of && retained_.size() == flow.for_of->retained_close_sites.size());
    auto& source = flow.for_of->retained_close_sites;
    std::sort(source.begin(), source.end(), [&](const auto& a, const auto& b) {
      return a.close < b.close;
    });
    auto& returns = flow.for_of->retained_returns;
    returns.resize(retained_.size());
    for (std::size_t i = 0; i < retained_.size(); ++i) {
      const auto& route = retained_[i];
      Require(flow.statements[route.plan->terminal.value] == route.terminal && flow.tries[route.owner.value] == route.original);
      const auto close = route.plan->close;
      const auto site = std::lower_bound(source.begin(), source.end(), close,
          [&](const auto& a, ControlId b) { return a.close < b; });
      Require(site != source.end() && site->close == close && !flow.for_of->closes[close.value]);
      const auto* native = iteration->closes[close.value];
      const auto expression = flow.expressions[route.plan->terminal.value];
      Require(native && expression && AvailableRetainedPayload(graph, evaluation, flow, tree_,
          *route.plan, *expression, native->edge));
      const auto& origin = Block(site->boundary.block);
      const auto& cleanup = std::get<BlockStmt>(tree_.statements[route.cleanup.value].statement);
      Require(site->boundary.index < origin.child_count && cleanup.child_count <= origin.child_count - site->boundary.index);
      for (std::uint32_t j = 0; j < cleanup.child_count; ++j) {
        Require(Child(origin.first_child + site->boundary.index + j) == tree_.children[cleanup.first_child + j]);
      }
      if (route.plan->return_guard) {
        Require(cleanup.child_count && site->boundary.index + cleanup.child_count == origin.child_count);
        const auto guard = tree_.children[cleanup.first_child + cleanup.child_count - 1];
        if (std::holds_alternative<ThrowStmt>(tree_.statements[guard.value].statement)) {
          Require(!route.plan->cleanup.empty() && flow.statements[route.plan->cleanup.back().value] == guard);
        } else {
          const auto* test = std::get_if<IfStmt>(&tree_.statements[guard.value].statement);
          Require(test && test->alternate);
          const auto& arm = Block(std::get<BlockStmt>(tree_.statements[test->consequent.value].statement).child_count ?
              *test->alternate : test->consequent);
          Require(arm.child_count == 1 && Child(arm.first_child) == route.terminal);
        }
      } else {
        Require(cleanup.child_count < origin.child_count - site->boundary.index &&
            Child(origin.first_child + site->boundary.index + cleanup.child_count) == route.terminal);
      }
      flow.for_of->closes[close.value] = route.terminal;
      returns[i] = {close, route.wrapper, route.terminal, route.guard, route.cleanup, route.plan->terminal,
                    route.plan->shared_rethrow};
    }
    std::sort(returns.begin(), returns.end(), [&](const auto& a, const auto& b) {
      return a.close < b.close;
    });
  }
  flow.yield_throw_relays.resize(yield_routes_.size());
  for (std::size_t i = 0; i < yield_routes_.size(); ++i) {
    const auto& route = yield_routes_[i];
    Require(flow.statements[route.plan.yield.value] == route.yielded &&
        flow.statements[route.plan.branch.value] == route.branch &&
        (!route.plan.completion || flow.statements[route.plan.completion->value] == route.completion));
    const auto& guard = std::get<IfStmt>(tree_.statements[route.branch.value].statement);
    const auto returned = flow.branch_polarity[route.plan.branch.value] == BranchPolarity::kFallthrough
        ? std::optional{guard.consequent} : guard.alternate;
    if (route.cleanup_arm) Require(returned == route.cleanup_arm);
    else Require(!returned || std::get<BlockStmt>(tree_.statements[returned->value].statement).child_count == 0);
    flow.yield_throw_relays[i] = route.throw_relay;
  }
  std::ranges::sort(flow.yield_throw_relays, [&](const auto& a, const auto& b) {
    return a.wrapper < b.wrapper;
  });
  for (const auto& shared : shared_) {
    Require(flow.statements[shared.guard.value] == shared.branch &&
            flow.tries[shared.region.value] == shared.original);
  }
  std::vector<std::size_t> cleanup_writes;
  if (!corridors_.empty()) cleanup_writes.resize(tree_.symbols.size());
  for (const auto& corridor : corridors_) {
    const auto& body =
        std::get<BlockStmt>(tree_.statements[corridor.body.value].statement);
    if (!corridor.plan->replacement && !std::holds_alternative<NormalCompletion>(corridor.plan->normal)) {
      const auto copies = std::span<const StmtId>(tree_.children).subspan(body.first_child + 1, body.child_count - 2);
      Require(SnapshotCopies(copies, *corridor.plan, flow, tree_, cleanup_writes));
    }
    for (const auto exceptional : {false, true}) {
      const auto roots = Roots(*corridor.plan, flow, exceptional);
      const auto block_id =
          exceptional ? corridor.exceptional : corridor.normal;
      const auto& block =
          std::get<BlockStmt>(tree_.statements[block_id.value].statement);
      Require(!roots.empty() && roots.size() == block.child_count &&
              std::equal(roots.begin(), roots.end(),
                         tree_.children.begin() + block.first_child));
    }
  }
  flow.completion_expressions = expressions_;
}
}  // namespace abcd::source

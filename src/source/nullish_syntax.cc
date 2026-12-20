// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "nullish_syntax.h"
#include "predicate_facts.h"
#include "expression_grammar.h"
#include "recovery_scratch.h"
#include "statement_program.h"
#include "tree_checks.h"
#include "statement_children.h"
#include "statement_expressions.h"
#include "expression_children.h"
#include <array>
#include <algorithm>
#include <bit>
#include <type_traits>
#include <limits>
#include <map>
#include <set>
namespace abcd::source {
namespace {
enum class NullishDomain : std::uint8_t { kNull, kUndefined, kOther, kCount };
constexpr auto kDomains = static_cast<std::size_t>(NullishDomain::kCount);
enum class Truth : std::uint8_t { kFalse = 1, kTrue = 2, kUnknown = 3 };
using Reference = std::variant<SymbolId, FunctionOwnerId>;
using Result = ExprId;
struct Formation {
  std::optional<ExprId> expression;
  bool preceding_read = false;
  bool valid = true;
};
Formation Follow(Formation first, Formation second) {
  // Native access retains the original reference-forming expression in its
  // entirety. Never move it ahead of an old-value read or discard a separate
  // write. These are ordering/value obligations, not guard-layout limits.
  if (second.expression && (first.preceding_read || first.expression)) first.valid = false;
  if (!first.expression) {
    first.expression = second.expression;
    first.preceding_read |= second.preceding_read;
  }
  first.valid &= second.valid;
  return first;
}
Formation Join(Formation left, Formation right) {
  left.valid &= right.valid && left.expression == right.expression;
  left.preceding_read |= right.preceding_read;
  return left;
}
struct Meaning {
  std::optional<Reference> reference;
  std::array<Truth, kDomains> truths{Truth::kUnknown, Truth::kUnknown, Truth::kUnknown};
  std::array<std::optional<Result>, kDomains> results;
  std::array<Formation, kDomains> formations;
  bool predicate = false;
};
struct PostfixPath {
  std::optional<Reference> reference;
  std::optional<ExprId> access;
};
ExprId PostfixBase(const FunctionTree& tree, ExprId access) {
  const auto& expression = tree.expressions[access.value].expression;
  if (const auto* member = std::get_if<MemberExpr>(&expression)) return member->base;
  return std::get<CallExpr>(expression).callee;
}
// Index full syntax ownership once. Private writes may disappear only when no
// capture or read outside the retained continuation can observe their binding.
// Shared preorder intervals give O(1) read containment and O(log W) write counts.
struct PrivateReads {
  std::vector<std::size_t> begin,end;
  struct Range {std::optional<std::size_t> first,last;std::uint32_t occurrences=0;bool captured=false;};
  std::vector<Range> reads;
  std::size_t expression_count;
  struct Write {SymbolId symbol;std::size_t completion;ExprId expression;std::size_t domain;};
  std::vector<std::optional<std::size_t>> parents;
  std::vector<StmtId> activations;
  std::vector<Write> writes;
  PrivateReads(const FunctionTree& tree):expression_count(tree.expressions.size()) {
    const auto count=expression_count+tree.statements.size();
    std::vector<std::optional<std::size_t>> first,last,next;
    struct Frame {std::size_t node, domain;};
    std::vector<Frame> stack;
    begin.resize(count);end.resize(count);reads.resize(tree.symbols.size());
    writes.resize(expression_count);std::size_t write_count=0;
    parents.resize(count);activations.resize(tree.statements.size());
    first.resize(count);last.resize(count);next.resize(count);stack.resize(count);
    const auto link=[&](std::size_t owner,std::size_t child) {
      RequireTree(child<count && !parents[child],TreeStructureError::kOwnership);
      parents[child]=owner;
      if(last[owner])next[*last[owner]]=child;else first[owner]=child;
      last[owner]=child;
    };
    for(std::size_t i=0;i<expression_count;++i) {
      VisitExpressionChildren(tree,tree.expressions[i].expression,[&](ExprId child){link(i,child.value);});
    }
    for(std::size_t i=0;i<tree.statements.size();++i) {
      const auto owner=expression_count+i;
      VisitStatementExpressions(tree.statements[i].statement,[&](ExprId child){link(owner,child.value);});
      StatementChildren(tree,StmtId{static_cast<std::uint32_t>(i)},[&](StmtId child){link(owner,expression_count+child.value);});
    }
    std::size_t ordinal=0;
    for(std::size_t root=0;root<count;++root) {
      if(parents[root])continue;
      std::size_t depth=0,at=root;
      for(;;) {
        begin[at]=ordinal++;
        std::size_t domain = at;
        if (at < expression_count && depth && stack[depth - 1].node < expression_count) {
          const auto parent = stack[depth - 1];
          const auto& syntax = tree.expressions[parent.node].expression;
          const auto* logical = std::get_if<LogicalExpr>(&syntax);
          const auto* conditional = std::get_if<ConditionalExpr>(&syntax);
          // These are the conditional child evaluations in the verified
          // expression tree. Native optional projections run after this index.
          if ((!logical || logical->left.value == at) &&
              (!conditional || conditional->condition.value == at)) domain = parent.domain;
        }
        if(at<expression_count) {
          const auto& expression=tree.expressions[at].expression;
          std::optional<SymbolId> symbol;
          if(const auto* read=std::get_if<SymbolExpr>(&expression))symbol=read->symbol;
          else if(const auto* update=std::get_if<UpdateExpr>(&expression))symbol=update->symbol;
          if(symbol){auto& r=reads[symbol->value];if(!r.first)r.first=begin[at];r.last=begin[at];++r.occurrences;}
        } else {
          const StmtId id{static_cast<std::uint32_t>(at-expression_count)};
          const auto parent=parents[at];
          activations[id.value]=id;
          if(parent && *parent>=expression_count) {
            const auto owner=*parent-expression_count;
            const auto& statement=tree.statements[owner].statement;
            // A loop can repeat a nested write and an exception arm can enter
            // separately. Only sequential paths in one activation share facts.
            if(!std::holds_alternative<LoopStmt>(statement) &&
                !std::holds_alternative<ForInStmt>(statement) &&
                !std::holds_alternative<ForOfStmt>(statement) &&
                !std::holds_alternative<TryStmt>(statement) &&
                !std::holds_alternative<SwitchStmt>(statement))
              activations[id.value]=activations[owner];
          }
        }
        if(first[at]){stack[depth++]={at,domain};at=*first[at];continue;}
        const auto finish = [&](std::size_t node, std::size_t activation) {
          // An enclosing assignment commits after its RHS. Use that order
          // when checking whether an earlier copy still supplies a binding.
          if (node < expression_count) {
            const auto& expression = tree.expressions[node].expression;
            std::optional<SymbolId> written;
            if (const auto* assignment = std::get_if<AssignmentExpr>(&expression)) {
              if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) written = target->symbol;
            } else if (const auto* update = std::get_if<UpdateExpr>(&expression)) written = update->symbol;
            if (written) writes[write_count++] = {*written, ordinal, ExprId{static_cast<std::uint32_t>(node)}, activation};
          }
          end[node] = ++ordinal;
        };
        finish(at,domain);
        while(!next[at] && depth){const auto frame=stack[--depth];at=frame.node;finish(at,frame.domain);}
        if(!next[at])break;at=*next[at];
      }
    }
    RequireTree(ordinal==2*count,TreeStructureError::kOwnership);
    writes.resize(write_count);
    std::sort(writes.begin(),writes.end(),[&](const Write& a,const Write& b){return
        a.symbol.value<b.symbol.value || (a.symbol==b.symbol && a.completion<b.completion);});
    for(const auto symbol:tree.closure_captures){reads[symbol.value].captured=true;}
    const auto scratch=(first.capacity()+last.capacity()+next.capacity())*sizeof(first[0])+
        stack.capacity()*sizeof(stack[0]);
    decltype(first){}.swap(first);decltype(last){}.swap(last);decltype(next){}.swap(next);decltype(stack){}.swap(stack);
  }
  std::size_t Slot(NullishRoot root) const {
    return std::visit([&](auto id)->std::size_t {
      if constexpr(std::is_same_v<decltype(id),ExprId>)return id.value;
      else return expression_count+id.value;
    },root);
  }
  bool Contains(NullishRoot root,ExprId child) const {
    const auto slot=Slot(root);return begin[child.value]>=begin[slot] && end[child.value]<=end[slot];
  }
  bool Encloses(StmtId root, StmtId child) const {
    const auto outer = Slot(root), inner = Slot(child);
    return begin[outer] <= begin[inner] && end[inner] <= end[outer];
  }
  bool Private(const FunctionTree& tree,SymbolId symbol) const {
    return tree.symbols[symbol.value].kind==BindingKind::kCompilerTemporary && !reads[symbol.value].captured;
  }
  bool Within(const FunctionTree& tree,SymbolId symbol,NullishRoot root) const {
    const auto& r=reads[symbol.value];const auto slot=Slot(root);
    return Private(tree,symbol) && r.first && *r.first>=begin[slot] && *r.last<end[slot];
  }
  auto FirstWrite(SymbolId symbol,std::size_t ordinal) const {
    return std::lower_bound(writes.begin(),writes.end(),std::pair{symbol,ordinal},[&](const Write& write,const auto& point){
      return std::pair{write.symbol,write.completion}<point;
    });
  }
  std::size_t WritesWithin(SymbolId symbol,NullishRoot root) const {
    const auto slot=Slot(root);
    return FirstWrite(symbol,end[slot])-FirstWrite(symbol,begin[slot]);
  }
  // A private copy may reach a join through distinct stores on every arm.
  // Cache coverage per destination. Each successful if join consumes two
  // proofs, and transparent block chains are compressed once per tree.
  struct Copies {
    std::optional<SymbolId> source;
    std::map<std::size_t, std::size_t> intervals;
  };
  std::map<SymbolId, Copies> copies;
  std::vector<std::optional<std::size_t>> enclosing;
  std::vector<std::size_t> declared;
  void IndexCopies(const FunctionTree& tree, SymbolId target, Copies& result) {
    if (enclosing.empty()) {
      enclosing.resize(tree.statements.size());
      declared.resize(tree.symbols.size());
      for (std::size_t i = 0; i < tree.statements.size(); ++i) {
        const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[i].statement);
        if (declaration && declaration->symbol.value < declared.size() &&
            parents[expression_count + i] == Slot(tree.body))
          declared[declaration->symbol.value] = end[expression_count + i];
      }
    }
    if (!declared[target.value]) return;
    auto it = FirstWrite(target, 0);
    if (it == writes.end() || it->symbol != target) return;
    const auto first_copy = it->completion;
    std::optional<SymbolId> source;
    std::map<std::size_t, std::size_t> arms;
    std::vector<std::size_t> path;
    for (; it != writes.end() && it->symbol == target; ++it) {
      const auto* store = std::get_if<AssignmentExpr>(&tree.expressions[it->expression.value].expression);
      const auto* read = store ? std::get_if<SymbolExpr>(&tree.expressions[store->value.value].expression) : nullptr;
      if (!read || (source && *source != read->symbol)) return;
      source = read->symbol;
      const auto owner = parents[it->expression.value];
      if (!owner || *owner < expression_count ||
          !std::holds_alternative<ExpressionStmt>(tree.statements[*owner-expression_count].statement)) continue;
      auto node = *owner;
      while (parents[node]) {
        auto arm = node;
        path.clear();
        while (parents[arm]) {
          const auto parent = *parents[arm];
          const auto* block = std::get_if<BlockStmt>(&tree.statements[parent-expression_count].statement);
          if (!block || block->label) break;
          if (const auto cached = enclosing[arm-expression_count]) { arm = *cached; break; }
          path.push_back(arm);
          arm = parent;
        }
        for (auto child : path) enclosing[child-expression_count] = arm;
        if (arm != node) result.intervals.emplace(end[node], end[arm]);
        if (!parents[arm]) break;
        const auto parent = *parents[arm];
        const auto* branch = std::get_if<IfStmt>(&tree.statements[parent-expression_count].statement);
        if (!branch || !branch->alternate) break;
        const auto [prior, inserted] = arms.emplace(parent, arm);
        if (inserted || prior->second == arm || prior->second == parent) break;
        prior->second = parent;
        node = parent;
      }
    }
    // A later write could reach a read on the next iteration. Restrict
    // this proof to body locals initialized before the first copy and a
    // source that stays stable thereafter, including on exceptional exits.
    if (!source || !declared[source->value] || declared[target.value] >= first_copy ||
        declared[source->value] >= first_copy) return;
    const auto change = FirstWrite(*source, first_copy);
    if (change != writes.end() && change->symbol == *source) return;
    std::size_t furthest = 0;
    for (auto& interval : result.intervals) interval.second = furthest = std::max(furthest, interval.second);
    result.source = source;
  }
  bool SameCopyValue(const FunctionTree& tree, ExprId left, ExprId right, std::size_t start, std::size_t limit) {
    const auto* a = std::get_if<SymbolExpr>(&tree.expressions[left.value].expression);
    const auto* b = std::get_if<SymbolExpr>(&tree.expressions[right.value].expression);
    if (!a || !b || !Private(tree, a->symbol) || !Private(tree, b->symbol)) return false;
    const auto stable = [&](SymbolId target, SymbolId source) {
      const auto [found, fresh] = copies.try_emplace(target);
      if (fresh) IndexCopies(tree, target, found->second);
      const auto& proof = found->second;
      if (proof.source != source) return false;
      const auto after = proof.intervals.upper_bound(start);
      return after != proof.intervals.begin() && std::prev(after)->second >= limit;
    };
    return stable(a->symbol, b->symbol) || stable(b->symbol, a->symbol);
  }
  const Write* PriorCopy(const FunctionTree& tree, ExprId id) {
    const auto* copy=std::get_if<AssignmentExpr>(&tree.expressions[id.value].expression);
    const auto* target=copy?std::get_if<SymbolTarget>(&copy->target):nullptr;
    const auto* source=copy?std::get_if<SymbolExpr>(&tree.expressions[copy->value.value].expression):nullptr;
    if(!target || !source || !Private(tree,target->symbol) || !Private(tree,source->symbol))return nullptr;
    const auto next=FirstWrite(target->symbol,begin[id.value]);
    if(next==writes.begin())return nullptr;
    const auto& prior=*std::prev(next);
    if(prior.symbol!=target->symbol)return nullptr;
    const auto* saved=std::get_if<AssignmentExpr>(&tree.expressions[prior.expression.value].expression);
    if(!saved)return nullptr;
    const auto* value=std::get_if<SymbolExpr>(&tree.expressions[saved->value.value].expression);
    if (value && value->symbol != source->symbol)
      return SameCopyValue(tree, saved->value, copy->value, begin[prior.expression.value], end[id.value]) ? &prior : nullptr;
    if(!value || FirstWrite(source->symbol,end[prior.expression.value])!=
        FirstWrite(source->symbol,begin[id.value]))return nullptr;
    return &prior;
  }
  bool RedundantCopy(const FunctionTree& tree,ExprId id,StmtId statement) {
    if(parents[id.value]!=Slot(statement))return false;
    const auto* prior=PriorCopy(tree,id);
    if(!prior)return false;
    const auto owner=parents[prior->expression.value];
    if(!owner || *owner<expression_count)return false;
    const StmtId store{static_cast<std::uint32_t>(*owner-expression_count)};
    if(!std::holds_alternative<ExpressionStmt>(tree.statements[store.value].statement) ||
        activations[store.value]!=activations[statement.value])return false;
    const auto parent=parents[*owner];
    // A completed store that is a direct child of this enclosing sequence
    // executes before the later subtree. Its RHS is inert and neither binding
    // may be overwritten in between, including inside intervening decisions.
    return parent && *parent>=expression_count && begin[*parent]<=begin[id.value] &&
        end[id.value]<=end[*parent] &&
        std::holds_alternative<BlockStmt>(tree.statements[*parent-expression_count].statement);
  }
  bool RedundantCopy(const FunctionTree& tree, ExprId id, ExprId formation,
                     ExprId prefix) {
    const auto* prior = PriorCopy(tree, id);
    if (!prior) return false;
    const auto occurs = [&](ExprId root) {
      return Contains(root, prior->expression) && begin[prior->domain] <= begin[root.value] &&
          end[root.value] <= end[prior->domain];
    };
    // Formation completes before this arm runs. An earlier eager save in
    // the arm can also supply the same value, even if it is itself redundant.
    return occurs(formation) || occurs(prefix);
  }
};
enum class StatementObservation : std::uint8_t { kDiscarded, kAssigned };
struct ProjectedStatement {StmtId statement;bool operator==(const ProjectedStatement&)const=default;};
struct StatementProgramValue {StmtId statement;bool operator==(const StatementProgramValue&)const=default;};
using StatementValue=std::variant<ExprId,ProjectedStatement,StatementProgramValue>;
struct StatementResult {
  std::optional<StatementValue> expression;
  Formation formation;
  bool valid = false;
  std::optional<SymbolId> destination;
  std::optional<ExprId> assignment;
  // Break/continue name their target. A return/throw is represented by an
  // original statement, and the shared projection emits that occurrence.
  std::optional<StatementTransfer> completion;
  std::optional<StmtId> transfer_statement;
  std::optional<NullishEffectId> effects;
  // Persistent program decomposition: appending/concatenating summaries keeps
  // the final occurrence and its prefix in constant time, without rescanning
  // a growing effect tree for each enclosing selection.
  std::optional<NullishEffect> last_effect;
  std::optional<NullishEffectId> earlier_effects;
  // Original completed store supplying the projected value's base. Its
  // removal is provisional until the final surviving-read census succeeds.
  std::optional<ExprId> transported_assignment;
  std::optional<StmtId> owning_statement;
  bool Abrupt() const { return completion || transfer_statement; }
};
struct StatementMeaning {
  std::optional<Reference> reference;
  std::array<StatementResult, kDomains> results;
  // A foreign domain consumes this proved projection as one opaque value.
  // Same-domain parents retain the original partition to merge guard chains.
  std::optional<StatementResult> opaque;
  // Independent normal-completion evaluation retains the full original
  // decisions. It may precede a later call without selecting their domain.
  std::optional<StatementResult> evaluation;
};
bool DependsOnDomain(const StatementMeaning& meaning) {
  const auto& first=meaning.results[0];
  return std::any_of(meaning.results.begin()+1,meaning.results.end(),[&](const auto& result) {
    return result.expression!=first.expression || result.formation.expression!=first.formation.expression ||
      result.valid!=first.valid || result.formation.valid!=first.formation.valid ||
      result.transported_assignment!=first.transported_assignment || result.destination!=first.destination || result.completion!=first.completion || result.effects!=first.effects;
  });
}
// Dependency arity is the three fields of ConditionalExpr, not a corpus limit.
constexpr std::size_t kConditionalArity = 3;
struct Inputs { std::array<ExprId, kConditionalArity> ids; std::uint8_t count = 0; };
Inputs Children(const TreeExpression& expression) {
  return std::visit([](const auto& node) -> Inputs {
    using T = std::decay_t<decltype(node)>;
    if constexpr (std::is_same_v<T, ConditionalExpr>) return {{{node.condition, node.consequent, node.alternate}}, 3};
    else if constexpr (std::is_same_v<T, BinaryExpr> || std::is_same_v<T, LogicalExpr> ||
        std::is_same_v<T, SequenceExpr>) return {{{node.left, node.right}}, 2};
    else if constexpr (std::is_same_v<T, UnaryExpr>) return {{{node.operand}}, 1};
    else if constexpr (std::is_same_v<T, MemberExpr>) return {{{node.base}}, 1};
    else if constexpr (std::is_same_v<T, CallExpr>) return {{{node.callee}}, 1};
    else return {};
  }, expression);
}
std::optional<Reference> StableReference(const FunctionTree& tree, ExprId id) {
  if (id.value >= tree.expressions.size()) return {};
  const auto& expression = tree.expressions[id.value].expression;
  if (const auto* symbol = std::get_if<SymbolExpr>(&expression)) return Reference{symbol->symbol};
  if (const auto* receiver = std::get_if<ThisExpr>(&expression)) return Reference{receiver->owner};
  return {};
}
std::optional<Reference> FormedReference(const FunctionTree& tree, ExprId id) {
  if (const auto stable = StableReference(tree, id)) return stable;
  if (const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[id.value].expression))
    if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) return Reference{target->symbol};
  return {};
}
bool MergeReference(Meaning& result, const Meaning& input) {
  if (!input.reference) return true;
  if (result.reference && result.reference != input.reference) return false;
  result.reference = input.reference; return true;
}
Truth Invert(Truth truth) {
  if (truth == Truth::kTrue) return Truth::kFalse;
  if (truth == Truth::kFalse) return Truth::kTrue;
  return Truth::kUnknown;
}
bool SameResult(const FunctionTree& tree, std::span<const TextId> texts, Result left, Result right) {
  if (left == right) return true;
  const auto a = StableReference(tree, left), b = StableReference(tree, right);
  if (a && b && a == b) return true;
  const auto* x = std::get_if<TreeLiteral>(&tree.expressions[left.value].expression);
  const auto* y = std::get_if<TreeLiteral>(&tree.expressions[right.value].expression);
  if (!x || !y || x->index() != y->index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    const auto& other = std::get<T>(*y);
    if constexpr (std::is_same_v<T, UndefinedLiteral> || std::is_same_v<T, NullLiteral>) return true;
    else if constexpr (std::is_same_v<T, BooleanLiteral> || std::is_same_v<T, IntegerLiteral>) return value.value == other.value;
    else if constexpr (std::is_same_v<T, NumberLiteral>) return value.bits == other.bits;
    else { static_assert(std::is_same_v<T, TextId>); return texts[value.value] == texts[other.value]; }
  }, *x);
}
bool SameCompletion(const FunctionTree& tree, std::span<const TextId> texts,
    const StatementResult& left, const StatementResult& right) {
  if (left.completion != right.completion) return false;
  if (left.completion || left.transfer_statement == right.transfer_statement) return true;
  if (!left.transfer_statement || !right.transfer_statement) return false;
  const auto& a = tree.statements[left.transfer_statement->value].statement;
  const auto& b = tree.statements[right.transfer_statement->value].statement;
  if (const auto* x = std::get_if<ReturnStmt>(&a)) {
    const auto* y = std::get_if<ReturnStmt>(&b);
    return y && x->implicit_receiver == y->implicit_receiver &&
        (x->value == y->value || (x->value && y->value && SameResult(tree, texts, *x->value, *y->value)));
  }
  const auto* x = std::get_if<ThrowStmt>(&a);
  const auto* y = std::get_if<ThrowStmt>(&b);
  // A shared statement keeps its operand verbatim. Duplicated completions
  // can share a read of the same binding or an equal literal at that point.
  return x && y && SameResult(tree, texts, x->value, y->value);
}
Meaning Interpret(const FunctionTree& tree, ExprId id, std::span<const Meaning> meanings,
    std::span<const TextId> texts, const Meaning* condition_override = nullptr) {
  const auto& expression = tree.expressions[id.value].expression;
  Meaning result; result.results.fill(id);
  if (const auto* literal = std::get_if<TreeLiteral>(&expression)) {
    if (std::holds_alternative<UndefinedLiteral>(*literal)) {
      result.predicate = true;
      result.truths.fill(Truth::kFalse);
    } else if (std::holds_alternative<NullLiteral>(*literal)) {
      result.predicate = true; result.truths.fill(Truth::kFalse);
    } else if (const auto* boolean = std::get_if<BooleanLiteral>(literal)) {
      result.predicate = true; result.truths.fill(boolean->value ? Truth::kTrue : Truth::kFalse);
    }
    return result;
  }
  if (const auto reference = StableReference(tree, id)) {
    result.reference = reference; result.predicate = true;
    for (auto& formation : result.formations) formation.preceding_read = true;
    result.truths = {Truth::kFalse, Truth::kFalse, Truth::kUnknown}; return result;
  }
  if (const auto reference = FormedReference(tree, id)) {
    // Assignment returns its RHS and stores that same value. Keep this actual
    // occurrence, including arbitrary RHS effects and the target's scope check;
    // subsequent pure reads observe its saved value. No producer whitelist.
    result.reference = reference; result.predicate = true;
    for (auto& formation : result.formations) formation.expression = id;
    result.truths = {Truth::kFalse, Truth::kFalse, Truth::kUnknown}; return result;
  }
  if (std::holds_alternative<MemberExpr>(expression)) {
    // A member is an opaque value/effect leaf. Its base identity is checked
    // only when classifying optional access, never as the fallback's domain.
    return result;
  }
  if (const auto* binary = std::get_if<BinaryExpr>(&expression)) {
    const auto polarity = TruthOnEquality(binary->operation);
    if (!polarity) return result;
    auto input = binary->left;
    auto reference = FormedReference(tree, input);
    auto constant = binary->right;
    if (!reference) { input = binary->right; reference = FormedReference(tree, input); constant = binary->left; }
    if (!reference) return result;
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[constant.value].expression);
    if (!literal) return result;
    std::optional<NullishDomain> equal;
    if (std::holds_alternative<NullLiteral>(*literal)) equal = NullishDomain::kNull;
    if (std::holds_alternative<UndefinedLiteral>(*literal)) equal = NullishDomain::kUndefined;
    if (!equal) return result;
    result.reference = reference; result.predicate = true;
    result.formations = meanings[input.value].formations;
    for (std::size_t domain = 0; domain < kDomains; ++domain) {
      const bool matches = domain == static_cast<std::size_t>(*equal);
      result.truths[domain] = matches == *polarity ? Truth::kTrue : Truth::kFalse;
    }
    return result;
  }
  if (const auto* unary = std::get_if<UnaryExpr>(&expression)) {
    const auto& operand = meanings[unary->operand.value];
    if (unary->operation != TreeUnary::kNot || !operand.predicate) return result;
    result = operand; result.results.fill(id);
    for (auto& truth : result.truths) truth = Invert(truth);
    return result;
  }
  if (const auto* logical = std::get_if<LogicalExpr>(&expression)) {
    const auto& left = meanings[logical->left.value]; const auto& right = meanings[logical->right.value];
    if (logical->operation == TreeLogical::kNullish || !left.predicate || !right.predicate ||
        !MergeReference(result, left) || !MergeReference(result, right)) return result;
    result.predicate = true;
    for (std::size_t domain = 0; domain < kDomains; ++domain) {
      const auto a = left.truths[domain], b = right.truths[domain];
      if (logical->operation == TreeLogical::kAnd)
        result.truths[domain] = a == Truth::kFalse || b == Truth::kFalse ? Truth::kFalse :
            a == Truth::kTrue && b == Truth::kTrue ? Truth::kTrue : Truth::kUnknown;
      else result.truths[domain] = a == Truth::kTrue || b == Truth::kTrue ? Truth::kTrue :
            a == Truth::kFalse && b == Truth::kFalse ? Truth::kFalse : Truth::kUnknown;
      const auto stop = logical->operation == TreeLogical::kAnd ? Truth::kFalse : Truth::kTrue;
      result.formations[domain] = a == stop ? left.formations[domain] : a == Truth::kUnknown ?
          Join(left.formations[domain], Follow(left.formations[domain], right.formations[domain])) :
          Follow(left.formations[domain], right.formations[domain]);
    }
    return result;
  }
  if (const auto* sequence = std::get_if<SequenceExpr>(&expression)) {
    const auto& left = meanings[sequence->left.value]; const auto& right = meanings[sequence->right.value];
    if (!left.predicate || !right.predicate || !MergeReference(result, left) || !MergeReference(result, right)) return result;
    result.predicate = true; result.results = right.results; result.truths = right.truths;
    for (std::size_t domain = 0; domain < kDomains; ++domain)
      result.formations[domain] = Follow(left.formations[domain], right.formations[domain]);
    return result;
  }
  if (const auto* selection = std::get_if<ConditionalExpr>(&expression)) {
    const auto& condition = condition_override ? *condition_override : meanings[selection->condition.value];
    const auto& yes = meanings[selection->consequent.value]; const auto& no = meanings[selection->alternate.value];
    if (!condition.predicate) return result;
    result.reference = condition.reference;
    if (!result.reference) {
      if (condition.truths[0] == Truth::kTrue) result.reference = yes.reference;
      if (condition.truths[0] == Truth::kFalse) result.reference = no.reference;
    }
    const auto compatible = [&](const Meaning& branch) {
      return !branch.reference || branch.reference == result.reference;
    };
    const auto outcome = [&](const Meaning& branch, ExprId original, std::size_t domain) -> std::optional<Result> {
      // A different binding can still throw on its read (TDZ). Even equal
      // branch results do not authorize erasing that independent predicate.
      return compatible(branch) ? branch.results[domain] : std::optional<Result>{original};
    };
    const auto truth = [&](const Meaning& branch, std::size_t domain) {
      return compatible(branch) ? branch.truths[domain] : Truth::kUnknown;
    };
    result.predicate = true;
    for (std::size_t domain = 0; domain < kDomains; ++domain) {
      const auto choose = condition.truths[domain];
      // Known final truth is insufficient: guards must belong to this same
      // reference domain. Ordered formation separately retains their effects;
      // foreign reads cannot lose a TDZ/receiver exception through OR/AND.
      const bool pure_yes = yes.predicate && compatible(yes), pure_no = no.predicate && compatible(no);
      result.predicate &= choose == Truth::kTrue ? pure_yes : choose == Truth::kFalse ? pure_no : pure_yes && pure_no;
      const auto a = outcome(yes, selection->consequent, domain), b = outcome(no, selection->alternate, domain);
      // An independent binding's branch remains an opaque result occurrence.
      // Its formation is inside that retained occurrence, not a second store
      // forming this predicate's binding (and never an erased side effect).
      const auto yes_formation=compatible(yes)?yes.formations[domain]:Formation{};
      const auto no_formation=compatible(no)?no.formations[domain]:Formation{};
      result.formations[domain] = Follow(condition.formations[domain], choose == Truth::kTrue ? yes_formation :
          choose == Truth::kFalse ? no_formation : Join(yes_formation, no_formation));
      if (choose == Truth::kTrue) {
        result.results[domain] = a; result.truths[domain] = truth(yes, domain);
      } else if (choose == Truth::kFalse) {
        result.results[domain] = b; result.truths[domain] = truth(no, domain);
      } else {
        // Unknown truth preserves a result only when both alternatives agree.
        // Pure predicate joins compose independently of selection depth/layout.
        result.results[domain] = a && b && SameResult(tree, texts, *a, *b) ? a : std::nullopt;
        result.truths[domain] = truth(yes, domain) == truth(no, domain) ? truth(yes, domain) : Truth::kUnknown;
      }
    }
  }
  return result;
}
struct EffectOccurrenceLess {
  bool operator()(const NullishEffect& left, const NullishEffect& right) const {
    if (left.index() != right.index()) return left.index() < right.index();
    return std::visit([&](const auto& value) {
      using T = std::decay_t<decltype(value)>;
      const auto& other = std::get<T>(right);
      if constexpr (std::is_same_v<T, NullishEffectSequence>)
        return std::pair{value.first.value, value.second.value} < std::pair{other.first.value, other.second.value};
      else if constexpr (std::is_same_v<T, NullishExpressionEffect>)
        return std::pair{value.statement, value.expression} < std::pair{other.statement, other.expression};
      else return value < other;
    }, left);
  }
};
struct NullishPlanning : NullishSyntax {
  explicit NullishPlanning(PhaseArena& memory) : effect_ids(&memory) {}
  std::pmr::map<NullishEffect, NullishEffectId, EffectOccurrenceLess> effect_ids;
};
NullishEffectId AppendEffect(NullishPlanning& plan,NullishEffect effect) {
  // An original occurrence can enter multiple nullish domains. Share its
  // effect identity for the same ordered composition. Distinct syntax sites
  // are never equated by the text or value they happen to produce.
  const auto at = plan.effect_ids.lower_bound(effect);
  if (at != plan.effect_ids.end() && !EffectOccurrenceLess{}(effect, at->first)) return at->second;
  RequireTree(plan.effects.size()<std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
  if(plan.effects.size()==plan.effects.capacity()) {
    // Geometric arena growth charges coexistence of old/new buffers, then
    // releases only destroyed storage. Every immutable node precedes its use.
    const auto old=plan.effects.capacity();
    constexpr std::size_t kGrowth=2;
    const auto capacity=old ? old*kGrowth : 1;
    std::vector<NullishEffect> grown;grown.reserve(capacity);
    grown.insert(grown.end(),plan.effects.begin(),plan.effects.end());plan.effects.swap(grown);
    decltype(grown){}.swap(grown);
  }
  const NullishEffectId id{static_cast<std::uint32_t>(plan.effects.size())};
  plan.effects.push_back(effect);
  plan.effect_ids.emplace_hint(at, effect, id);
  return id;
}
std::optional<NullishEffectId> FollowEffects(NullishPlanning& plan,std::optional<NullishEffectId> first,
    std::optional<NullishEffectId> second) {
  if(!first)return second;if(!second)return first;
  return AppendEffect(plan,NullishEffectSequence{*first,*second});
}
NullishEffect ResultEffect(const StatementResult& value) {
  if(const auto* statement=std::get_if<ProjectedStatement>(&*value.expression))return statement->statement;
  if (const auto* expression = std::get_if<ExprId>(&*value.expression)) {
    const auto effect = value.assignment.value_or(*expression);
    if (value.owning_statement) return NullishExpressionEffect{effect, *value.owning_statement};
    return effect;
  }
  return std::get<StatementProgramValue>(*value.expression).statement;
}
void AppendResultEffect(StatementResult& result,NullishEffect effect,
    NullishPlanning& plan) {
  result.earlier_effects=result.effects;result.last_effect=effect;
  result.effects=FollowEffects(plan,result.effects,AppendEffect(plan,effect));
}
void FollowResultEffects(StatementResult& result,const StatementResult& next,
    NullishPlanning& plan) {
  if(!next.effects)return;
  result.earlier_effects=FollowEffects(plan,result.effects,next.earlier_effects);
  result.last_effect=next.last_effect;
  result.effects=FollowEffects(plan,result.effects,next.effects);
}
std::optional<StatementResult> FollowEvaluation(std::optional<StatementResult> first,
    const std::optional<StatementResult>& second,NullishPlanning& plan) {
  if(!first || !second)return {};
  if(first->expression && second->expression) {
    if(first->transported_assignment)AppendResultEffect(*first,*first->transported_assignment,plan);
    AppendResultEffect(*first,ResultEffect(*first),plan);
  }
  FollowResultEffects(*first,*second,plan);
  if(second->expression){first->expression=second->expression;first->destination=second->destination;first->assignment=second->assignment;first->transported_assignment=second->transported_assignment;
    first->owning_statement=second->owning_statement;}
  return first;
}
StatementMeaning FollowStatements(StatementMeaning result,const StatementMeaning& next,
    NullishPlanning& plan,const FunctionTree& tree,
    std::optional<PrivateReads>& reads) {
  // A completed private store can supply the base of an independently proved
  // projection. All reads belong to that continuation and it never rewrites
  // the cell; moving the RHS into its base retains execution and throw order.
  const auto& completed=result.results[0];
  if(!result.reference && completed.valid && completed.assignment && completed.destination &&
      !completed.Abrupt() && !completed.formation.expression &&
      !completed.formation.preceding_read && next.opaque && next.opaque->expression &&
      !next.opaque->transported_assignment) {
    const auto* tail=std::get_if<ProjectedStatement>(&*next.opaque->expression);
    bool common=tail && next.reference==Reference{*completed.destination};
    for(const auto& part:result.results) {
      common &= part.valid && part.expression==completed.expression &&
        part.assignment==completed.assignment && part.destination==completed.destination &&
        part.effects==completed.effects && !part.Abrupt() &&
        part.formation.valid && !part.formation.expression && !part.formation.preceding_read;
    }
    if(common) {
      if(!reads)reads.emplace(tree);
      if(reads->Within(tree,*completed.destination,tail->statement) &&
          !reads->WritesWithin(*completed.destination,tail->statement)) {
        auto value=*next.opaque;
        auto prefix=completed;
        FollowResultEffects(prefix,value,plan);
        value.effects=prefix.effects;
        value.earlier_effects=prefix.earlier_effects;
        value.last_effect=prefix.last_effect;
        value.transported_assignment=completed.assignment;
        StatementMeaning composed;composed.results.fill(value);composed.opaque=value;
        return composed;
      }
    }
  }
  result.evaluation=FollowEvaluation(result.evaluation,next.evaluation,plan);
  const auto transparent=[](const StatementMeaning& meaning) {
    return !meaning.reference && std::all_of(meaning.results.begin(),meaning.results.end(),[](const auto& value){
      return value.valid && value.formation.valid && !value.expression && !value.effects && !value.Abrupt() &&
          !value.formation.expression && !value.formation.preceding_read;
    });
  };
  if(transparent(result))result.opaque=next.opaque;
  else if(!transparent(next))result.opaque.reset();
  const bool follows=std::any_of(result.results.begin(),result.results.end(),[](const auto& value){return !value.Abrupt();});
  const bool compatible=!result.reference || !next.reference || result.reference==next.reference;
  if(follows && !result.reference)result.reference=next.reference;
  for(std::size_t domain=0;domain<kDomains;++domain) {
    auto& current=result.results[domain];const auto& value=next.results[domain];
    if(current.Abrupt())continue;
    // Effects may compose only after the same guard's formation. Preserve
    // their original occurrences/order inside its nonnull activation; never
    // move a write/call before a later predicate or reference-forming event.
    current.valid &= compatible && value.valid && !(current.expression &&
      (value.formation.expression || value.formation.preceding_read ||
       (next.reference && DependsOnDomain(next))));
    current.formation=Follow(current.formation,value.formation);
    if(current.expression && value.expression) {
      if(current.valid) {
        // Once a later value supersedes this result, retain its original store
        // as an effect. The base-substitution proof applies only to a consumed
        // result, never to a detached effect with a forgotten RHS occurrence.
        if(current.transported_assignment)AppendResultEffect(current,*current.transported_assignment,plan);
        AppendResultEffect(current,ResultEffect(current),plan);
      }
    }
    if(current.valid)FollowResultEffects(current,value,plan);
    if(value.expression) {
      current.expression=value.expression;current.destination=value.destination;current.assignment=value.assignment;
      current.transported_assignment=value.transported_assignment;
      current.owning_statement=value.owning_statement;
    }
    current.completion=value.completion;current.transfer_statement=value.transfer_statement;
  }
  return result;
}
StatementMeaning DecideStatements(const FunctionTree& tree, std::span<const TextId> texts,
    const Meaning& condition,const StatementMeaning& yes,const StatementMeaning& no) {
  StatementMeaning result;
  if(!condition.predicate)return result;
  result.reference=condition.reference;
  if(!result.reference)result.reference=condition.truths[0]==Truth::kTrue ? yes.reference :
    condition.truths[0]==Truth::kFalse ? no.reference : yes.reference==no.reference ? yes.reference : std::nullopt;
  const auto compatible=[&](const StatementMeaning& value){return !value.reference || value.reference==result.reference;};
  for(std::size_t domain=0;domain<kDomains;++domain) {
    const auto truth=condition.truths[domain];
    const auto outcome=[&](const StatementMeaning& meaning) {
      if(compatible(meaning) && meaning.results[domain].valid)return meaning.results[domain];
      return meaning.opaque.value_or(meaning.evaluation.value_or(StatementResult{}));
    };
    const auto a=outcome(yes),b=outcome(no);
    auto& value=result.results[domain];
    if(truth==Truth::kTrue)value=a;
    else if(truth==Truth::kFalse)value=b;
    else {
      value=a;value.formation=Join(a.formation,b.formation);
      value.valid &= b.valid && a.expression==b.expression &&
        a.destination==b.destination && SameCompletion(tree,texts,a,b) && a.effects==b.effects &&
        a.transported_assignment==b.transported_assignment;
      if(!value.transfer_statement)value.transfer_statement=b.transfer_statement;
    }
    value.formation=Follow(condition.formations[domain],value.formation);
    value.valid &= a.valid && b.valid;
  }
  return result;
}
StatementMeaning InterpretStatement(const FunctionTree& tree, StmtId id,
    std::span<const Meaning> expressions, std::span<const TextId> texts,
    std::span<const StatementMeaning> statements,
    StatementObservation observation,NullishPlanning& plan,std::optional<PrivateReads>& reads, const StatementMeaning* following = nullptr) {
  StatementMeaning result;
  const auto& node = tree.statements[id.value].statement;
  if (const auto* expression = std::get_if<ExpressionStmt>(&node)) {
    const auto retained = expression->expression;
    if (StatementGrammarCategory(tree, retained) != ExpressionGrammarCategory::kExpression) return result;
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[retained.value].expression);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    if (observation == StatementObservation::kAssigned) {
      if (target) {
        // Preserve the original declarative binding and one final store on
        // every domain. Property targets have observable reference evaluation
        // and cannot be moved across the guards by this proof.
        for (auto& value : result.results) {
          value = {assignment->value, {}, true, target->symbol, expression->expression};
          value.owning_statement = id;
        }
        result.evaluation=result.results[0];return result;
      }
    }
    result.evaluation=StatementResult{retained,{},true};
    result.evaluation->owning_statement=id;
    const auto& meaning = expressions[retained.value];
    // A discarded expression in a continuation can form a pending predicate
    // only when that continuation actually interprets the same reference.
    // Ordinary branch copies remain in the effect sequence.
    const bool formation = meaning.predicate &&
        (!following || (meaning.reference && meaning.reference == following->reference));
    if (formation) result.reference = meaning.reference;
    for (std::size_t domain = 0; domain < kDomains; ++domain) {
      auto& value = result.results[domain];
      value = {formation ? std::nullopt : std::optional{retained},
          formation ? meaning.formations[domain] : Formation{}, true};
      if (!formation) value.owning_statement = id;
    }
  } else if (const auto* block = std::get_if<BlockStmt>(&node)) {
    for(auto& value:result.results)value.valid=true;
    result.evaluation=StatementResult{{},{},true};
    for(std::uint32_t i=0;i<block->child_count;++i)
      result=FollowStatements(std::move(result),statements[tree.children[block->first_child+i].value],plan,tree,reads);
  } else if (const auto* branch = std::get_if<IfStmt>(&node)) {
    StatementMeaning empty;for(auto& value:empty.results)value.valid=true;
    result=DecideStatements(tree,texts,expressions[branch->condition.value],statements[branch->consequent.value],
      branch->alternate ? statements[branch->alternate->value] : empty);
    if(statements[branch->consequent.value].evaluation &&
        (!branch->alternate || statements[branch->alternate->value].evaluation))
      result.evaluation=StatementResult{StatementProgramValue{id},{},true};
  }
  // Declarations, abrupt completions, loops, handlers, debugger and gaps have
  // no discarded-expression summary; their verified original syntax remains.
  return result;
}
// A conditional default is a write on two domains only. It must not
// participate in optional-value transport, which assumes a total store.
// Resolve it at activation, after all enclosing projections had first choice.
void SelectConditionalStore(const FunctionTree& tree, StmtId id, const IfStmt& branch,
                            const StatementMeaning& meaning, std::span<const TextId> texts,
                            NullishSyntax& plan, bool loop_program) {
  const auto* symbol = meaning.reference ? std::get_if<SymbolId>(&*meaning.reference) : nullptr;
  if (!symbol || symbol->value >= tree.symbols.size()) return;
  const auto& other = meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
  // A join can also write a separate result on every path. Preserve
  // that write even if binding allocation later coalesces both cells.
  const bool total = other.destination.has_value();
  if (total) {
    // Sealing a three-way join hides the original expression program
    // from the loop planner, which can otherwise own it as a unit.
    if (loop_program) return;
    const auto* value = other.expression ? std::get_if<ExprId>(&*other.expression) : nullptr;
    if (!other.assignment || !value || StableReference(tree,*value) != meaning.reference ||
        other.destination->value >= tree.symbols.size()) return;
  } else if (other.expression || other.assignment) return;
  const auto destination = other.destination.value_or(*symbol);
  const auto& nil = meaning.results[static_cast<std::size_t>(NullishDomain::kNull)];
  const auto& absent = meaning.results[static_cast<std::size_t>(NullishDomain::kUndefined)];
  if (nil.destination != destination || absent.destination != destination ||
      !nil.assignment || !absent.assignment || !nil.expression || !absent.expression) return;
  for (const auto& part : meaning.results) {
    if (!part.valid || !part.formation.valid || part.formation.expression ||
        !part.formation.preceding_read || part.effects || part.transported_assignment ||
        part.Abrupt()) return;
  }
  const auto local = [&](SymbolId id) {
    const auto kind = tree.symbols[id.value].kind;
    return kind == BindingKind::kCompilerTemporary || kind == BindingKind::kLocal ||
        kind == BindingKind::kParameter;
  };
  if (!local(*symbol) || !local(destination)) return;
  const auto* lhs = std::get_if<ExprId>(&*nil.expression);
  const auto* rhs = std::get_if<ExprId>(&*absent.expression);
  if (!lhs || !rhs || !SameResult(tree, texts, *lhs, *rhs)) return;
  const auto& fallback = tree.expressions[lhs->value].expression;
  if (!std::holds_alternative<TreeLiteral>(fallback)) {
    const auto* saved = std::get_if<SymbolExpr>(&fallback);
    if (!total || !saved || saved->symbol.value >= tree.symbols.size() ||
        !local(saved->symbol) || saved->symbol == *symbol || saved->symbol == destination) return;
  }

  // Retain the first physical read as the LHS, never a replayed getter
  // or a new evaluation of the expression that originally formed the cell.
  auto first = branch.condition;
  while (true) {
    const auto& expr = tree.expressions[first.value].expression;
    if (const auto* unary = std::get_if<UnaryExpr>(&expr)) first = unary->operand;
    else if (const auto* logical = std::get_if<LogicalExpr>(&expr)) first = logical->left;
    else break;
  }
  const auto* test = std::get_if<BinaryExpr>(&tree.expressions[first.value].expression);
  if (!test) return;
  const auto read = StableReference(tree, test->left) == meaning.reference ? test->left : test->right;
  if (StableReference(tree, read) != meaning.reference || plan.omitted_by[read.value]) return;
  plan.statement_projections[id.value] = NullishFallbackSyntax{read, *lhs};
  plan.statement_assignments[id.value] = nil.assignment;
  plan.statement_forms[id.value] = total ? NullishStatementForm::kDefaultStore
                                         : NullishStatementForm::kConditionalStore;
}

std::optional<NullishProjection> ProjectOptional(const FunctionTree& tree, ExprId result,
    const Reference& reference, std::optional<ExprId> formed, std::span<const PostfixPath> paths,
    std::optional<PrivateReads>& reads, std::optional<ExprId> expression_guard = {}) {
  std::optional<ExprId> guarded_prefix;
  if (!formed && std::holds_alternative<SequenceExpr>(tree.expressions[result.value].expression)) return {};
  while (const auto* sequence = std::get_if<SequenceExpr>(&tree.expressions[result.value].expression)) {
    if (!guarded_prefix) guarded_prefix = result;
    result = sequence->right;
  }
  const auto& expression=tree.expressions[result.value].expression;
  const auto& path=paths[result.value];
  if (!path.access || path.reference != std::optional{reference}) return {};
  const auto* access = std::get_if<CallExpr>(&tree.expressions[path.access->value].expression);
  const bool guarded_member = access && access->reference == CallReference::kGuardedMember;
  auto base=formed.value_or(PostfixBase(tree,*path.access));
  std::optional<ExprId> redundant_prefix;
  if (guarded_prefix && (!guarded_member || access->array_arguments || !access->arguments.count)) {
    if (!formed || !expression_guard) return {};
    if (!reads) reads.emplace(tree);
    if (!reads->Contains(*expression_guard, *formed) || !reads->Contains(*expression_guard, *guarded_prefix)) return {};
    // The prefix has no native evaluation slot. Within the same expression,
    // retire only private copies already established on all reaching paths.
    for (auto at = *guarded_prefix; at != result;) {
      const auto& sequence = std::get<SequenceExpr>(tree.expressions[at.value].expression);
      if (!reads->RedundantCopy(tree, sequence.left, *formed, *guarded_prefix)) return {};
      at = sequence.right;
    }
    redundant_prefix = guarded_prefix;
    guarded_prefix.reset();
  }
  // `o.m?.(...)`: when the optional access is a guarded member call, the
  // guarded value is exactly its callee snapshot formed by `($v = o.m)`.
  // Every native form (call, later member or call links) keeps the member
  // Reference (receiver o) as the base and never materializes $v; any other
  // read of $v refuses after planning.
  if (guarded_member) {
    if (!formed) return {};
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[formed->value].expression);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    const auto* callee = std::get_if<SymbolExpr>(&tree.expressions[access->callee.value].expression);
    if (!target || !callee || target->symbol != callee->symbol) return {};
    base = assignment->value;
    // The verified tree can stage exception state before forming the
    // Reference. Retain that entire sequence. Its prefix prints before the
    // receiver and key, even when the call itself short-circuits.
    auto member = base;
    while (const auto* sequence = std::get_if<SequenceExpr>(&tree.expressions[member.value].expression)) {
      member = sequence->right;
    }
    const auto* read = std::get_if<MemberExpr>(&tree.expressions[member.value].expression);
    if (!read || (member != base && read->lookup != analysis::PropertyLookup::kObject)) return {};
    if (guarded_prefix || member != base) {
      if (!reads) reads.emplace(tree);
      if (!reads->Private(tree, target->symbol) ||
          (guarded_prefix && reads->WritesWithin(target->symbol, *guarded_prefix)) ||
          (member != base && reads->WritesWithin(target->symbol, base))) return {};
    }
  }
  if (std::holds_alternative<MemberExpr>(expression))
    return OptionalMemberSyntax{result,base,*path.access,{},guarded_prefix,redundant_prefix};
  if (const auto* call=std::get_if<CallExpr>(&expression))
    return OptionalCallSyntax{result,base,result==*path.access ? std::nullopt : std::optional{call->callee},
      result==*path.access ? std::nullopt : path.access,{},guarded_prefix,redundant_prefix};
  return {};
}
std::optional<NullishProjection> ComposeOptional(const FunctionTree& tree,NullishRoot continuation,
    const Reference& reference,std::optional<ExprId> formed,std::span<const PostfixPath> paths,
    const NullishSyntax& plan,std::optional<PrivateReads>& reads,std::optional<ExprId> transported={}, std::optional<ExprId> expression_guard={}) {
  // A value after the optional operation has an independent execution domain.
  // Postfix chaining cannot make it conditional on an outer optional prefix.
  // Keep the enclosing statement guard until that conditional program is modeled.
  if(const auto* statement=std::get_if<StmtId>(&continuation);
      statement && (plan.statement_continuations[statement->value] ||
          (!plan.statement_tail_effects.empty() && plan.statement_tail_effects[statement->value]) ||
          (!plan.guarded_call_completions.empty() && plan.guarded_call_completions[statement->value])))return {};
  if (const auto* expression = std::get_if<ExprId>(&continuation);
      expression && !plan.expression_prefixes.empty() && plan.expression_prefixes[expression->value]) return {};
  const auto& tail=plan.Projection(continuation);
  if(std::holds_alternative<NullishFallbackSyntax>(tail))return {};
  const auto base=plan.Base(tree,continuation);
  auto input=base;std::optional<ExprId> erased;
  if(transported) {
    const auto& assignment=std::get<AssignmentExpr>(tree.expressions[transported->value].expression);
    const auto* target=std::get_if<SymbolTarget>(&assignment.target);
    if(!target || StableReference(tree,base)!=Reference{target->symbol})return {};
    input=assignment.value;erased=transported;
  }
  auto prefix=ProjectOptional(tree,input,reference,formed,paths,reads,expression_guard);
  if(!prefix) {
    const auto* assignment=std::get_if<AssignmentExpr>(&tree.expressions[base.value].expression);
    const auto* target=assignment?std::get_if<SymbolTarget>(&assignment->target):nullptr;
    if(target) {
      prefix=ProjectOptional(tree,assignment->value,reference,formed,paths,reads,expression_guard);
      if(prefix) {
        if(!reads)reads.emplace(tree);
        if(reads->Within(tree,target->symbol,continuation) && reads->Contains(continuation,base)) {
          input=assignment->value;erased=base;
        } else prefix.reset();
      }
    }
  }
  if(!prefix)return {};
  return std::visit([&](const auto& part)->std::optional<NullishProjection> {
    using T=std::decay_t<decltype(part)>;
    if constexpr(std::is_same_v<T,OptionalMemberSyntax>||std::is_same_v<T,OptionalCallSyntax>) {
      const auto result=std::visit([](const auto& p)->ExprId {
        using U=std::decay_t<decltype(p)>;
        if constexpr(std::is_same_v<U,OptionalMemberSyntax>)return p.member;
        else if constexpr(std::is_same_v<U,OptionalCallSyntax>)return p.call;
        else if constexpr(std::is_same_v<U,OptionalContinuationSyntax>)return p.result;
        else return p.value;
      },tail);
      return OptionalContinuationSyntax{result,continuation,input,part.base,erased,plan.Form(continuation),part};
    } else return {};
  },*prefix);
}
void SubstituteBase(NullishProjection& projection,ExprId input) {
  std::visit([&](auto& tail){using T=std::decay_t<decltype(tail)>;
    if constexpr(!std::is_same_v<T,NullishFallbackSyntax>)tail.base=input;
    if constexpr(std::is_same_v<T,OptionalContinuationSyntax>)
      std::visit([&](auto& prefix){prefix.base=input;},tail.prefix);
  },projection);
}
std::optional<ExprId> EffectExpression(const NullishEffect& effect) {
  if (const auto* expression = std::get_if<ExprId>(&effect)) return *expression;
  if (const auto* owned = std::get_if<NullishExpressionEffect>(&effect)) return owned->expression;
  return {};
}
struct StatementChoice {
  NullishProjection syntax;
  std::optional<ExprId> assignment;
  std::optional<StmtId> transfer;
  std::optional<ExprId> continuation;
};
bool RedundantGuardSaves(const FunctionTree& tree, const NullishSyntax& plan,
    NullishEffectId root, PrivateReads& reads) {
  PhaseArena memory;
  std::pmr::vector<NullishEffectId> pending(&memory);
  auto at=root;
  for(;;) {
    const auto& effect=plan.effects[at.value];
    if(const auto* sequence=std::get_if<NullishEffectSequence>(&effect)) {
      pending.push_back(sequence->second);
      at=sequence->first;
      continue;
    }
    const auto* copy=std::get_if<NullishExpressionEffect>(&effect);
    if(!copy || !reads.RedundantCopy(tree,copy->expression,copy->statement))return false;
    if(pending.empty())return true;
    at=pending.back();
    pending.pop_back();
  }
}
std::optional<StatementChoice> ChooseStatement(const FunctionTree& tree,const StatementMeaning& input,
    std::span<const TextId> texts,std::span<const PostfixPath> paths,const NullishSyntax* plan,
    std::optional<PrivateReads>& reads,std::optional<StmtId> effect_scope) {
  auto meaning=input;
  std::optional<ExprId> continuation,continued_assignment;
  if(!meaning.reference)return {};
  auto& common=meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
  if(common.expression && common.last_effect) {
    const auto* value=std::get_if<ExprId>(&*common.expression);
    bool shared=value!=nullptr;
    for(const auto& part:meaning.results) {
      const auto* other=part.expression ? std::get_if<ExprId>(&*part.expression) : nullptr;
      shared &= other && value && SameResult(tree,texts,*value,*other) && part.destination==common.destination;
    }
    const auto& nil=meaning.results[static_cast<std::size_t>(NullishDomain::kNull)];
    const auto& absent=meaning.results[static_cast<std::size_t>(NullishDomain::kUndefined)];
    if(shared && !nil.effects && !absent.effects) {
      // Keep the common read/store after the original guarded effects. A throw
      // from the optional operation must prevent both the read and the store.
      // SameResult proves value-reference equivalence, not an early snapshot.
      continuation=*value;continued_assignment=common.assignment;
      const auto last=*common.last_effect;
      if(const auto expression=EffectExpression(last))common.expression=*expression;
      else if(const auto* statement=std::get_if<StmtId>(&last);statement && plan && plan->statement_projections[statement->value])common.expression=ProjectedStatement{*statement};
      else return {};
      common.effects=common.earlier_effects;common.destination.reset();common.assignment.reset();
      for(const auto domain:{NullishDomain::kNull,NullishDomain::kUndefined}) {
        auto& part=meaning.results[static_cast<std::size_t>(domain)];
        part.expression.reset();part.destination.reset();part.assignment.reset();
      }
    }
  }
  const auto& nil=meaning.results[static_cast<std::size_t>(NullishDomain::kNull)];
  const auto& absent=meaning.results[static_cast<std::size_t>(NullishDomain::kUndefined)];
  const auto& other=meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
  if(!other.expression)return {};
  std::optional<StmtId> transfer;
  for(const auto& value:meaning.results) {
    if(!value.valid || !value.formation.valid || value.formation.expression!=nil.formation.expression ||
       !SameCompletion(tree,texts,value,nil))return {};
    if(!transfer)transfer=value.transfer_statement;
  }
  std::optional<ExprId> assignment;
  if(nil.expression || absent.expression) {
    if(!other.destination || !other.assignment)return {};
    for(const auto* value:{&nil,&absent}) {
      if(value->destination!=other.destination || !value->expression)return {};
      const auto* expression=std::get_if<ExprId>(&*value->expression);
      if(!expression)return {};
      const auto* literal=std::get_if<TreeLiteral>(&tree.expressions[expression->value].expression);
      if(!literal || !std::holds_alternative<UndefinedLiteral>(*literal))return {};
    }
    assignment=other.assignment;
  } else if(other.destination) {
    // A conditional store cannot become an unconditional result assignment,
    // nor disappear merely because its RHS admits optional call syntax.
    return {};
  }
  std::optional<NullishProjection> syntax;
  if(const auto* expression=std::get_if<ExprId>(&*other.expression))
    syntax=ProjectOptional(tree,*expression,*meaning.reference,nil.formation.expression,paths,reads);
  else if(const auto* statement=std::get_if<ProjectedStatement>(&*other.expression);statement && plan)
    syntax=ComposeOptional(tree,statement->statement,*meaning.reference,nil.formation.expression,paths,*plan,reads,other.transported_assignment);
  if(!syntax || nil.effects || absent.effects)return {};
  if(other.effects) {
    if(!effect_scope)return {};
    if(!reads)reads.emplace(tree);
    if(const auto* symbol=std::get_if<SymbolId>(&*meaning.reference)) {
      // Native member syntax reads its base before evaluating the key. The
      // original guarded body read it after these effects: a closed binding
      // with no write except guard formation proves that identity unchanged.
      if(!reads->Private(tree,*symbol))return {};
      const auto formed_writes=nil.formation.expression ?
          reads->WritesWithin(*symbol,*nil.formation.expression) : 0;
      if(reads->WritesWithin(*symbol,*effect_scope)!=formed_writes)return {};
    }
    const auto attach=[&](auto& projection){using T=std::decay_t<decltype(projection)>;
      if constexpr(std::is_same_v<T,OptionalMemberSyntax> || std::is_same_v<T,OptionalCallSyntax>) {
        std::optional<ExprId> access=projection.access;
        // Member keys and the first actual argument provide exact guarded
        // evaluation slots. Never invent an argument/iterator for a zero-arg
        // call or reinterpret an array-argument carrier without its proof.
        if constexpr(std::is_same_v<T,OptionalCallSyntax>)if(!access)access=projection.call;
        if(!access || projection.effects)return false;
        if(!std::holds_alternative<MemberExpr>(tree.expressions[access->value].expression)) {
          const auto* call=std::get_if<CallExpr>(&tree.expressions[access->value].expression);
          if(!call || call->array_arguments)return false;
          if(!call->arguments.count)
            return plan && call->reference==CallReference::kGuardedMember &&
                RedundantGuardSaves(tree,*plan,*other.effects,*reads);
        }
        projection.effects=other.effects;return true;
      } else return false;
    };
    // When a later guard consumes the result, these effects still precede
    // the first access, after its own null check. Attach them to that access's
    // native operand slot. The continuation keeps its independent effects.
    const bool representable=std::visit([&](auto& projection){
      if constexpr(std::is_same_v<std::decay_t<decltype(projection)>,OptionalContinuationSyntax>)
        return std::visit(attach,projection.prefix);
      else return attach(projection);
    },*syntax);
    if(!representable)return {};
  }
  return StatementChoice{*syntax,continued_assignment ? continued_assignment : assignment,transfer,continuation};
}

bool SameTailEffect(const FunctionTree& tree, std::span<const TextId> texts,
                    const NullishEffect& a, const NullishEffect& b) {
  const auto x = EffectExpression(a);
  const auto y = EffectExpression(b);
  if (!x || !y) return false;
  if (SameResult(tree, texts, *x, *y)) return true;
  const auto* left = std::get_if<AssignmentExpr>(&tree.expressions[x->value].expression);
  const auto* right = std::get_if<AssignmentExpr>(&tree.expressions[y->value].expression);
  const auto* target = left ? std::get_if<SymbolTarget>(&left->target) : nullptr;
  const auto* other = right ? std::get_if<SymbolTarget>(&right->target) : nullptr;
  return target && other && target->symbol == other->symbol &&
      SameResult(tree, texts, left->value, right->value);
}

bool EquivalentTailCopies(const FunctionTree& tree, std::span<const TextId> texts,
    std::span<const NullishEffect> nil, std::span<const NullishEffect> absent,
    std::span<const NullishEffect> other, PrivateReads& reads, std::optional<StmtId> scope,
    std::pmr::memory_resource& memory) {
  struct Local { std::size_t position; ExprId assignment; std::uint32_t reads = 0; };
  std::pmr::map<SymbolId, Local> locals(&memory);
  const std::array rows{nil, absent, other};
  for (std::size_t i = 0; i < other.size(); ++i) {
    std::array<SymbolId, kDomains> targets{};
    std::array<ExprId, kDomains> assignments{};
    std::array<ExprId, kDomains> inputs{};
    std::array<std::optional<std::size_t>, kDomains> definitions;
    for (std::size_t domain = 0; domain < rows.size(); ++domain) {
      const auto effect = EffectExpression(rows[domain][i]);
      const auto* assignment = effect ? std::get_if<AssignmentExpr>(&tree.expressions[effect->value].expression) : nullptr;
      const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
      if (!target) return false;
      targets[domain] = target->symbol;
      assignments[domain] = *effect;
      inputs[domain] = assignment->value;
      const auto* input = std::get_if<SymbolExpr>(&tree.expressions[assignment->value.value].expression);
      if (!input) continue;
      if (auto local = locals.find(input->symbol); local != locals.end()) {
        definitions[domain] = local->second.position;
        const auto prior = std::span(inputs).first(domain);
        if (std::ranges::find(prior, inputs[domain]) == prior.end()) ++local->second.reads;
      }
    }
    for (std::size_t domain = 1; domain < rows.size(); ++domain) {
      if (definitions[0] || definitions[domain]) {
        if (definitions[0] != definitions[domain]) return false;
      } else if (!SameResult(tree, texts, inputs[0], inputs[domain]) &&
                 (!scope || !reads.SameCopyValue(tree, inputs[0], inputs[domain],
                     reads.begin[reads.Slot(*scope)], reads.end[reads.Slot(*scope)]))) return false;
    }
    if (std::ranges::all_of(targets, [&](SymbolId target) { return target == targets.front(); })) {
      if (locals.contains(targets[0])) return false;
      continue;
    }
    for (std::size_t domain = 0; domain < rows.size(); ++domain) {
      const auto target = targets[domain];
      // A row-local name may differ only when this definition supplies all
      // of its reads. No implicit liveness or cross-region move is assumed.
      if (!reads.Private(tree, target) || reads.WritesWithin(target, tree.body) != 1) return false;
      const auto [definition, inserted] = locals.try_emplace(target, Local{i, assignments[domain]});
      if (!inserted && (definition->second.position != i || definition->second.assignment != assignments[domain]))
        return false;
    }
  }
  for (const auto& [symbol, local] : locals) {
    if (local.reads != reads.reads[symbol.value].occurrences) return false;
  }
  return true;
}

struct StatementTailChoice {
  StatementChoice choice;
  std::optional<NullishEffectId> tail;
  std::optional<GuardedCallCompletion> completion;
};

// A conditional call may save its result in different temporaries on the
// nullish and taken routes. Interpret private copies in execution order.
// An empty source denotes the optional result, a symbol its incoming value.
std::optional<StatementTailChoice> ChooseSavedResult(const FunctionTree& tree,
    const StatementMeaning& meaning, std::span<const TextId> texts, std::span<const PostfixPath> paths,
    const std::array<std::pmr::vector<NullishEffect>*, kDomains>& rows,
    NullishPlanning& plan, std::optional<PrivateReads>& reads, std::optional<StmtId> scope, std::pmr::memory_resource& memory) {
  constexpr auto taken = static_cast<std::size_t>(NullishDomain::kOther);
  const auto& live = meaning.results[taken];
  const auto store = EffectExpression(rows[taken]->front());
  if (!store) return {};
  const auto* saved = std::get_if<AssignmentExpr>(&tree.expressions[store->value].expression);
  if (!saved) return {};
  auto prefix = meaning;
  for (auto& result : prefix.results) {
    result = StatementResult{{}, result.formation, result.valid};
    result.completion = live.completion;
    result.transfer_statement = live.transfer_statement;
  }
  prefix.results[taken].expression = saved->value;
  auto choice = ChooseStatement(tree, prefix, texts, paths, &plan, reads, scope);
  if (!choice) return {};
  if (!reads) reads.emplace(tree);
  using Source = std::optional<SymbolId>;
  std::pmr::map<SymbolId, Source> outputs(&memory);
  for (std::size_t domain = 0; domain < rows.size(); ++domain) {
    const auto& row = *rows[domain];
    std::pmr::map<SymbolId, Source> values(&memory);
    std::pmr::map<SymbolId, std::uint32_t> uses(&memory);
    const auto read = [&](SymbolId symbol) -> Source {
      const auto found = values.find(symbol);
      if (found == values.end()) return symbol;
      ++uses[symbol];
      return found->second;
    };
    for (std::size_t i = 0; i < row.size(); ++i) {
      const auto effect = EffectExpression(row[i]);
      const auto* assignment = effect ? std::get_if<AssignmentExpr>(&tree.expressions[effect->value].expression) : nullptr;
      const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
      if (!target || !reads->Private(tree, target->symbol)) return {};
      const auto& rhs = tree.expressions[assignment->value.value].expression;
      Source source;
      if (i) {
        const auto* input = std::get_if<SymbolExpr>(&rhs);
        if (!input || !reads->Private(tree, input->symbol)) return {};
        source = read(input->symbol);
      } else if (domain != taken) {
        const auto* literal = std::get_if<TreeLiteral>(&rhs);
        if (!literal || !std::holds_alternative<UndefinedLiteral>(*literal)) return {};
      }
      values.insert_or_assign(target->symbol, source);
    }
    // Return/throw must observe the same saved result on every route.
    const auto& result = meaning.results[domain];
    if (result.completion != live.completion ||
        result.transfer_statement.has_value() != live.transfer_statement.has_value())
      return {};
    if (result.transfer_statement) {
      const auto& node = tree.statements[result.transfer_statement->value].statement;
      const auto& representative = tree.statements[live.transfer_statement->value].statement;
      if (node.index() != representative.index()) return {};
      std::optional<ExprId> operand;
      if (const auto* ret = std::get_if<ReturnStmt>(&node); ret && !ret->implicit_receiver) operand = ret->value;
      if (const auto* thrown = std::get_if<ThrowStmt>(&node)) operand = thrown->value;
      const auto* value = operand ? std::get_if<SymbolExpr>(&tree.expressions[operand->value].expression) : nullptr;
      if (!value || read(value->symbol)) return {};
    }
    // Remove only route-local intermediates. Other writes, including loop
    // state and copies of unrelated values, must agree at the join.
    for (auto it = values.begin(); it != values.end();) {
      const auto symbol = it->first;
      if (uses[symbol] == reads->reads[symbol.value].occurrences &&
          reads->WritesWithin(symbol, tree.body) == 1) it = values.erase(it);
      else ++it;
    }
    if (!domain) outputs.swap(values);
    else if (values != outputs) return {};
  }
  choice->assignment = store;
  std::optional<NullishEffectId> tail;
  for (const auto& effect : std::span(*rows[taken]).subspan(1))
    tail = FollowEffects(plan, tail, AppendEffect(plan, effect));
  return StatementTailChoice{*choice, tail};
}
enum class TailProjection : std::uint8_t { kShared, kGuardedCompletion };
// Reuse the partition's ordered effects. A native call records entry at its
// first argument, then both original continuations execute after normal call
// completion. Its return value never decides which continuation to run.
std::optional<StatementTailChoice> ChooseGuardedCompletion(const FunctionTree& tree,
    const StatementMeaning& meaning, std::span<const TextId> texts, std::span<const PostfixPath> paths,
    std::span<const NullishEffect> nil, std::span<const NullishEffect> absent,
    std::span<const NullishEffect> live, NullishPlanning& plan, std::optional<PrivateReads>& reads, StmtId scope) {
  constexpr auto other = static_cast<std::size_t>(NullishDomain::kOther);
  const auto formed = meaning.results.front().formation.expression;
  if (!formed || !meaning.reference || nil.size() != absent.size() ||
      std::ranges::any_of(meaning.results, [](const StatementResult& part) { return part.Abrupt(); })) return {};
  const auto* binding = std::get_if<SymbolId>(&*meaning.reference);
  if (!binding) return {};
  for (std::size_t i = 0; i < nil.size(); ++i) {
    if (!SameTailEffect(tree, texts, nil[i], absent[i])) return {};
  }
  std::optional<std::size_t> access;
  std::optional<ExprId> invoke, assignment;
  for (std::size_t i = 0; i < live.size(); ++i) {
    const auto effect = EffectExpression(live[i]);
    if (!effect) continue;
    const auto* saved = std::get_if<AssignmentExpr>(&tree.expressions[effect->value].expression);
    const auto expression = saved ? saved->value : *effect;
    const auto* call = std::get_if<CallExpr>(&tree.expressions[expression.value].expression);
    if (!call || call->reference != CallReference::kGuardedMember ||
        StableReference(tree, call->callee) != meaning.reference) continue;
    if (access || call->array_arguments || !call->arguments.count) return {};
    access = i;
    invoke = expression;
    if (saved) assignment = effect;
  }
  if (!access || *access + 1 == live.size()) return {};
  if (!reads) reads.emplace(tree);
  if (!reads->Within(tree, *binding, scope)) return {};
  if (assignment) {
    const auto& saved = std::get<AssignmentExpr>(tree.expressions[assignment->value].expression);
    const auto* target = std::get_if<SymbolTarget>(&saved.target);
    if (!target || !reads->Private(tree, target->symbol)) return {};
    const auto& range = reads->reads[target->symbol.value];
    if (range.first) {
      const auto& branch = std::get<IfStmt>(tree.statements[scope.value].statement);
      const auto arm = reads->Contains(branch.consequent, *assignment) ? std::optional{branch.consequent} : branch.alternate;
      // The optional store also writes undefined on the skipped route.
      // Keep the store only for a private result whose reads all follow it
      // inside the original taken arm, even across repeated activations.
      if (!arm || !reads->Contains(*arm, *assignment) || !reads->Within(tree, target->symbol, *arm) ||
          *range.first < reads->end[assignment->value]) return {};
    }
  }
  auto prefix = meaning;
  for (auto& result : prefix.results) result = StatementResult{{}, result.formation, result.valid};
  auto& call = prefix.results[other];
  call.expression = *invoke;
  for (const auto& effect : live.first(*access)) AppendResultEffect(call, effect, plan);
  auto choice = ChooseStatement(tree, prefix, texts, paths, &plan, reads, scope);
  if (!choice || !std::holds_alternative<OptionalCallSyntax>(choice->syntax)) return {};
  choice->assignment = assignment;
  const auto tail = [&](std::span<const NullishEffect> row) {
    std::optional<NullishEffectId> effects;
    for (const auto& effect : row) effects = FollowEffects(plan, effects, AppendEffect(plan, effect));
    return *effects;
  };
  return StatementTailChoice{*choice, {}, GuardedCallCompletion{tail(nil), tail(live.subspan(*access + 1))}};
}
std::optional<StatementTailChoice> ChooseStatementWithTail(const FunctionTree& tree,
    const StatementMeaning& meaning, std::span<const TextId> texts, std::span<const PostfixPath> paths,
    NullishPlanning& plan, std::optional<PrivateReads>& reads, std::optional<StmtId> effect_scope,
    TailProjection projection = TailProjection::kShared) {
  const auto formed = meaning.results.front().formation.expression;
  if (!meaning.reference || std::ranges::any_of(meaning.results, [&](const StatementResult& result) {
        return !result.valid || !result.formation.valid || result.formation.expression != formed;
      })) return {};
  PhaseArena memory;
  std::pmr::vector<NullishEffectId> pending(&memory);
  std::pmr::vector<NullishEffect> nil(&memory), absent(&memory), other(&memory);
  const std::array rows{&nil, &absent, &other};
  for (std::size_t domain = 0; domain < rows.size(); ++domain) {
    const auto& result = meaning.results[domain];
    if (!result.expression || result.destination || result.transported_assignment) return {};
    if (result.effects) pending.push_back(*result.effects);
    while (!pending.empty()) {
      const auto id = pending.back(); pending.pop_back();
      const auto& effect = plan.effects[id.value];
      if (const auto* pair = std::get_if<NullishEffectSequence>(&effect)) {
        pending.push_back(pair->second);
        pending.push_back(pair->first);
      } else rows[domain]->push_back(effect);
    }
    rows[domain]->push_back(ResultEffect(result));
  }
  if (const auto saved = ChooseSavedResult(tree, meaning, texts, paths, rows, plan, reads, effect_scope, memory))
    return saved;
  const auto split = [&]() -> std::optional<StatementTailChoice> {
    if (projection != TailProjection::kGuardedCompletion || !effect_scope) return {};
    return ChooseGuardedCompletion(tree, meaning, texts, paths, nil, absent, other, plan, reads, *effect_scope);
  };
  if (nil.size() != absent.size() || other.size() <= nil.size()) return split();
  const auto tail = std::span(other).last(nil.size());
  bool same = true;
  for (std::size_t i = 0; i < tail.size(); ++i) {
    if (!SameTailEffect(tree, texts, tail[i], nil[i]) ||
        !SameTailEffect(tree, texts, tail[i], absent[i])) { same = false; break; }
  }
  if (!same) {
    if (!reads) reads.emplace(tree);
    if (!EquivalentTailCopies(tree, texts, nil, absent, tail, *reads, effect_scope, memory)) return split();
  }
  const auto guarded = std::span(other).first(other.size() - tail.size());
  const auto access = EffectExpression(guarded.back());
  if (!access) return split();
  auto prefix = meaning;
  for (auto& result : prefix.results) {
    result.expression.reset();
    result.owning_statement.reset();
    result.effects.reset();
    result.last_effect.reset();
    result.earlier_effects.reset();
  }
  auto& kept = prefix.results[static_cast<std::size_t>(NullishDomain::kOther)];
  kept.expression = *access;
  for(const auto& effect:guarded.first(guarded.size()-1))AppendResultEffect(kept,effect,plan);
  auto choice = ChooseStatement(tree, prefix, texts, paths, &plan, reads, effect_scope);
  if (!choice) return split();
  std::optional<NullishEffectId> common;
  for (const auto& effect : tail) common = FollowEffects(plan, common, AppendEffect(plan, effect));
  return StatementTailChoice{*choice, *common};
}

std::optional<ExprId> GuardedAccess(const FunctionTree& tree, const NullishProjection& projected) {
  std::optional<ExprId> access;
  if (const auto* call = std::get_if<OptionalCallSyntax>(&projected)) access = call->access.value_or(call->call);
  else if (const auto* member = std::get_if<OptionalMemberSyntax>(&projected)) access = member->access;
  if (!access) return {};
  const auto* call = std::get_if<CallExpr>(&tree.expressions[access->value].expression);
  return call && call->reference == CallReference::kGuardedMember ? access : std::nullopt;
}

std::optional<SymbolId> GuardedBinding(const FunctionTree& tree, const NullishProjection& projection) {
  const auto access = GuardedAccess(tree, projection);
  if (!access) return {};
  const auto callee = std::get<CallExpr>(tree.expressions[access->value].expression).callee;
  return std::get<SymbolExpr>(tree.expressions[callee.value].expression).symbol;
}

void SealProjectedGuards(const FunctionTree& tree, const NullishSyntax& plan,
    std::span<std::uint8_t> guarded) {
  if (guarded.empty()) return;
  const auto seal = [&](const auto& projections) {
    for (const auto& projection : projections) {
      if (!projection) continue;
      if (const auto binding = GuardedBinding(tree, *projection)) guarded[binding->value] = 0;
    }
  };
  seal(plan.projections);
  seal(plan.statement_projections);
}

void PlanForwardGuards(const FunctionTree& tree, std::span<const Meaning> expressions,
    std::span<const TextId> texts, std::span<const PostfixPath> paths,
    std::span<const StmtId> lexical_order, std::span<const std::optional<StmtId>> lexical_parents,
    std::span<std::uint8_t> guarded, NullishPlanning& plan, std::optional<PrivateReads>& reads) {
  if(guarded.empty())return;
  bool labels = false;
  for (const auto& statement : tree.statements) {
    const auto* block = std::get_if<BlockStmt>(&statement.statement);
    if (block && block->label) { labels = true; break; }
  }
  if (!labels) return;
  if (std::none_of(guarded.begin(), guarded.end(), [&](bool value) { return value; })) return;

  // Candidates may cross lexical label scaffolding but never another syntax
  // rewrite. Propagate existing omissions down the original syntax once.
  std::vector<std::uint8_t> occupied;
  occupied.resize(tree.statements.size());
  for (auto i = lexical_order.size(); i-- != 0;) {
    const auto s = lexical_order[i].value;
    const auto parent = lexical_parents[s];
    occupied[s] = plan.statement_omitted_by[s] || plan.statement_projections[s] || (parent && occupied[parent->value]);
  }
  const auto graph = BuildStatementProgram(tree, StatementProgramMode::kForwardLabels);
  const auto size = graph.nodes.size();
  struct Candidate { StatementProgramId entry, exit; StmtId enclosing; SymbolId symbol; };
  std::vector<Candidate> candidates;
  candidates.reserve(tree.statements.size());
  std::vector<std::uint32_t> counts, rank;
  std::vector<StatementProgramId> preorder, region;
  rank.resize(size);
  counts.resize(size + 2);
  preorder.resize(size + 1);
  for (std::size_t i = 0; i < graph.postorder.size(); ++i) {
    const auto id = graph.postorder[i];
    rank[id.value] = i;
    preorder[graph.dominators.nodes[id.value].begin] = id;
  }
  for (std::size_t i = 1; i <= graph.postorder.size(); ++i) {
    counts[i + 1] = counts[i];
    const auto id = preorder[i];
    const auto& node = graph.nodes[id.value];
    if (node.kind != StatementProgramKind::kDecision || occupied[node.statement->value]) continue;
    const auto& condition = std::get<IfStmt>(tree.statements[node.statement->value].statement);
    const auto& meaning = expressions[condition.condition.value];
    const auto* symbol = meaning.reference ? std::get_if<SymbolId>(&*meaning.reference) : nullptr;
    if (!symbol || !guarded[symbol->value] || !meaning.formations[0].expression) continue;
    const auto join = graph.postdominators.nodes[id.value].parent;
    if (!join || join->value >= size) continue;
    auto enclosing = graph.label_exits[join->value];
    const auto& exit = graph.nodes[join->value];
    if (exit.kind == StatementProgramKind::kTransfer && !exit.statement)
      enclosing = std::get<StatementTransfer>(exit.successors[0]).target;
    if (!enclosing || occupied[enclosing->value]) continue;
    if (!reads) reads.emplace(tree);
    if (!reads->Encloses(*enclosing, *node.statement) || !reads->Within(tree, *symbol, *enclosing)) continue;
    candidates.push_back({id, {join->value}, *enclosing, *symbol});
    ++counts[i + 1];
  }
  if (candidates.empty()) return;
  std::vector<StatementMeaning> discarded, assigned;
  std::vector<std::uint8_t> members;
  discarded.resize(size);
  assigned.resize(size);
  members.resize(size);
  region.resize(size);
  StatementMeaning completed;
  for (auto& outcome : completed.results) outcome.valid = true;
  completed.evaluation = StatementResult{{}, {}, true};
  const std::vector<StatementMeaning> no_children;
  for (const auto [entry, exit, enclosing, symbol] : candidates) {
    const auto& first = graph.dominators.nodes[entry.value];
    const auto& stop = graph.dominators.nodes[exit.value];
    const bool owned_exit = first.begin <= stop.begin && stop.begin < first.end;
    // Independently inspect each innermost candidate at most once. The join
    // may have other predecessors, but every node before it is entry-dominated.
    const auto inner = counts[first.end] - counts[first.begin] -
        (owned_exit ? counts[stop.end] - counts[stop.begin] : 0);
    if (inner != 1) continue;
    region.clear();
    for (auto i = first.begin; i < first.end;) {
      if (owned_exit && i == stop.begin) { i = stop.end; continue; }
      const auto id = preorder[i++];
      region.push_back(id);
      members[id.value] = 1;
    }
    std::sort(region.begin(), region.end(), [&](auto a, auto b) { return rank[a.value] < rank[b.value]; });
    std::optional<StmtId> transfer;
    bool closed = true;
    for (const auto id : region) {
      const auto& node = graph.nodes[id.value];
      if (node.kind == StatementProgramKind::kBarrier || node.kind == StatementProgramKind::kTransfer) {
        closed = false;
        break;
      }
      if (const auto s = node.statement) {
        if (occupied[s->value] || graph.bound_scopes[id.value] != graph.bound_scopes[entry.value]) {
          closed = false;
          break;
        }
        // Omitting a decision must not drop a lexical child that is outside
        // the guarded execution region. Empty label wrappers can stay printed.
        StatementChildren(tree, *s, [&](StmtId child) { closed &= members[child.value] != 0; });
        const auto& statement = tree.statements[s->value].statement;
        const auto* destination = std::get_if<StatementProgramId>(&node.successors[0]);
        if (destination && *destination == exit &&
            (std::holds_alternative<BreakStmt>(statement) || std::holds_alternative<ContinueStmt>(statement)))
          transfer = s;
      }
      const auto edge = [&](const StatementSuccessor& next, std::span<const StatementMeaning> meanings) -> const StatementMeaning& {
        const auto* target = std::get_if<StatementProgramId>(&next);
        if (target && *target == exit) return completed;
        if (target && members[target->value]) return meanings[target->value];
        closed = false;
        return completed;
      };
      for (const auto observation : {StatementObservation::kDiscarded, StatementObservation::kAssigned}) {
        auto& meanings = observation == StatementObservation::kDiscarded ? discarded : assigned;
        auto& value = meanings[id.value];
        switch (node.kind) {
          case StatementProgramKind::kTransparent:
            value = edge(node.successors[0], meanings);
            break;
          case StatementProgramKind::kExpression:
            value = FollowStatements(InterpretStatement(tree, *node.statement, expressions, texts, no_children,
                observation, plan, reads), edge(node.successors[0], meanings), plan, tree, reads);
            break;
          case StatementProgramKind::kDecision: {
            const auto& branch = std::get<IfStmt>(tree.statements[node.statement->value].statement);
            const auto& yes = edge(node.successors[0], meanings);
            const auto& no = edge(node.successors[1], meanings);
            value = DecideStatements(tree, texts, expressions[branch.condition.value], yes, no);
            break;
          }
          case StatementProgramKind::kTransfer:
          case StatementProgramKind::kBarrier: break;
        }
      }
      if (!closed) break;
    }
    for (const auto id : region) { members[id.value] = 0; }
    if (!closed || !transfer) continue;
    // The guard's following siblings also belong to this checked region.
    // Reuse the exit's enclosing syntax to check all writes to the callee
    // snapshot before emitting the guarded effects at the first argument.
    auto chosen = ChooseStatement(tree, discarded[entry.value], texts, paths, &plan, reads, enclosing);
    if (!chosen) chosen = ChooseStatement(tree, assigned[entry.value], texts, paths, &plan, reads, enclosing);
    std::optional<NullishEffectId> tail;
    if (!chosen) {
      if (const auto shared = ChooseStatementWithTail(tree, discarded[entry.value], texts, paths,
          plan, reads, enclosing)) {
        chosen = shared->choice;
        tail = shared->tail;
      }
    }
    if (!chosen) continue;
    if (GuardedBinding(tree, chosen->syntax) != symbol) continue;
    const auto root = *graph.nodes[entry.value].statement;
    plan.statement_projections[root.value] = chosen->syntax;
    plan.statement_continuations[root.value] = chosen->continuation;
    if (tail) {
      if (plan.statement_tail_effects.empty()) plan.statement_tail_effects.resize(tree.statements.size());
      plan.statement_tail_effects[root.value] = tail;
    }
    plan.statement_assignments[root.value] = chosen->assignment;
    plan.statement_transfers[root.value] = transfer;
    plan.statement_forms[root.value] = NullishStatementForm::kProgram;
    for (const auto id : region) {
      const auto s = graph.nodes[id.value].statement;
      if (s && *s != root && !std::holds_alternative<BlockStmt>(tree.statements[s->value].statement))
        plan.statement_omitted_by[s->value] = root;
    }
  }
}

// The original invocation must be the first evaluated operation of the
// continuation. Following its first eager operand keeps a getter before the
// call's arguments, including when the invocation is used by await or a test.
std::optional<ExprId> JoinedInvocation(const FunctionTree& tree, StmtId continuation) {
  const auto& statement = tree.statements[continuation.value].statement;
  if (std::holds_alternative<ForInStmt>(statement) || std::holds_alternative<ForOfStmt>(statement) ||
      std::holds_alternative<SwitchCaseStmt>(statement)) return {};
  std::optional<ExprId> first;
  VisitStatementExpressions(statement, [&](ExprId id) { if (!first) first = id; });
  while (first) {
    const auto& expression = tree.expressions[first->value].expression;
    if (const auto* call = std::get_if<ExplicitReceiverCallExpr>(&expression)) {
      if (call->surface == ReceiverCallSurface::kGroupedOptional) return first;
    }
    // Ownership order does not include the pre-operand reference/environment
    // actions on these grammar forms. They are barriers to a moved getter.
    if (HostOperationOf(expression) || std::holds_alternative<ClassExpr>(expression) ||
        std::holds_alternative<SuperCallExpr>(expression) ||
        std::holds_alternative<GlobalNameExpr>(expression)) return {};
    first.reset();
    VisitExpressionChildren(tree, expression, [&](ExprId id) {
      if (!first) first = id;
    });
  }
  return {};
}

template<class Store>
bool ReplayJoinedStores(const NullishSyntax& plan, const StatementResult& state, Store store,
    std::pmr::vector<NullishEffectId>& pending) {
  if (!state.assignment || state.transported_assignment) return false;
  if (state.effects) pending.push_back(*state.effects);
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    const auto& effect = plan.effects[id.value];
    if (const auto* sequence = std::get_if<NullishEffectSequence>(&effect)) {
      pending.push_back(sequence->second);
      pending.push_back(sequence->first);
    } else {
      const auto expression = EffectExpression(effect);
      if (!expression || !store(*expression)) return false;
    }
  }
  return store(*state.assignment);
}

bool KeepsJoinedOperand(const FunctionTree& tree, ExprId root, const std::pmr::set<SymbolId>& retired,
                        std::pmr::vector<ExprId>& pending) {
  pending.clear();
  pending.push_back(root);
  while (!pending.empty()) {
    const auto at = pending.back();
    pending.pop_back();
    const auto& node = tree.expressions[at.value].expression;
    if (const auto* use = std::get_if<SymbolExpr>(&node); use && retired.contains(use->symbol)) return false;
    if (const auto* use = std::get_if<UpdateExpr>(&node); use && retired.contains(use->symbol)) return false;
    if (const auto* use = std::get_if<AssignmentExpr>(&node)) {
      const auto* write = std::get_if<SymbolTarget>(&use->target);
      if (write && retired.contains(write->symbol)) return false;
    }
    VisitExpressionChildren(tree, node, [&](ExprId child) { pending.push_back(child); });
  }
  return true;
}

// The verified source tree still evaluates both original incoming values.
// Retiring their stores requires both a nullish partition and proof that no
// surviving read can see either private binding's former value. A present
// arm can forward the guard's receiver binding without assigning it again.
std::optional<OptionalMemberSyntax> JoinedOptionalMember(const FunctionTree& tree, StmtId guard,
    const ExplicitReceiverCallExpr& call, const StatementMeaning& meaning,
    const NullishSyntax& plan, std::optional<PrivateReads>& index,
    std::optional<StmtId> invocation_guard = {}, std::pmr::set<SymbolId>* retired = nullptr) {
  const auto* callee = std::get_if<SymbolExpr>(&tree.expressions[call.callee.value].expression);
  const auto* receiver = std::get_if<SymbolExpr>(&tree.expressions[call.receiver.value].expression);
  if (!callee || !receiver || callee->symbol == receiver->symbol || !meaning.reference) return {};
  const auto forwarded = *meaning.reference == Reference{receiver->symbol};
  if (!index) index.emplace(tree);
  auto& reads = *index;
  const bool private_callee = invocation_guard ? reads.Within(tree, callee->symbol, *invocation_guard) :
      reads.Private(tree, callee->symbol) && reads.reads[callee->symbol.value].occurrences == 1;
  if (!private_callee ||
      !reads.Private(tree, receiver->symbol)) return {};
  const auto& receiver_reads = reads.reads[receiver->symbol.value];
  if (!forwarded && receiver_reads.occurrences != 1) return {};
  if (forwarded && (!receiver_reads.first || !receiver_reads.last ||
      *receiver_reads.first < reads.begin[reads.Slot(guard)] ||
      *receiver_reads.last != reads.begin[call.receiver.value])) return {};
  if (const auto* base = std::get_if<SymbolId>(&*meaning.reference)) {
    const auto kind = tree.symbols[base->value].kind;
    // A computed key or getter can reach captures and module bindings.
    // Only the original invocation's local binding may carry this identity.
    if (reads.reads[base->value].captured ||
        (kind == BindingKind::kParameter && tree.strictness != Strictness::kStrict) ||
        (kind != BindingKind::kParameter && kind != BindingKind::kLocal &&
            kind != BindingKind::kCompilerTemporary)) return {};
  }
  std::optional<ExprId> member, member_base;
  const auto formation = meaning.results[0].formation.expression;
  PhaseArena memory;
  std::pmr::map<SymbolId, ExprId> values(&memory);
  std::pmr::set<SymbolId> discarded(&memory);
  std::pmr::vector<NullishEffectId> pending(&memory);
  const auto is_undefined = [&](ExprId id) {
    const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[id.value].expression);
    return literal && std::holds_alternative<UndefinedLiteral>(*literal);
  };
  const auto read_value = [&](ExprId id) -> std::optional<ExprId> {
    const auto& expression = tree.expressions[id.value].expression;
    if (const auto* read = std::get_if<SymbolExpr>(&expression)) {
      if (const auto saved = values.find(read->symbol); saved != values.end()) return saved->second;
    }
    if (StableReference(tree, id) == meaning.reference || std::holds_alternative<TreeLiteral>(expression)) return id;
    return {};
  };
  for (std::size_t domain = 0; domain < kDomains; ++domain) {
    const auto& state = meaning.results[domain];
    if (!state.valid || state.Abrupt() || !state.formation.valid || state.formation.expression != formation) return {};
    const bool present = domain == static_cast<std::size_t>(NullishDomain::kOther);
    values.clear();
    std::optional<ExprId> access, base;
    const auto store = [&](ExprId id) {
      const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[id.value].expression);
      const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
      if (!target || !reads.Private(tree, target->symbol)) return false;
      if (target->symbol != callee->symbol && target->symbol != receiver->symbol) {
        // An arm-local transport may lose its write only if all its reads
        // belong to this guard. Check retained subtrees again after selection.
        const auto& use = reads.reads[target->symbol.value];
        if (use.occurrences && !reads.Within(tree, target->symbol, guard)) return false;
        discarded.insert(target->symbol);
      }
      if (meaning.reference == Reference{target->symbol} && (!forwarded || present)) return false;
      auto value = read_value(assignment->value);
      if (!value && present && !access) {
        const auto* read = std::get_if<MemberExpr>(&tree.expressions[assignment->value.value].expression);
        if (!read || read->lookup != analysis::PropertyLookup::kObject) return false;
        base = read_value(read->base);
        if (!base || StableReference(tree, *base) != meaning.reference) return false;
        access = assignment->value;
        value = access;
      }
      if (!value) return false;
      values.insert_or_assign(target->symbol, *value);
      return true;
    };
    if (!ReplayJoinedStores(plan, state, store, pending)) return {};
    const auto callable = values.find(callee->symbol);
    const auto explicit_receiver = values.find(receiver->symbol);
    if (callable == values.end()) return {};
    if (present) {
      if (!access || !base || callable->second != access) return {};
      if (explicit_receiver == values.end()) {
        if (!forwarded) return {};
      } else if (StableReference(tree, explicit_receiver->second) != meaning.reference) return {};
      member = access;
      member_base = base;
    } else if (!is_undefined(callable->second) || explicit_receiver == values.end() ||
        !is_undefined(explicit_receiver->second)) return {};
  }
  if (!member || !member_base) return {};
  // The moved member retains its original key tree. Retiring an arm's
  // private stores may not leave a key (or reference formation) reading one.
  const auto& read = std::get<MemberExpr>(tree.expressions[member->value].expression);
  std::pmr::vector<ExprId> operands(discarded.get_allocator().resource());
  // The guarded caller checks this member's key against the full union
  // of retired symbols. Formation is a separate proof in both routes.
  if (!retired) {
    const auto* key = std::get_if<ComputedKey>(&read.key);
    if (key && !KeepsJoinedOperand(tree, key->expression, discarded, operands)) return {};
  }
  if (formation && !KeepsJoinedOperand(tree, *formation, discarded, operands)) return {};
  if (const auto* base = std::get_if<SymbolId>(&*meaning.reference);
      base && reads.WritesWithin(*base, *member)) return {};
  if (retired) retired->insert(discarded.begin(), discarded.end());
  return OptionalMemberSyntax{*member, formation.value_or(*member_base), *member, {}, {}, {}};
}

std::optional<ExprId> GuardedJoinedInvocation(const FunctionTree& tree, const StatementMeaning& meaning) {
  const auto& present = meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
  const auto* expression = present.expression ? std::get_if<ExprId>(&*present.expression) : nullptr;
  if (!expression) return {};
  const auto* call = std::get_if<ExplicitReceiverCallExpr>(&tree.expressions[expression->value].expression);
  if (!call || call->surface != ReceiverCallSurface::kGroupedOptional ||
      StableReference(tree, call->callee) != meaning.reference || !meaning.reference) return {};
  for (std::size_t domain = 0; domain < kDomains; ++domain) {
    const auto& state = meaning.results[domain];
    if (!state.valid || state.Abrupt() || !state.formation.valid || state.formation.expression ||
        state.assignment || state.effects || state.transported_assignment ||
        (domain != static_cast<std::size_t>(NullishDomain::kOther) && state.expression)) return {};
  }
  return *expression;
}

// The nil paths of each prefix must publish the same absent Reference.
// Replay the original private transfers; a getter, call or live write on
// one of these paths cannot be absorbed by the native optional chain.
bool AbsentJoinedReference(const FunctionTree& tree, StmtId root, const StatementResult& state,
    SymbolId callee, SymbolId receiver, const NullishSyntax& plan, const PrivateReads& reads,
    std::pmr::set<SymbolId>& retired) {
  auto* memory = retired.get_allocator().resource();
  std::pmr::set<SymbolId> absent(memory);
  const auto store = [&](ExprId expression) {
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[expression.value].expression);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    if (!target || !reads.Private(tree, target->symbol)) return false;
    const auto& value = tree.expressions[assignment->value.value].expression;
    const auto* literal = std::get_if<TreeLiteral>(&value);
    const auto* copy = std::get_if<SymbolExpr>(&value);
    if (!(literal && std::holds_alternative<UndefinedLiteral>(*literal)) &&
        !(copy && absent.contains(copy->symbol))) return false;
    if (target->symbol != callee && target->symbol != receiver &&
        reads.reads[target->symbol.value].occurrences && !reads.Within(tree, target->symbol, root)) return false;
    retired.insert(target->symbol);
    absent.insert(target->symbol);
    return true;
  };
  std::pmr::vector<NullishEffectId> pending(memory);
  return ReplayJoinedStores(plan, state, store, pending) && absent.contains(callee) && absent.contains(receiver);
}

std::optional<JoinedOptionalInvocation> JoinGuardedInvocation(const FunctionTree& tree, StmtId root,
    StmtId continuation, const ExplicitReceiverCallExpr& call, std::span<const StatementMeaning> assigned,
    NullishSyntax& plan, std::optional<PrivateReads>& index) {
  const auto* callee = std::get_if<SymbolExpr>(&tree.expressions[call.callee.value].expression);
  const auto* receiver = std::get_if<SymbolExpr>(&tree.expressions[call.receiver.value].expression);
  if (!callee || !receiver || callee->symbol == receiver->symbol) return {};
  if (!index) index.emplace(tree);
  const auto& reads = *index;
  if (!reads.Within(tree, callee->symbol, continuation) ||
      !reads.Within(tree, receiver->symbol, continuation)) return {};

  PhaseArena local;
  auto* memory = &local;
  std::pmr::vector<ExprId> members(memory);
  std::pmr::set<SymbolId> retired(memory);
  std::optional<ExprId> base;
  std::optional<Reference> previous;
  auto guard = root;
  // The present outcome can carry another original guard program. Consume
  // each domain summary once, keeping its actual formation on the spine.
  for (;;) {
    const auto& meaning = assigned[guard.value];
    const auto* symbol = meaning.reference ? std::get_if<SymbolId>(&*meaning.reference) : nullptr;
    if (!symbol || !reads.Within(tree, *symbol, root)) return {};
    const auto formation = meaning.results[0].formation.expression;
    const auto* assignment = formation ? std::get_if<AssignmentExpr>(&tree.expressions[formation->value].expression) : nullptr;
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    if (!target || target->symbol != *symbol) return {};
    for (const auto& outcome : meaning.results)
      if (!outcome.valid || outcome.Abrupt() || !outcome.formation.valid ||
          outcome.formation.preceding_read || outcome.formation.expression != formation) return {};
    if (previous) {
      const auto* member = std::get_if<MemberExpr>(&tree.expressions[assignment->value.value].expression);
      if (!member || member->lookup != analysis::PropertyLookup::kObject ||
          StableReference(tree, member->base) != previous) return {};
      members.push_back(assignment->value);
    } else {
      base = assignment->value;
    }
    retired.insert(*symbol);
    const auto& present = meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
    const auto* next = present.expression ? std::get_if<StatementProgramValue>(&*present.expression) : nullptr;
    if (!next) {
      const auto member = JoinedOptionalMember(tree, guard, call, meaning, plan, index, continuation, &retired);
      if (!member) return {};
      members.push_back(member->member);
      break;
    }
    if (present.effects || present.assignment || present.transported_assignment ||
        next->statement == guard || !reads.Encloses(guard, next->statement)) return {};
    for (const auto domain : {NullishDomain::kNull, NullishDomain::kUndefined}) {
      if (!AbsentJoinedReference(tree, root, meaning.results[static_cast<std::size_t>(domain)],
          callee->symbol, receiver->symbol, plan, reads, retired)) return {};
    }
    previous = meaning.reference;
    guard = next->statement;
  }

  // All retained computed keys, the first value and arguments keep their
  // original reads. The removed transport must be private to this program.
  retired.insert(callee->symbol);
  retired.insert(receiver->symbol);
  std::pmr::vector<ExprId> pending(memory);
  if (!KeepsJoinedOperand(tree, *base, retired, pending)) return {};
  for (const auto id : members) {
    const auto& member = std::get<MemberExpr>(tree.expressions[id.value].expression);
    if (const auto* key = std::get_if<ComputedKey>(&member.key); key && !KeepsJoinedOperand(tree, key->expression, retired, pending)) return {};
  }
  for (const auto arg : std::span{tree.arguments}.subspan(call.arguments.first, call.arguments.count))
    if (!KeepsJoinedOperand(tree, arg, retired, pending)) return {};
  const std::size_t limit = std::numeric_limits<std::uint32_t>::max();
  RequireTree(members.size() <= limit - plan.joined_optional_members.size(), TreeStructureError::kResourceLimit);
  const auto first = static_cast<std::uint32_t>(plan.joined_optional_members.size());
  plan.joined_optional_members.insert(plan.joined_optional_members.end(), members.begin(), members.end());
  return JoinedOptionalInvocation{*base, first, static_cast<std::uint32_t>(members.size())};
}

void PlanJoinedInvocations(const FunctionTree& tree, std::span<const StatementMeaning> discarded,
    std::span<const StatementMeaning> assigned,
    std::span<const std::optional<StmtId>> parents, std::span<const StmtId> order,
    std::span<std::uint32_t> occupied, NullishSyntax& plan, std::optional<PrivateReads>& reads) {
  // Existing statement rewrites own their original activation. Borrow their
  // traversal's parent and scratch arrays; do not move a guard across it.
  for (auto it = order.rbegin(); it != order.rend(); ++it) {
    const auto id = *it;
    const auto parent = parents[id.value];
    occupied[id.value] = plan.statement_omitted_by[id.value] || plan.statement_projections[id.value] ||
        (parent && occupied[parent->value]);
    if (occupied[id.value]) continue;
    const auto& node = tree.statements[id.value];
    const auto* block = std::get_if<BlockStmt>(&node.statement);
    if (!block) continue;
    const auto children = std::span{tree.children}.subspan(block->first_child, block->child_count);
    for (std::size_t i = 1; i < children.size(); ++i) {
      const auto guard = children[i - 1];
      const auto continuation = children[i];
      if (!std::holds_alternative<IfStmt>(tree.statements[guard.value].statement) ||
          plan.statement_projections[guard.value] || plan.statement_omitted_by[guard.value] ||
          plan.statement_omitted_by[continuation.value]) continue;
      if (!plan.statement_projections[continuation.value]) {
        if (const auto invocation = GuardedJoinedInvocation(tree, discarded[continuation.value])) {
          const auto& call = std::get<ExplicitReceiverCallExpr>(tree.expressions[invocation->value].expression);
          if (const auto syntax = JoinGuardedInvocation(tree, guard, continuation, call, assigned, plan, reads)) {
            if (plan.joined_optional_invocations.empty()) plan.joined_optional_invocations.resize(tree.expressions.size());
            plan.joined_optional_invocations[invocation->value] = *syntax;
            plan.statement_projections[continuation.value] = OptionalCallSyntax{*invocation, syntax->base, {}, {}, {}, {}, {}};
            plan.statement_omitted_by[guard.value] = continuation;
            plan.statement_expressions_by[call.callee.value] = continuation;
            plan.statement_expressions_by[call.receiver.value] = continuation;
            continue;
          }
        }
      }
      const auto invocation = JoinedInvocation(tree, continuation);
      if (!invocation) continue;
      const auto& call = std::get<ExplicitReceiverCallExpr>(tree.expressions[invocation->value].expression);
      if (const auto syntax = JoinedOptionalMember(tree, guard, call, assigned[guard.value], plan, reads)) {
        plan.statement_projections[guard.value] = *syntax;
        plan.statement_omitted_by[guard.value] = guard;
        plan.statement_expressions_by[call.callee.value] = guard;
        plan.statement_expressions_by[call.receiver.value] = guard;
        plan.joined_calls[invocation->value] = guard;
      }
    }
  }
}

void PlanContinuations(const FunctionTree& tree,std::span<const Meaning> expressions,std::span<const TextId> texts,
    std::span<const PostfixPath> paths,std::span<std::uint8_t> guarded,NullishPlanning& plan,std::optional<PrivateReads>& reads) {
  if(guarded.empty())return;
  SealProjectedGuards(tree,plan,guarded);
  const bool recover_function_transfers = std::any_of(guarded.begin(), guarded.end(), [&](bool value) {
    return value;
  });
  bool transfers=false;
  for(const auto& statement:tree.statements) {
    if (std::holds_alternative<LoopStmt>(statement.statement) ||
        std::holds_alternative<ForInStmt>(statement.statement) ||
        std::holds_alternative<ForOfStmt>(statement.statement) ||
        std::holds_alternative<SwitchCaseStmt>(statement.statement) ||
        (recover_function_transfers && (std::holds_alternative<ReturnStmt>(statement.statement) ||
          std::holds_alternative<ThrowStmt>(statement.statement)))) {
      transfers = true;
      break;
    }
  }
  if(!transfers)return;
  const auto mode = recover_function_transfers ? StatementProgramMode::kFunctionTransfers :
      StatementProgramMode::kStructuredTransfers;
  const auto program=BuildStatementProgram(tree,mode);const auto count=program.nodes.size();
  std::vector<StatementMeaning> discarded,assigned;
  std::vector<std::uint32_t> first,last;
  std::vector<std::optional<StmtId>> owners;std::vector<StatementProgramId> pending;
  discarded.resize(count);assigned.resize(count);first.resize(count);last.resize(count);
  owners.resize(count);pending.resize(2*count);
  const std::vector<StatementMeaning> empty;
  const auto successor=[&](const StatementSuccessor& next,std::span<const StatementMeaning> meanings) {
    if(const auto* node=std::get_if<StatementProgramId>(&next))return meanings[node->value];
    StatementMeaning result;
    if(const auto* transfer=std::get_if<StatementTransfer>(&next))
      for(auto& value:result.results){value.valid=true;value.completion=*transfer;}
    return result;
  };
  for(const auto id:program.postorder) {
    const auto& node=program.nodes[id.value];
    first[id.value]=last[id.value]=program.dominators.nodes[id.value].begin;
    for(const auto& next:node.successors)if(const auto* child=std::get_if<StatementProgramId>(&next)) {
      first[id.value]=std::min(first[id.value],first[child->value]);last[id.value]=std::max(last[id.value],last[child->value]);
    }
    for(const auto observation:{StatementObservation::kDiscarded,StatementObservation::kAssigned}) {
      auto& meanings=observation==StatementObservation::kDiscarded ? discarded : assigned;
      auto& value=meanings[id.value];
      switch(node.kind) {
        case StatementProgramKind::kBarrier:break;
        case StatementProgramKind::kTransparent:value=successor(node.successors[0],meanings);break;
        case StatementProgramKind::kTransfer:
          value=successor(node.successors[0],meanings);
          if (std::holds_alternative<StatementStop>(node.successors[0]))
            for (auto& outcome : value.results) outcome.valid = true;
          for(auto& outcome:value.results)outcome.transfer_statement=node.statement;
          break;
        case StatementProgramKind::kExpression: {
          const auto following=successor(node.successors[0],meanings);
          value=FollowStatements(InterpretStatement(tree,*node.statement,expressions,texts,empty,
              observation,plan,reads,&following),following,plan,tree,reads);
          break;
        }
        case StatementProgramKind::kDecision:
          value=DecideStatements(tree,texts,expressions[std::get<IfStmt>(tree.statements[node.statement->value].statement).condition.value],
            successor(node.successors[0],meanings),successor(node.successors[1],meanings));break;
      }
    }
  }
  for(auto at=program.postorder.size();at-->0;) {
    const auto id=program.postorder[at];const auto& node=program.nodes[id.value];
    if(node.kind!=StatementProgramKind::kDecision || owners[id.value])continue;
    const auto& domain=program.dominators.nodes[id.value];
    // The root must dominate every covered occurrence, including shared
    // continuations. Euler extrema summarize the entire forward footprint;
    // an alternative incoming arm cannot lose its effects through this plan.
    if(!domain.begin || first[id.value]<domain.begin || last[id.value]>=domain.end)continue;
    // The dominated statement program owns the original effect order. Its
    // following siblings can hold argument preparations. Reuse the private
    // read/write index over the function to protect the one saved reference.
    auto chosen=ChooseStatement(tree,discarded[id.value],texts,paths,&plan,reads,tree.body);
    if(!chosen)chosen=ChooseStatement(tree,assigned[id.value],texts,paths,&plan,reads,tree.body);
    std::optional<NullishEffectId> tail;
    if (!chosen) {
      const auto& branch = std::get<IfStmt>(tree.statements[node.statement->value].statement);
      if (expressions[branch.condition.value].formations[0].expression) {
        // Like the unsplit projection above, argument preparation can be a
        // following sibling of the guard. Check the entire function for writes
        // to the saved callee before placing these effects inside the call.
        const auto shared = ChooseStatementWithTail(tree, discarded[id.value], texts, paths, plan, reads, tree.body);
        if (shared && GuardedAccess(tree, shared->choice.syntax)) {
          chosen = shared->choice;
          tail = shared->tail;
        }
      }
    }
    if(!chosen)continue;
    const auto binding = GuardedBinding(tree, chosen->syntax);
    if (chosen->transfer && !binding) {
      const auto& transfer = tree.statements[chosen->transfer->value].statement;
      if (std::holds_alternative<ReturnStmt>(transfer) || std::holds_alternative<ThrowStmt>(transfer)) continue;
    }
    if (binding) guarded[binding->value] = 0;
    const auto root=*node.statement;plan.statement_projections[root.value]=chosen->syntax;
    if (tail) {
      if (plan.statement_tail_effects.empty()) plan.statement_tail_effects.resize(tree.statements.size());
      plan.statement_tail_effects[root.value] = tail;
    }
    plan.statement_continuations[root.value]=chosen->continuation;plan.statement_assignments[root.value]=chosen->assignment;plan.statement_transfers[root.value]=chosen->transfer;
    plan.statement_forms[root.value]=NullishStatementForm::kProgram;
    std::size_t size=0;pending[size++]=id;
    while(size) {
      const auto current=pending[--size];if(owners[current.value])continue;owners[current.value]=root;
      const auto& owned=program.nodes[current.value];
      if(owned.statement && *owned.statement!=root)plan.statement_omitted_by[owned.statement->value]=root;
      for(const auto& next:owned.successors)if(const auto* target=std::get_if<StatementProgramId>(&next)) {
        RequireTree(size<pending.size(),TreeStructureError::kOwnership);pending[size++]=*target;
      }
    }
  }
}

}
std::variant<NullishSyntax, TreeStructureError> PlanNullishSyntax(
    const FunctionTree& tree) {
  try {
    const auto count = tree.expressions.size();
    bool selection = false, binding = false, nullish = false, joined = false;
    for (const auto& node : tree.expressions) {
      selection |= std::holds_alternative<ConditionalExpr>(node.expression);
      binding |= std::holds_alternative<SymbolExpr>(node.expression) || std::holds_alternative<ThisExpr>(node.expression);
      if (const auto* call = std::get_if<ExplicitReceiverCallExpr>(&node.expression))
        joined |= call->surface == ReceiverCallSurface::kGroupedOptional;
      if (const auto* literal = std::get_if<TreeLiteral>(&node.expression))
        nullish |= std::holds_alternative<NullLiteral>(*literal) || std::holds_alternative<UndefinedLiteral>(*literal);
    }
    bool statement_selection=false;
    for(const auto& node:tree.statements) {statement_selection |= std::holds_alternative<IfStmt>(node.statement);}
    if ((!selection && !statement_selection) || !binding || !nullish) return NullishSyntax{};
    // Results own their flat tables. All lookup keys and traversal queues
    // expire before the planning arena rewinds.
    PhaseArena scratch;
    NullishPlanning plan(scratch);
    std::pmr::vector<Meaning> meanings{&scratch};
    std::pmr::vector<Inputs> inputs{&scratch};
    std::pmr::vector<PostfixPath> paths{&scratch};
    // Intern UTF-16 values once. Repeated selection joins compare strong IDs,
    // not long shared strings per expression or a literal-pool layout premise.
    std::pmr::vector<TextId> texts{&scratch}, ordered{&scratch};
    texts.resize(tree.texts.size()); ordered.resize(tree.texts.size());
    for (std::size_t i = 0; i < ordered.size(); ++i) ordered[i] = {static_cast<std::uint32_t>(i)};
    std::sort(ordered.begin(), ordered.end(), [&](TextId left, TextId right) {
      const auto& a = tree.texts[left.value]; const auto& b = tree.texts[right.value];
      return a < b;
    });
    std::optional<TextId> canonical;
    for (const auto id : ordered) {
      if (!canonical || tree.texts[canonical->value] != tree.texts[id.value]) canonical = id;
      texts[id.value] = *canonical;
    }
    std::pmr::vector<std::optional<ExprId>> parent{&scratch}; std::pmr::vector<std::uint8_t> pending{&scratch};
    std::pmr::vector<ExprId> queue{&scratch};
    plan.projections.resize(count); plan.omitted_by.resize(count);
    plan.omitted_properties_by.resize(tree.properties.size());
    meanings.resize(count); inputs.resize(count); parent.resize(count);
    paths.resize(count);
    pending.resize(count); queue.resize(count);
    std::size_t ready = 0;
    for (std::size_t i = 0; i < count; ++i) {
      inputs[i] = Children(tree.expressions[i].expression); pending[i] = inputs[i].count;
      for (std::uint8_t child = 0; child < inputs[i].count; ++child) {
        const auto id = inputs[i].ids[child];
        RequireTree(id.value < count && !parent[id.value], TreeStructureError::kOwnership);
        parent[id.value] = ExprId{static_cast<std::uint32_t>(i)};
      }
      if (!pending[i]) queue[ready++] = {static_cast<std::uint32_t>(i)};
    }
    std::optional<PrivateReads> private_reads;
    for (std::size_t at = 0; at < ready; ++at) {
      const auto id = queue[at]; meanings[id.value] = Interpret(tree, id, meanings, texts);
      if (const auto* member = std::get_if<MemberExpr>(&tree.expressions[id.value].expression)) {
        // An original postfix spine evaluates each base/key/getter in order.
        // Summarize its stable starting reference bottom-up once, rather than
        // replaying every candidate's chain. Arbitrary keys stay opaque/owned;
        // the guard skips all of them only when its original receiver is nil.
        // super is a home-object reference, not an optional access on this.
        // A value read from super may be tested later, but this reference itself
        // must never become `this?.name` or the invalid `super?.name`.
        if (member->lookup == analysis::PropertyLookup::kObject) {
          if (const auto reference = StableReference(tree, member->base)) paths[id.value] = {reference, id};
          else paths[id.value] = paths[member->base.value];
        }
      } else if (const auto* call = std::get_if<CallExpr>(&tree.expressions[id.value].expression)) {
        if ((call->reference == CallReference::kValue || call->reference == CallReference::kGuardedMember) &&
            StableReference(tree,call->callee))
          paths[id.value] = {StableReference(tree,call->callee),id};
        else if (call->reference == CallReference::kMember ||
            !std::holds_alternative<MemberExpr>(tree.expressions[call->callee.value].expression)) {
          // Calls returning values have no receiver Reference; member calls
          // retain theirs. A value invocation on a member must stay detached:
          // native chaining would bind a receiver that the original discarded.
          // This is a Reference obligation, not an opcode or layout whitelist.
          paths[id.value] = paths[call->callee.value];
        }
      }
      if (const auto* conditional = std::get_if<ConditionalExpr>(&tree.expressions[id.value].expression)) {
        const auto project = [&](const Meaning& meaning, std::optional<NullishExpressionPrefix> prefix = {}) {
          const auto nil = meaning.results[static_cast<std::size_t>(NullishDomain::kNull)];
          const auto absent = meaning.results[static_cast<std::size_t>(NullishDomain::kUndefined)];
          const auto other = meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
          const auto formed = meaning.formations[0].expression;
          if (!meaning.reference || !nil || !absent || !other || !SameResult(tree, texts, *nil, *absent) ||
              !std::ranges::all_of(meaning.formations, [&](const auto& formation) {
                return formation.valid && formation.expression == formed;
              })) return;
          auto& syntax = plan.projections[id.value];
          const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[nil->value].expression);
          if (literal && std::holds_alternative<UndefinedLiteral>(*literal)) {
            syntax = ProjectOptional(tree, *other, *meaning.reference, formed, paths, private_reads, id);
            if (!syntax && !prefix && plan.projections[other->value])
              syntax = ComposeOptional(tree, *other, *meaning.reference, formed, paths, plan, private_reads, {}, id);
          }
          if (prefix) {
            if (syntax) {
              if (plan.expression_prefixes.empty()) plan.expression_prefixes.resize(count);
              plan.expression_prefixes[id.value] = prefix;
            }
          } else if (!syntax && StableReference(tree, *other) == meaning.reference && !SameResult(tree, texts, *nil, *other)) {
            syntax = NullishFallbackSyntax{formed.value_or(*other), *nil};
          }
        };
        project(meanings[id.value]);
        if (!plan.projections[id.value]) {
          auto predicate = conditional->condition;
          while (const auto* sequence = std::get_if<SequenceExpr>(&tree.expressions[predicate.value].expression))
            predicate = sequence->right;
          if (predicate != conditional->condition) {
            // Keep all leading comma operands while resolving the later
            // predicate's reference. Prepared values are still available
            // on each original path, even when the operation short-circuits.
            project(Interpret(tree, id, meanings, texts, &meanings[predicate.value]),
                NullishExpressionPrefix{conditional->condition, predicate});
          }
        }
      }
      if (parent[id.value] && !--pending[parent[id.value]->value]) queue[ready++] = *parent[id.value];
    }
    RequireTree(ready == count, TreeStructureError::kOwnership);
    // Choose outermost candidates in one top-down pass. A selected member and
    // its computed-key subtree remain independently printed, never absorbed.
    ready = 0;
    for (std::size_t i = 0; i < count; ++i) if (!parent[i]) queue[ready++] = {static_cast<std::uint32_t>(i)};
    for (std::size_t at = 0; at < ready; ++at) {
      const auto id = queue[at];
      if (!plan.expression_prefixes.empty() && plan.expression_prefixes[id.value]) {
        if (plan.omitted_by[id.value]) plan.expression_prefixes[id.value].reset();
        else plan.omitted_by[plan.expression_prefixes[id.value]->predicate.value] = id;
      }
      const auto selected = plan.omitted_by[id.value] ? plan.omitted_by[id.value] :
          plan.projections[id.value] ? std::optional{id} : std::nullopt;
      for (std::uint8_t child = 0; child < inputs[id.value].count; ++child) {
        const auto next = inputs[id.value].ids[child];
        if (selected && !plan.Retains(*selected, next)) plan.omitted_by[next.value] = selected;
        queue[ready++] = next;
      }
      if (plan.omitted_by[id.value]) plan.projections[id.value].reset();
    }
    // Activate prefix projections only for selected continuations. Publishing
    // a speculative prefix alone would call outside its original guard.
    for(std::size_t at=0;at<ready;++at) {
      const auto i=queue[at].value;if(!plan.projections[i])continue;
      if(const auto* composed=std::get_if<OptionalContinuationSyntax>(&*plan.projections[i])) {
        std::visit([&](const auto& prefix){plan.projections[composed->input.value]=prefix;},composed->prefix);
        // Remove, rather than extend, the private write. This preserves the
        // original live ranges even when later storage coloring merges slots.
        const auto continuation=std::get<ExprId>(composed->continuation);
        SubstituteBase(*plan.projections[continuation.value],composed->input);
        if(composed->formation)plan.omitted_by[composed->formation->value]=continuation;
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      if (!plan.projections[i]) continue;
      const ExprId owner{static_cast<std::uint32_t>(i)};
      const auto omit_redundant = [&](std::optional<ExprId> prefix) {
        // An installed continuation prefix may itself be anchored on the
        // sequence. Keep that anchor and the call/member it now projects.
        while (prefix) {
          const auto* sequence = std::get_if<SequenceExpr>(&tree.expressions[prefix->value].expression);
          if (!sequence) break;
          if (*prefix != owner) plan.omitted_by[prefix->value] = owner;
          plan.omitted_by[sequence->left.value] = owner;
          prefix = sequence->right;
        }
      };
      if (const auto* member = std::get_if<OptionalMemberSyntax>(&*plan.projections[i])) {
        const auto base = PostfixBase(tree,member->access);
        if (base != member->base) plan.omitted_by[base.value] = owner;
        omit_redundant(member->redundant_prefix);
      } else if (const auto* call = std::get_if<OptionalCallSyntax>(&*plan.projections[i])) {
        const auto base = call->prefix ? PostfixBase(tree,*call->access) :
            std::get<CallExpr>(tree.expressions[call->call.value].expression).callee;
        if (base != call->base) plan.omitted_by[base.value] = owner;
        omit_redundant(call->redundant_prefix);
      }
    }
    // Nullish abstract interpretation can prove an opaque arm unreachable.
    // Its entire syntax ownership still needs event ranges, including variadic
    // call/aggregate children. Each omitted node is queued once, not per root.
    ready = 0;
    for (std::size_t i = 0; i < count; ++i) {
      if (plan.omitted_by[i]) queue[ready++] = {static_cast<std::uint32_t>(i)};
    }
    for (std::size_t at = 0; at < ready; ++at) {
      const auto id = queue[at]; const auto root = *plan.omitted_by[id.value];
      const auto& expression = tree.expressions[id.value].expression;
      VisitExpressionChildren(tree, expression, [&](ExprId child) {
        if (plan.Retains(root, child) || plan.omitted_by[child.value]) return;
        plan.omitted_by[child.value] = root; plan.projections[child.value].reset(); queue[ready++] = child;
      });
      if (const auto* object = std::get_if<ObjectExpr>(&expression))
        for (std::uint32_t i = 0; i < object->properties.count; ++i) {
          plan.omitted_properties_by[object->properties.first + i] = root;
        }
    }
    if(statement_selection) {
      const auto total=tree.statements.size();
      std::pmr::vector<std::uint8_t> guarded{&scratch};
      for(const auto& expression:tree.expressions) {
        const auto* call=std::get_if<CallExpr>(&expression.expression);
        if(!call || call->reference!=CallReference::kGuardedMember)continue;
        const auto* callee=std::get_if<SymbolExpr>(&tree.expressions[call->callee.value].expression);
        RequireTree(callee && callee->symbol.value<tree.symbols.size(),TreeStructureError::kOwnership);
        if(guarded.empty())guarded.resize(tree.symbols.size());
        guarded[callee->symbol.value]=1;
      }
      std::pmr::vector<StatementMeaning> statements{&scratch}, assigned{&scratch};
      std::pmr::vector<std::optional<StmtId>> owners{&scratch};
      std::pmr::vector<std::uint32_t> waits{&scratch};
      std::pmr::vector<StmtId> order{&scratch};
      statements.resize(total);assigned.resize(total);owners.resize(total);waits.resize(total);order.resize(total);
      plan.statement_projections.resize(total);plan.statement_assignments.resize(total);plan.statement_continuations.resize(total);plan.statement_transfers.resize(total);plan.statement_forms.resize(total);plan.statement_omitted_by.resize(total);
      plan.statement_expressions_by.resize(count);plan.statement_properties_by.resize(tree.properties.size());
      ready=0;
      for(std::size_t i=0;i<total;++i) {
        const StmtId id{static_cast<std::uint32_t>(i)};
        StatementChildren(tree,id,[&](StmtId child) {
          RequireTree(child.value<total && !owners[child.value],TreeStructureError::kOwnership);
          owners[child.value]=id;++waits[i];
        });
        if(!waits[i]) order[ready++]=id;
      }
      for(std::size_t at=0;at<ready;++at) {
        const auto id=order[at];
        statements[id.value]=InterpretStatement(tree,id,meanings,texts,statements,StatementObservation::kDiscarded,plan,private_reads);
        assigned[id.value]=InterpretStatement(tree,id,meanings,texts,assigned,StatementObservation::kAssigned,plan,private_reads);
        if(std::holds_alternative<IfStmt>(tree.statements[id.value].statement)) {
          auto chosen=ChooseStatement(tree,statements[id.value],texts,paths,&plan,private_reads,id);
          if(!chosen)chosen=ChooseStatement(tree,assigned[id.value],texts,paths,&plan,private_reads,id);
          bool split_completion = false;
          if(!chosen && !guarded.empty()) {
            const auto& branch=std::get<IfStmt>(tree.statements[id.value].statement);
            const auto& condition=meanings[branch.condition.value];
            const auto* symbol=condition.reference?std::get_if<SymbolId>(&*condition.reference):nullptr;
            if(symbol && guarded[symbol->value] && condition.formations[0].expression) {
              const auto shared=ChooseStatementWithTail(tree,statements[id.value],texts,paths,
                  plan,private_reads,id,TailProjection::kGuardedCompletion);
              if(shared && GuardedAccess(tree,shared->choice.syntax)) {
                chosen=shared->choice;
                if (shared->completion) {
                  if (plan.guarded_call_completions.empty()) plan.guarded_call_completions.resize(total);
                  plan.guarded_call_completions[id.value] = shared->completion;
                  plan.statement_forms[id.value] = NullishStatementForm::kProgram;
                  split_completion = true;
                }
                if (shared->tail) {
                  if (plan.statement_tail_effects.empty()) plan.statement_tail_effects.resize(total);
                  plan.statement_tail_effects[id.value] = shared->tail;
                }
              }
            }
          }
          if(chosen) {
            plan.statement_projections[id.value]=chosen->syntax;plan.statement_continuations[id.value]=chosen->continuation;plan.statement_assignments[id.value]=chosen->assignment;
            if (split_completion) {
              // This statement has its own local activation scope. It cannot
              // be embedded as an operand of a different guard.
              statements[id.value] = assigned[id.value] = StatementMeaning{};
            } else {
              // A proved inner projection is an opaque value for its parent,
              // with all its own domains/effects retained by that projection.
              std::optional<SymbolId> destination;
              if(chosen->assignment)destination=std::get<SymbolTarget>(std::get<AssignmentExpr>(tree.expressions[chosen->assignment->value].expression).target).symbol;
              const StatementResult opaque{ProjectedStatement{id},{},true,destination,chosen->assignment};
              if(destination)assigned[id.value].opaque=opaque;
              else {statements[id.value].opaque=opaque;assigned[id.value].opaque=opaque;}
            }
          }
        }
        if(owners[id.value] && !--waits[owners[id.value]->value]) order[ready++]=*owners[id.value];
      }
      RequireTree(ready==total,TreeStructureError::kOwnership);
      PlanContinuations(tree,meanings,texts,paths,guarded,plan,private_reads);
      PlanForwardGuards(tree, meanings, texts, paths, order, owners, guarded, plan, private_reads);
      if (joined) {
        plan.joined_calls.resize(count);
        PlanJoinedInvocations(tree, statements, assigned, owners, order, waits, plan, private_reads);
      }
      std::pmr::vector<std::uint8_t> continuations{&scratch};
      std::pmr::vector<std::optional<StmtId>> prefixes{&scratch};
      continuations.resize(total);prefixes.resize(count);plan.statement_retained_by.resize(count);
      struct ActivateProjection {StmtId statement;};
      using Activation=std::variant<ActivateProjection,StmtId,NullishEffectId>;
      std::pmr::vector<Activation> pending{&scratch};pending.resize(total*2+plan.effects.size());
      // Reuse the retired scheduling column. Reserve loop bodies and
      // the ordered initializer prefix up to the last loop in each
      // block. Nested statements inherit ownership during activation.
      auto& loop_program = waits;
      ready=0;
      for(std::size_t i=0;i<total;++i) {
        if(!owners[i]) order[ready++]={static_cast<std::uint32_t>(i)};
        loop_program[i]=std::holds_alternative<LoopStmt>(tree.statements[i].statement);
      }
      const auto omit=[&](StmtId root,ExprId expression) {
        if(plan.Retains(NullishRoot{root},expression) || plan.statement_expressions_by[expression.value]) return;
        plan.statement_expressions_by[expression.value]=root;plan.projections[expression.value].reset();
        plan.omitted_by[expression.value].reset();
      };
      for(std::size_t at=0;at<ready;++at) {
        const auto id=order[at];
        if (!plan.statement_omitted_by[id.value] && !plan.statement_projections[id.value]) {
          if (const auto* branch = std::get_if<IfStmt>(&tree.statements[id.value].statement))
            SelectConditionalStore(tree, id, *branch, assigned[id.value], texts, plan, loop_program[id.value]);
        }
        const auto selected=plan.statement_omitted_by[id.value] ? plan.statement_omitted_by[id.value] :
          plan.statement_projections[id.value] ? std::optional{id} : std::nullopt;
        if(selected==id && plan.statement_projections[id.value]) {
          // Activate selected projections and retained normal-completion programs
          // together. Original ownership makes occurrences disjoint; raw
          // conditions remain live, nested projections keep their own guards,
          // and no subtree is rescanned per operand.
          std::size_t size=0;pending[size++]=ActivateProjection{id};
          const auto retain=[&](ExprId expression){plan.statement_retained_by[expression.value]=id;};
          const auto push=[&](Activation action) {
            RequireTree(size<pending.size(),TreeStructureError::kOwnership);pending[size++]=action;
          };
          while(size) {
            const auto action=pending[--size];
            if(const auto* effect=std::get_if<NullishEffectId>(&action)) {
              std::visit([&](const auto& part) {
                using T=std::decay_t<decltype(part)>;
                if constexpr(std::is_same_v<T,ExprId>)retain(part);
                else if constexpr(std::is_same_v<T,NullishExpressionEffect>)retain(part.expression);
                else if constexpr(std::is_same_v<T,StmtId>)push(part);
                else {push(part.second);push(part.first);}
              },plan.effects[effect->value]);
              continue;
            }
            if(const auto* statement=std::get_if<StmtId>(&action)) {
              if(plan.statement_projections[statement->value]) {
                if(plan.statement_assignments[statement->value])retain(*plan.statement_assignments[statement->value]);
                push(ActivateProjection{*statement});
              } else {
                VisitStatementExpressions(tree.statements[statement->value].statement,retain);
                StatementChildren(tree,*statement,[&](StmtId child){push(child);});
              }
              continue;
            }
            const auto current=std::get<ActivateProjection>(action).statement;
            RequireTree(!continuations[current.value],TreeStructureError::kOwnership);
            continuations[current.value]=1;
            auto& projection=*plan.statement_projections[current.value];
            if(plan.statement_continuations[current.value])retain(*plan.statement_continuations[current.value]);
            if (const auto transfer = plan.statement_transfers[current.value])
              VisitStatementExpressions(tree.statements[transfer->value].statement, retain);
            if (!plan.statement_tail_effects.empty() && plan.statement_tail_effects[current.value])
              push(*plan.statement_tail_effects[current.value]);
            if (!plan.guarded_call_completions.empty() && plan.guarded_call_completions[current.value]) {
              const auto& completion = *plan.guarded_call_completions[current.value];
              push(completion.skipped);
              push(completion.taken);
            }
            const auto activate=[&](const auto& part){using T=std::decay_t<decltype(part)>;
              if constexpr(std::is_same_v<T,OptionalMemberSyntax> || std::is_same_v<T,OptionalCallSyntax>) {
                retain(part.base);
                if (part.guarded_prefix) retain(*part.guarded_prefix);
                if constexpr(std::is_same_v<T,OptionalMemberSyntax>) retain(part.member);
                else {
                  retain(part.call);
                  if (part.prefix) retain(*part.prefix);
                  if (!plan.joined_optional_invocations.empty()) {
                    if (const auto joined_call = plan.joined_optional_invocations[part.call.value]) {
                      for (const auto member : std::span{plan.joined_optional_members}.subspan(
                          joined_call->first_member, joined_call->member_count)) {
                        retain(member);
                        omit(current, PostfixBase(tree, member));
                      }
                    }
                  }
                }
                if(part.effects)push(*part.effects);
              }
            };
            std::visit(activate,projection);
            if(const auto* composed=std::get_if<OptionalContinuationSyntax>(&projection)) {
              const auto next=std::get<StmtId>(composed->continuation);
              retain(composed->input);
              std::visit(activate,composed->prefix);
              std::visit([&](const auto& prefix){plan.projections[composed->input.value]=prefix;},composed->prefix);
              prefixes[composed->input.value]=id;
              SubstituteBase(*plan.statement_projections[next.value],composed->input);
              push(ActivateProjection{next});
            }
          }
        }
        if(plan.statement_omitted_by[id.value] && !continuations[id.value]) {
          plan.statement_projections[id.value].reset();plan.statement_assignments[id.value].reset();plan.statement_continuations[id.value].reset();plan.statement_transfers[id.value].reset();plan.statement_forms[id.value]=NullishStatementForm::kExpression;
          if (!plan.statement_tail_effects.empty()) plan.statement_tail_effects[id.value].reset();
          if (!plan.guarded_call_completions.empty()) plan.guarded_call_completions[id.value].reset();
        }
        if(selected) {
          const auto& node=tree.statements[id.value].statement;
          if(const auto* branch=std::get_if<IfStmt>(&node)) omit(*selected,branch->condition);
          else if(const auto* expression=std::get_if<ExpressionStmt>(&node)) omit(*selected,expression->expression);
          else if (plan.statement_transfers[selected->value] != id &&
              (std::holds_alternative<ReturnStmt>(node) || std::holds_alternative<ThrowStmt>(node)))
            VisitStatementExpressions(node, [&](ExprId expression) { omit(*selected, expression); });
        }
        const auto first = ready;
        auto end = first;
        StatementChildren(tree,id,[&](StmtId child) {
          if (selected) plan.statement_omitted_by[child.value]=selected;
          if (loop_program[child.value]) end = ready;
          order[ready++]=child;
        });
        if (loop_program[id.value]) end = ready;
        else if (!std::holds_alternative<BlockStmt>(tree.statements[id.value].statement)) continue;
        for (auto i = first; i < end; ++i) loop_program[order[i].value] = 1;
      }
      for(std::size_t i=0;i<total;++i) {
        if(!plan.statement_projections[i]) continue;
        const auto root=plan.statement_omitted_by[i].value_or(StmtId{static_cast<std::uint32_t>(i)});
        std::visit([&](const auto& projection) {
          using T=std::decay_t<decltype(projection)>;
          if constexpr(std::is_same_v<T,OptionalMemberSyntax>)
            omit(root,PostfixBase(tree,projection.access));
          else if constexpr(std::is_same_v<T,OptionalCallSyntax>) {
            if (std::holds_alternative<ExplicitReceiverCallExpr>(tree.expressions[projection.call.value].expression)) return;
            const auto base=projection.prefix ? PostfixBase(tree,*projection.access) :
              std::get<CallExpr>(tree.expressions[projection.call.value].expression).callee;
            omit(root,base);
          }
        },*plan.statement_projections[i]);
      }
      for(std::size_t i=0;i<count;++i) {
        if(!prefixes[i])continue;
        std::visit([&](const auto& projection){using T=std::decay_t<decltype(projection)>;
          if constexpr(std::is_same_v<T,OptionalMemberSyntax>)omit(*prefixes[i],PostfixBase(tree,projection.access));
          else if constexpr(std::is_same_v<T,OptionalCallSyntax>)omit(*prefixes[i],projection.prefix ?
              PostfixBase(tree,*projection.access) : std::get<CallExpr>(tree.expressions[projection.call.value].expression).callee);
        },*plan.projections[i]);
      }
      ready=0;for(std::size_t i=0;i<count;++i) {
        if(plan.statement_expressions_by[i]) queue[ready++]={static_cast<std::uint32_t>(i)};
      }
      for(std::size_t at=0;at<ready;++at) {
        const auto id=queue[at];const auto root=*plan.statement_expressions_by[id.value];
        const auto& expression=tree.expressions[id.value].expression;
        VisitExpressionChildren(tree,expression,[&](ExprId child) {
          if(plan.Retains(NullishRoot{root},child) || plan.statement_expressions_by[child.value]) return;
          omit(root,child);queue[ready++]=child;
        });
        if(const auto* object=std::get_if<ObjectExpr>(&expression)) for(std::uint32_t i=0;i<object->properties.count;++i) {
          plan.statement_properties_by[object->properties.first+i]=root;
          plan.omitted_properties_by[object->properties.first+i].reset();
        }
      }
    }
    // Publication proof for every removed private cell, after the final
    // projection ownership is known. Containment alone does not prove that
    // an argument/computed key no longer reads an erased assignment. Scan
    // all surviving reads once, sharing the guarded-callee obligation.
    std::pmr::vector<std::uint8_t> erased{&scratch}; bool any_erased = false;
    const auto erase = [&](SymbolId symbol) {
      if (!any_erased) { erased.resize(tree.symbols.size()); any_erased = true; }
      RequireTree(symbol.value < erased.size(), TreeStructureError::kOwnership);
      erased[symbol.value] = 1;
    };
    const auto mark = [&](const std::optional<NullishProjection>& projection) {
      if (!projection) return;
      if (const auto* composed=std::get_if<OptionalContinuationSyntax>(&*projection);
          composed && composed->formation) {
        const auto* assignment=std::get_if<AssignmentExpr>(&tree.expressions[composed->formation->value].expression);
        const auto* target=assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
        RequireTree(target && plan.Omission(*composed->formation), TreeStructureError::kOwnership);
        erase(target->symbol);
      }
      const auto access = GuardedAccess(tree, *projection);
      if (!access) return;
      const auto& node = std::get<CallExpr>(tree.expressions[access->value].expression);
      erase(std::get<SymbolExpr>(tree.expressions[node.callee.value].expression).symbol);
    };
    for (const auto& projection : plan.projections) { mark(projection); }
    for (const auto& projection : plan.statement_projections) { mark(projection); }
    if (any_erased) for (std::size_t i = 0; i < count; ++i) {
      std::optional<SymbolId> symbol;
      if (const auto* read=std::get_if<SymbolExpr>(&tree.expressions[i].expression))symbol=read->symbol;
      else if (const auto* update=std::get_if<UpdateExpr>(&tree.expressions[i].expression))symbol=update->symbol;
      if (!symbol || symbol->value >= erased.size() || !erased[symbol->value]) continue;
      RequireTree(plan.Omission(ExprId{static_cast<std::uint32_t>(i)}).has_value(), TreeStructureError::kOwnership);
    }
    return std::move(static_cast<NullishSyntax&>(plan));
  } catch (TreeStructureError error) { return error; }
}
std::size_t NullishSyntax::Storage() const {
  // Only the flat arenas survive planning. Temporary ownership indexes are gone.
  const auto bytes=[]<class T>(const std::vector<T>& values){return values.capacity()*sizeof(T);};
  return bytes(effects)+bytes(projections)+bytes(expression_prefixes)+bytes(omitted_by)+bytes(omitted_properties_by)+
      bytes(statement_projections)+bytes(statement_assignments)+bytes(statement_continuations)+bytes(statement_tail_effects)+bytes(statement_transfers)+bytes(statement_forms)+
      bytes(statement_omitted_by)+bytes(statement_expressions_by)+bytes(statement_retained_by)+bytes(statement_properties_by)+
      bytes(joined_calls)+bytes(joined_optional_invocations)+bytes(joined_optional_members)+bytes(guarded_call_completions);
}
bool NullishSyntax::Retains(ExprId root, ExprId child) const {
  return Retains(NullishRoot{root},child);
}
const NullishProjection& NullishSyntax::Projection(NullishRoot root) const {
  return std::visit([&](auto id)->const NullishProjection& {
    if constexpr(std::is_same_v<decltype(id),ExprId>) return *projections[id.value];
    else return *statement_projections[id.value];
  },root);
}
bool NullishSyntax::Retains(NullishRoot root, ExprId child) const {
  if (const auto* expression = std::get_if<ExprId>(&root);
      expression && !expression_prefixes.empty() && expression_prefixes[expression->value] &&
      expression_prefixes[expression->value]->first == child) return true;
  if (const auto* statement=std::get_if<StmtId>(&root); statement &&
      !statement_assignments.empty() && (statement_assignments[statement->value]==child ||
      (!statement_retained_by.empty() && statement_retained_by[child.value]==*statement))) return true;
  return std::visit([&](const auto& syntax) {
    using T = std::decay_t<decltype(syntax)>;
    if constexpr (std::is_same_v<T, OptionalMemberSyntax>)
      return syntax.member == child || syntax.base == child || syntax.guarded_prefix == child;
    else if constexpr (std::is_same_v<T, OptionalCallSyntax>)
      return syntax.call == child || syntax.prefix == child || syntax.base == child || syntax.guarded_prefix == child;
    else if constexpr(std::is_same_v<T,OptionalContinuationSyntax>) return syntax.continuation==NullishRoot{child} || syntax.base==child;
    else { static_assert(std::is_same_v<T, NullishFallbackSyntax>); return syntax.value == child || syntax.fallback == child; }
  }, Projection(root));
}
ExprId NullishSyntax::Base(const FunctionTree& tree, ExprId root) const {return Base(tree,NullishRoot{root});}
ExprId NullishSyntax::Base(const FunctionTree&, NullishRoot root) const {
  return std::visit([&](const auto& syntax) {
    using T = std::decay_t<decltype(syntax)>;
    if constexpr (std::is_same_v<T, OptionalMemberSyntax> || std::is_same_v<T, OptionalCallSyntax> || std::is_same_v<T,OptionalContinuationSyntax>) return syntax.base;
    else { static_assert(std::is_same_v<T, NullishFallbackSyntax>); return syntax.value; }
  }, Projection(root));
}
NullishForm NullishSyntax::Form(ExprId root) const {return Form(NullishRoot{root});}
NullishForm NullishSyntax::Form(NullishRoot root) const {
  return std::visit([](const auto& syntax) {
    using T = std::decay_t<decltype(syntax)>;
    if constexpr (std::is_same_v<T, OptionalMemberSyntax>) return NullishForm::kOptionalMember;
    else if constexpr (std::is_same_v<T, OptionalCallSyntax>) return NullishForm::kOptionalCall;
    else if constexpr(std::is_same_v<T,OptionalContinuationSyntax>) return syntax.form;
    else { static_assert(std::is_same_v<T, NullishFallbackSyntax>); return NullishForm::kFallback; }
  }, Projection(root));
}
std::optional<NullishRoot> NullishSyntax::Omission(ExprId id) const {
  if(!statement_expressions_by.empty() && statement_expressions_by[id.value]) return *statement_expressions_by[id.value];
  if(!omitted_by.empty() && omitted_by[id.value]) return *omitted_by[id.value];
  return {};
}
std::optional<NullishRoot> NullishSyntax::Omission(StmtId id) const {
  if(!statement_omitted_by.empty() && statement_omitted_by[id.value]) return *statement_omitted_by[id.value];
  return {};
}
std::optional<NullishRoot> NullishSyntax::Omission(PropertyId id) const {
  if(!statement_properties_by.empty() && statement_properties_by[id.value]) return *statement_properties_by[id.value];
  if(!omitted_properties_by.empty() && omitted_properties_by[id.value]) return *omitted_properties_by[id.value];
  return {};
}
}

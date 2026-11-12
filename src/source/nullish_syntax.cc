#include "nullish_syntax.h"
#include "statement_program.h"
#include "tree_checks.h"
#include "statement_children.h"
#include "expression_children.h"
#include <array>
#include <algorithm>
#include <type_traits>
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
enum class StatementObservation : std::uint8_t { kDiscarded, kAssigned };
struct StatementResult {
  std::optional<ExprId> expression;
  Formation formation;
  bool valid = false;
  std::optional<SymbolId> destination;
  std::optional<ExprId> assignment;
  std::optional<StatementTransfer> completion;
  std::optional<StmtId> transfer_statement;
};
struct StatementMeaning {
  std::optional<Reference> reference;
  std::array<StatementResult, kDomains> results;
};
bool DependsOnDomain(const StatementMeaning& meaning) {
  const auto& first=meaning.results[0];
  return std::any_of(meaning.results.begin()+1,meaning.results.end(),[&](const auto& result) {
    return result.expression!=first.expression || result.formation.expression!=first.formation.expression ||
      result.valid!=first.valid || result.formation.valid!=first.formation.valid ||
      result.destination!=first.destination || result.completion!=first.completion;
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
bool SameResult(const FunctionTree& tree, const std::vector<TextId>& texts, Result left, Result right) {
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
Meaning Interpret(const FunctionTree& tree, ExprId id, const std::vector<Meaning>& meanings, const std::vector<TextId>& texts) {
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
    if (binary->operation != analysis::BinaryOperator::kStrictEqual &&
        binary->operation != analysis::BinaryOperator::kStrictNotEqual) return result;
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
      const bool positive = binary->operation == analysis::BinaryOperator::kStrictEqual;
      result.truths[domain] = matches == positive ? Truth::kTrue : Truth::kFalse;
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
    const auto& condition = meanings[selection->condition.value];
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
      result.formations[domain] = Follow(condition.formations[domain], choose == Truth::kTrue ? yes.formations[domain] :
          choose == Truth::kFalse ? no.formations[domain] : Join(yes.formations[domain], no.formations[domain]));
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
StatementMeaning FollowStatements(StatementMeaning result,const StatementMeaning& next) {
  const bool follows=std::any_of(result.results.begin(),result.results.end(),[](const auto& value){return !value.completion;});
  const bool compatible=!result.reference || !next.reference || result.reference==next.reference;
  if(follows && !result.reference)result.reference=next.reference;
  for(std::size_t domain=0;domain<kDomains;++domain) {
    auto& current=result.results[domain];const auto& value=next.results[domain];
    if(current.completion)continue;
    // A terminating path never executes its syntactic successor. A normal
    // path must preserve every effect and subsequent reference observation.
    current.valid &= compatible && value.valid && !(current.expression &&
      (value.expression || value.formation.expression || value.formation.preceding_read ||
       (next.reference && DependsOnDomain(next))));
    current.formation=Follow(current.formation,value.formation);
    if(!current.expression) {
      current.expression=value.expression;current.destination=value.destination;current.assignment=value.assignment;
    }
    current.completion=value.completion;current.transfer_statement=value.transfer_statement;
  }
  return result;
}
StatementMeaning DecideStatements(const Meaning& condition,const StatementMeaning& yes,const StatementMeaning& no) {
  StatementMeaning result;
  if(!condition.predicate)return result;
  result.reference=condition.reference;
  if(!result.reference)result.reference=condition.truths[0]==Truth::kTrue ? yes.reference :
    condition.truths[0]==Truth::kFalse ? no.reference : yes.reference==no.reference ? yes.reference : std::nullopt;
  const auto compatible=[&](const StatementMeaning& value){return !value.reference || value.reference==result.reference;};
  for(std::size_t domain=0;domain<kDomains;++domain) {
    const auto truth=condition.truths[domain];const auto& a=yes.results[domain];const auto& b=no.results[domain];
    auto& value=result.results[domain];
    if(truth==Truth::kTrue){value=a;value.valid &= compatible(yes);}
    else if(truth==Truth::kFalse){value=b;value.valid &= compatible(no);}
    else {
      value=a;value.formation=Join(a.formation,b.formation);
      value.valid &= b.valid && compatible(yes) && compatible(no) && a.expression==b.expression &&
        a.destination==b.destination && a.completion==b.completion;
      if(!value.transfer_statement)value.transfer_statement=b.transfer_statement;
    }
    value.formation=Follow(condition.formations[domain],value.formation);
    value.valid &= a.valid && b.valid;
  }
  return result;
}
StatementMeaning InterpretStatement(const FunctionTree& tree, StmtId id,
    const std::vector<Meaning>& expressions, const std::vector<StatementMeaning>& statements,
    StatementObservation observation) {
  StatementMeaning result;
  const auto& node = tree.statements[id.value].statement;
  if (const auto* expression = std::get_if<ExpressionStmt>(&node)) {
    if (observation == StatementObservation::kAssigned) {
      const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[expression->expression.value].expression);
      const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
      if (target) {
        // Preserve the original declarative binding and one final store on
        // every domain. Property targets have observable reference evaluation
        // and cannot be moved across the guards by this proof.
        for (auto& value : result.results)
          value = {assignment->value, {}, true, target->symbol, expression->expression};
        return result;
      }
    }
    const auto& meaning = expressions[expression->expression.value];
    if (meaning.predicate) result.reference = meaning.reference;
    for (std::size_t domain=0; domain<kDomains; ++domain)
      result.results[domain] = {meaning.predicate ? std::nullopt : std::optional{expression->expression},
        meaning.predicate ? meaning.formations[domain] : Formation{}, true};
  } else if (const auto* block = std::get_if<BlockStmt>(&node)) {
    for(auto& value:result.results)value.valid=true;
    for(std::uint32_t i=0;i<block->child_count;++i)
      result=FollowStatements(std::move(result),statements[tree.children[block->first_child+i].value]);
  } else if (const auto* branch = std::get_if<IfStmt>(&node)) {
    StatementMeaning empty;for(auto& value:empty.results)value.valid=true;
    result=DecideStatements(expressions[branch->condition.value],statements[branch->consequent.value],
      branch->alternate ? statements[branch->alternate->value] : empty);
  }
  // Declarations, abrupt completions, loops, handlers, debugger and gaps have
  // no discarded-expression summary; their verified original syntax remains.
  return result;
}
std::optional<NullishProjection> ProjectOptional(const FunctionTree& tree, ExprId result,
    const Reference& reference, std::optional<ExprId> formed, const std::vector<PostfixPath>& paths) {
  const auto& expression=tree.expressions[result.value].expression;
  const auto& path=paths[result.value];
  if (!path.access || path.reference != std::optional{reference}) return {};
  auto base=formed.value_or(PostfixBase(tree,*path.access));
  // `o.m?.(...)`: when the optional access is a guarded member call, the
  // guarded value is exactly its callee snapshot formed by `($v = o.m)`.
  // Every native form (call, later member or call links) keeps the member
  // Reference (receiver o) as the base and never materializes $v; any other
  // read of $v refuses after planning.
  if (const auto* access=std::get_if<CallExpr>(&tree.expressions[path.access->value].expression);
      access && access->reference == CallReference::kGuardedMember) {
    if (!formed) return {};
    const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[formed->value].expression);
    const auto* target = assignment ? std::get_if<SymbolTarget>(&assignment->target) : nullptr;
    const auto* callee = std::get_if<SymbolExpr>(&tree.expressions[access->callee.value].expression);
    if (!target || !callee || target->symbol != callee->symbol ||
        !std::holds_alternative<MemberExpr>(tree.expressions[assignment->value.value].expression)) return {};
    base = assignment->value;
  }
  if (std::holds_alternative<MemberExpr>(expression)) return OptionalMemberSyntax{result,base,*path.access};
  if (const auto* call=std::get_if<CallExpr>(&expression))
    return OptionalCallSyntax{result,base,result==*path.access ? std::nullopt : std::optional{call->callee},
      result==*path.access ? std::nullopt : path.access};
  return {};
}
struct StatementChoice {
  NullishProjection syntax;
  std::optional<ExprId> assignment;
  std::optional<StmtId> transfer;
};
std::optional<StatementChoice> ChooseStatement(const FunctionTree& tree,const StatementMeaning& meaning,
    const std::vector<PostfixPath>& paths) {
  if(!meaning.reference)return {};
  const auto& nil=meaning.results[static_cast<std::size_t>(NullishDomain::kNull)];
  const auto& absent=meaning.results[static_cast<std::size_t>(NullishDomain::kUndefined)];
  const auto& other=meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
  if(!other.expression)return {};
  std::optional<StmtId> transfer;
  for(const auto& value:meaning.results) {
    if(!value.valid || !value.formation.valid || value.formation.expression!=nil.formation.expression ||
       value.completion!=nil.completion)return {};
    if(!transfer)transfer=value.transfer_statement;
  }
  std::optional<ExprId> assignment;
  if(nil.expression || absent.expression) {
    if(!other.destination || !other.assignment)return {};
    for(const auto* value:{&nil,&absent}) {
      if(value->destination!=other.destination || !value->expression)return {};
      const auto* literal=std::get_if<TreeLiteral>(&tree.expressions[value->expression->value].expression);
      if(!literal || !std::holds_alternative<UndefinedLiteral>(*literal))return {};
    }
    assignment=other.assignment;
  }
  const auto syntax=ProjectOptional(tree,*other.expression,*meaning.reference,nil.formation.expression,paths);
  if(!syntax)return {};
  return StatementChoice{*syntax,assignment,transfer};
}
void PlanContinuations(const FunctionTree& tree,const std::vector<Meaning>& expressions,
    const std::vector<PostfixPath>& paths,NullishSyntax& plan,TreeCheckBudget& budget) {
  bool guarded=false,loop=false;
  for(const auto& expression:tree.expressions) {
    budget.Step();const auto* call=std::get_if<CallExpr>(&expression.expression);
    guarded |= call && call->reference==CallReference::kGuardedMember;
  }
  for(const auto& statement:tree.statements) {
    budget.Step();loop |= std::holds_alternative<LoopStmt>(statement.statement) ||
      std::holds_alternative<ForInStmt>(statement.statement) || std::holds_alternative<ForOfStmt>(statement.statement);
  }
  if(!guarded || !loop)return;
  const auto program=BuildStatementProgram(tree,budget);const auto count=program.nodes.size();
  std::vector<StatementMeaning> discarded,assigned;
  std::vector<std::uint32_t> first,last;
  std::vector<std::optional<StmtId>> owners;std::vector<StatementProgramId> pending;
  budget.Array(discarded,count);budget.Array(assigned,count);budget.Array(first,count);budget.Array(last,count);
  budget.Array(owners,count);budget.Array(pending,2*count);
  const std::vector<StatementMeaning> empty;
  const auto successor=[&](const StatementSuccessor& next,const std::vector<StatementMeaning>& meanings) {
    if(const auto* node=std::get_if<StatementProgramId>(&next))return meanings[node->value];
    StatementMeaning result;
    if(const auto* transfer=std::get_if<StatementTransfer>(&next))
      for(auto& value:result.results){value.valid=true;value.completion=*transfer;}
    return result;
  };
  for(const auto id:program.postorder) {
    budget.Step();const auto& node=program.nodes[id.value];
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
          for(auto& outcome:value.results)outcome.transfer_statement=node.statement;
          break;
        case StatementProgramKind::kExpression:
          value=FollowStatements(InterpretStatement(tree,*node.statement,expressions,empty,observation),
            successor(node.successors[0],meanings));break;
        case StatementProgramKind::kDecision:
          value=DecideStatements(expressions[std::get<IfStmt>(tree.statements[node.statement->value].statement).condition.value],
            successor(node.successors[0],meanings),successor(node.successors[1],meanings));break;
      }
    }
  }
  for(auto at=program.postorder.size();at-->0;) {
    budget.Step();const auto id=program.postorder[at];const auto& node=program.nodes[id.value];
    if(node.kind!=StatementProgramKind::kDecision || owners[id.value])continue;
    const auto& domain=program.dominators.nodes[id.value];
    // The root must dominate every covered occurrence, including shared
    // continuations. Euler extrema summarize the entire forward footprint;
    // an alternative incoming arm cannot lose its effects through this plan.
    if(!domain.begin || first[id.value]<domain.begin || last[id.value]>=domain.end)continue;
    auto chosen=ChooseStatement(tree,discarded[id.value],paths);
    if(!chosen)chosen=ChooseStatement(tree,assigned[id.value],paths);
    if(!chosen)continue;
    const auto root=*node.statement;plan.statement_projections[root.value]=chosen->syntax;
    plan.statement_assignments[root.value]=chosen->assignment;plan.statement_transfers[root.value]=chosen->transfer;
    plan.statement_forms[root.value]=NullishStatementForm::kProgram;
    std::size_t size=0;pending[size++]=id;
    while(size) {
      budget.Step();const auto current=pending[--size];if(owners[current.value])continue;owners[current.value]=root;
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
    const FunctionTree& tree, analysis::SemanticBudget limit) {
  try {
    TreeCheckBudget budget(limit); const auto count = tree.expressions.size();
    NullishSyntax plan; std::vector<Meaning> meanings; std::vector<Inputs> inputs;
    std::vector<PostfixPath> paths;
    bool selection = false, binding = false, nullish = false;
    for (const auto& node : tree.expressions) {
      budget.Step(); selection |= std::holds_alternative<ConditionalExpr>(node.expression);
      binding |= std::holds_alternative<SymbolExpr>(node.expression) || std::holds_alternative<ThisExpr>(node.expression);
      if (const auto* literal = std::get_if<TreeLiteral>(&node.expression))
        nullish |= std::holds_alternative<NullLiteral>(*literal) || std::holds_alternative<UndefinedLiteral>(*literal);
    }
    bool statement_selection=false;
    for(const auto& node:tree.statements) {budget.Step();statement_selection |= std::holds_alternative<IfStmt>(node.statement);}
    if ((!selection && !statement_selection) || !binding || !nullish) { plan.work = budget.Work(); return plan; }
    // Intern UTF-16 values once. Repeated selection joins compare strong IDs,
    // not long shared strings per expression or a literal-pool layout premise.
    std::vector<TextId> texts, ordered;
    budget.Array(texts, tree.texts.size()); budget.Array(ordered, tree.texts.size());
    for (std::size_t i = 0; i < ordered.size(); ++i) ordered[i] = {static_cast<std::uint32_t>(i)};
    std::sort(ordered.begin(), ordered.end(), [&](TextId left, TextId right) {
      const auto& a = tree.texts[left.value]; const auto& b = tree.texts[right.value];
      budget.Step(std::min(a.size(), b.size()) + 1); return a < b;
    });
    std::optional<TextId> canonical;
    for (const auto id : ordered) {
      budget.Step();
      if (canonical) budget.Step(std::min(tree.texts[canonical->value].size(), tree.texts[id.value].size()));
      if (!canonical || tree.texts[canonical->value] != tree.texts[id.value]) canonical = id;
      texts[id.value] = *canonical;
    }
    std::vector<std::optional<ExprId>> parent; std::vector<std::uint8_t> pending;
    std::vector<ExprId> queue;
    budget.Array(plan.projections, count); budget.Array(plan.omitted_by, count);
    budget.Array(plan.omitted_properties_by, tree.properties.size());
    budget.Array(meanings, count); budget.Array(inputs, count); budget.Array(parent, count);
    budget.Array(paths, count);
    budget.Array(pending, count); budget.Array(queue, count);
    std::size_t ready = 0;
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); inputs[i] = Children(tree.expressions[i].expression); pending[i] = inputs[i].count;
      for (std::uint8_t child = 0; child < inputs[i].count; ++child) {
        const auto id = inputs[i].ids[child]; budget.Step();
        RequireTree(id.value < count && !parent[id.value], TreeStructureError::kOwnership);
        parent[id.value] = ExprId{static_cast<std::uint32_t>(i)};
      }
      if (!pending[i]) queue[ready++] = {static_cast<std::uint32_t>(i)};
    }
    for (std::size_t at = 0; at < ready; ++at) {
      const auto id = queue[at]; budget.Step(); meanings[id.value] = Interpret(tree, id, meanings, texts);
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
      const auto& meaning = meanings[id.value];
      const auto nil = meaning.results[static_cast<std::size_t>(NullishDomain::kNull)];
      const auto absent = meaning.results[static_cast<std::size_t>(NullishDomain::kUndefined)];
      const auto other = meaning.results[static_cast<std::size_t>(NullishDomain::kOther)];
      bool ordered = true;
      const auto formed = meaning.formations[0].expression;
      for (const auto& formation : meaning.formations)
        ordered &= formation.valid && formation.expression == formed;
      if (std::holds_alternative<ConditionalExpr>(tree.expressions[id.value].expression) &&
          ordered && meaning.reference && nil && absent && other && SameResult(tree, texts, *nil, *absent)) {
        const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[nil->value].expression);
        if (literal && std::holds_alternative<UndefinedLiteral>(*literal))
          plan.projections[id.value] = ProjectOptional(tree,*other,*meaning.reference,formed,paths);
        if (!plan.projections[id.value] && StableReference(tree, *other) == meaning.reference && !SameResult(tree, texts, *nil, *other))
          plan.projections[id.value] = NullishFallbackSyntax{formed.value_or(*other), *nil};
      }
      if (parent[id.value] && !--pending[parent[id.value]->value]) queue[ready++] = *parent[id.value];
    }
    RequireTree(ready == count, TreeStructureError::kOwnership);
    // Choose outermost candidates in one top-down pass. A selected member and
    // its computed-key subtree remain independently printed, never absorbed.
    ready = 0;
    for (std::size_t i = 0; i < count; ++i) if (!parent[i]) queue[ready++] = {static_cast<std::uint32_t>(i)};
    for (std::size_t at = 0; at < ready; ++at) {
      budget.Step(); const auto id = queue[at];
      const auto selected = plan.omitted_by[id.value] ? plan.omitted_by[id.value] :
          plan.projections[id.value] ? std::optional{id} : std::nullopt;
      for (std::uint8_t child = 0; child < inputs[id.value].count; ++child) {
        budget.Step(); const auto next = inputs[id.value].ids[child];
        if (selected && !plan.Retains(*selected, next)) plan.omitted_by[next.value] = selected;
        queue[ready++] = next;
      }
      if (plan.omitted_by[id.value]) plan.projections[id.value].reset();
    }
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); if (!plan.projections[i]) continue;
      if (const auto* member = std::get_if<OptionalMemberSyntax>(&*plan.projections[i])) {
        const auto base = PostfixBase(tree,member->access);
        if (base != member->base) plan.omitted_by[base.value] = ExprId{static_cast<std::uint32_t>(i)};
      } else if (const auto* call = std::get_if<OptionalCallSyntax>(&*plan.projections[i])) {
        const auto base = call->prefix ? PostfixBase(tree,*call->access) :
            std::get<CallExpr>(tree.expressions[call->call.value].expression).callee;
        if (base != call->base) plan.omitted_by[base.value] = ExprId{static_cast<std::uint32_t>(i)};
      }
    }
    // Nullish abstract interpretation can prove an opaque arm unreachable.
    // Its entire syntax ownership still needs event ranges, including variadic
    // call/aggregate children. Each omitted node is queued once, not per root.
    ready = 0;
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); if (plan.omitted_by[i]) queue[ready++] = {static_cast<std::uint32_t>(i)};
    }
    for (std::size_t at = 0; at < ready; ++at) {
      budget.Step(); const auto id = queue[at]; const auto root = *plan.omitted_by[id.value];
      const auto& expression = tree.expressions[id.value].expression;
      VisitExpressionChildren(tree, expression, [&](ExprId child) {
        budget.Step();
        if (plan.Retains(root, child) || plan.omitted_by[child.value]) return;
        plan.omitted_by[child.value] = root; plan.projections[child.value].reset(); queue[ready++] = child;
      });
      if (const auto* object = std::get_if<ObjectExpr>(&expression))
        for (std::uint32_t i = 0; i < object->properties.count; ++i) {
          budget.Step(); plan.omitted_properties_by[object->properties.first + i] = root;
        }
    }
    if(statement_selection) {
      const auto total=tree.statements.size();
      std::vector<StatementMeaning> statements, assigned;
      std::vector<std::optional<StmtId>> owners;
      std::vector<std::uint32_t> waits;
      std::vector<StmtId> order;
      budget.Array(statements,total);budget.Array(assigned,total);budget.Array(owners,total);budget.Array(waits,total);budget.Array(order,total);
      budget.Array(plan.statement_projections,total);budget.Array(plan.statement_assignments,total);budget.Array(plan.statement_transfers,total);budget.Array(plan.statement_forms,total);budget.Array(plan.statement_omitted_by,total);
      budget.Array(plan.statement_expressions_by,count);budget.Array(plan.statement_properties_by,tree.properties.size());
      ready=0;
      for(std::size_t i=0;i<total;++i) {
        budget.Step();const StmtId id{static_cast<std::uint32_t>(i)};
        StatementChildren(tree,id,[&](StmtId child) {
          budget.Step();RequireTree(child.value<total && !owners[child.value],TreeStructureError::kOwnership);
          owners[child.value]=id;++waits[i];
        });
        if(!waits[i]) order[ready++]=id;
      }
      for(std::size_t at=0;at<ready;++at) {
        budget.Step();const auto id=order[at];
        statements[id.value]=InterpretStatement(tree,id,meanings,statements,StatementObservation::kDiscarded);
        assigned[id.value]=InterpretStatement(tree,id,meanings,assigned,StatementObservation::kAssigned);
        if(const auto* block=std::get_if<BlockStmt>(&tree.statements[id.value].statement)) budget.Step(2 * std::uint64_t{block->child_count});
        if(std::holds_alternative<IfStmt>(tree.statements[id.value].statement)) {
          auto chosen=ChooseStatement(tree,statements[id.value],paths);
          if(!chosen)chosen=ChooseStatement(tree,assigned[id.value],paths);
          if(chosen){plan.statement_projections[id.value]=chosen->syntax;plan.statement_assignments[id.value]=chosen->assignment;}
        }
        if(owners[id.value] && !--waits[owners[id.value]->value]) order[ready++]=*owners[id.value];
      }
      RequireTree(ready==total,TreeStructureError::kOwnership);
      PlanContinuations(tree,meanings,paths,plan,budget);
      ready=0;for(std::size_t i=0;i<total;++i) if(!owners[i]) order[ready++]={static_cast<std::uint32_t>(i)};
      const auto omit=[&](StmtId root,ExprId expression) {
        if(plan.Retains(NullishRoot{root},expression) || plan.statement_expressions_by[expression.value]) return;
        plan.statement_expressions_by[expression.value]=root;plan.projections[expression.value].reset();
        plan.omitted_by[expression.value].reset();
      };
      for(std::size_t at=0;at<ready;++at) {
        budget.Step();const auto id=order[at];
        const auto selected=plan.statement_omitted_by[id.value] ? plan.statement_omitted_by[id.value] :
          plan.statement_projections[id.value] ? std::optional{id} : std::nullopt;
        if(plan.statement_omitted_by[id.value]) {
          plan.statement_projections[id.value].reset();plan.statement_assignments[id.value].reset();plan.statement_transfers[id.value].reset();plan.statement_forms[id.value]=NullishStatementForm::kExpression;
        }
        if(selected) {
          const auto& node=tree.statements[id.value].statement;
          if(const auto* branch=std::get_if<IfStmt>(&node)) omit(*selected,branch->condition);
          else if(const auto* expression=std::get_if<ExpressionStmt>(&node)) omit(*selected,expression->expression);
        }
        StatementChildren(tree,id,[&](StmtId child) {
          budget.Step();if(selected) plan.statement_omitted_by[child.value]=selected;order[ready++]=child;
        });
      }
      for(std::size_t i=0;i<total;++i) {
        budget.Step();if(!plan.statement_projections[i]) continue;
        const StmtId root{static_cast<std::uint32_t>(i)};
        std::visit([&](const auto& projection) {
          using T=std::decay_t<decltype(projection)>;
          if constexpr(std::is_same_v<T,OptionalMemberSyntax>)
            omit(root,PostfixBase(tree,projection.access));
          else if constexpr(std::is_same_v<T,OptionalCallSyntax>) {
            const auto base=projection.prefix ? PostfixBase(tree,*projection.access) :
              std::get<CallExpr>(tree.expressions[projection.call.value].expression).callee;
            omit(root,base);
          }
        },*plan.statement_projections[i]);
      }
      ready=0;for(std::size_t i=0;i<count;++i) {
        budget.Step();if(plan.statement_expressions_by[i]) queue[ready++]={static_cast<std::uint32_t>(i)};
      }
      for(std::size_t at=0;at<ready;++at) {
        budget.Step();const auto id=queue[at];const auto root=*plan.statement_expressions_by[id.value];
        const auto& expression=tree.expressions[id.value].expression;
        VisitExpressionChildren(tree,expression,[&](ExprId child) {
          budget.Step();if(plan.Retains(NullishRoot{root},child) || plan.statement_expressions_by[child.value]) return;
          omit(root,child);queue[ready++]=child;
        });
        if(const auto* object=std::get_if<ObjectExpr>(&expression)) for(std::uint32_t i=0;i<object->properties.count;++i) {
          budget.Step();plan.statement_properties_by[object->properties.first+i]=root;
          plan.omitted_properties_by[object->properties.first+i].reset();
        }
      }
    }
    // A guarded member call never materializes its callee snapshot. Every
    // read of that symbol must belong to the omitted guard/callee syntax.
    std::vector<std::uint8_t> guarded; bool any_guarded = false;
    const auto mark = [&](const std::optional<NullishProjection>& projection) {
      const auto* call = projection ? std::get_if<OptionalCallSyntax>(&*projection) : nullptr;
      if (!call) return;
      const auto& node = std::get<CallExpr>(tree.expressions[call->call.value].expression);
      if (node.reference != CallReference::kGuardedMember) return;
      if (!any_guarded) { budget.Array(guarded, tree.symbols.size()); any_guarded = true; }
      const auto symbol = std::get<SymbolExpr>(tree.expressions[node.callee.value].expression).symbol;
      RequireTree(symbol.value < guarded.size(), TreeStructureError::kOwnership); guarded[symbol.value] = 1;
    };
    for (const auto& projection : plan.projections) { budget.Step(); mark(projection); }
    for (const auto& projection : plan.statement_projections) { budget.Step(); mark(projection); }
    if (any_guarded) for (std::size_t i = 0; i < count; ++i) {
      budget.Step();
      const auto* read = std::get_if<SymbolExpr>(&tree.expressions[i].expression);
      if (!read || read->symbol.value >= guarded.size() || !guarded[read->symbol.value]) continue;
      RequireTree(plan.omitted_by[i].has_value() ||
          (!plan.statement_expressions_by.empty() && plan.statement_expressions_by[i].has_value()),
          TreeStructureError::kOwnership);
    }
    plan.allocated_bytes = budget.Bytes(); plan.work = budget.Work(); return plan;
  } catch (TreeStructureError error) { return error; }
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
  if (const auto* statement=std::get_if<StmtId>(&root); statement &&
      !statement_assignments.empty() && statement_assignments[statement->value]==child) return true;
  return std::visit([&](const auto& syntax) {
    using T = std::decay_t<decltype(syntax)>;
    if constexpr (std::is_same_v<T, OptionalMemberSyntax>) return syntax.member == child || syntax.base == child;
    else if constexpr (std::is_same_v<T, OptionalCallSyntax>) return syntax.call == child || syntax.prefix == child || syntax.base == child;
    else { static_assert(std::is_same_v<T, NullishFallbackSyntax>); return syntax.value == child || syntax.fallback == child; }
  }, Projection(root));
}
ExprId NullishSyntax::Base(const FunctionTree& tree, ExprId root) const {return Base(tree,NullishRoot{root});}
ExprId NullishSyntax::Base(const FunctionTree&, NullishRoot root) const {
  return std::visit([&](const auto& syntax) {
    using T = std::decay_t<decltype(syntax)>;
    if constexpr (std::is_same_v<T, OptionalMemberSyntax> || std::is_same_v<T, OptionalCallSyntax>) return syntax.base;
    else { static_assert(std::is_same_v<T, NullishFallbackSyntax>); return syntax.value; }
  }, Projection(root));
}
NullishForm NullishSyntax::Form(ExprId root) const {return Form(NullishRoot{root});}
NullishForm NullishSyntax::Form(NullishRoot root) const {
  return std::visit([](const auto& syntax) {
    using T = std::decay_t<decltype(syntax)>;
    if constexpr (std::is_same_v<T, OptionalMemberSyntax>) return NullishForm::kOptionalMember;
    else if constexpr (std::is_same_v<T, OptionalCallSyntax>) return NullishForm::kOptionalCall;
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

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_reads.h"
#include "lexical_super.h"
#include "member_update.h"
#include "tree_scope_rows.h"
#include "bigint_literal.h"
#include "regexp_literal.h"
#include "template_literal.h"
#include "template_tree.h"
#include "native_arguments.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "../analysis/register_value_rule.h"
#include "abcd/source/scalar_expression.h"
#include "class_inner_scope.h"
#include "class_tree.h"
#include "parameter_expression_tree.h"
#include "sendable_class.h"
#include "parameter_syntax.h"
#include "tree_checks.h"
#include "concurrent_async.h"
#include "tree_globals.h"
#include "switch_syntax.h"

namespace abcd::source {
namespace {
using Error = TreeStructureError;
using SyntaxNode = std::variant<ExprId, StmtId>;
enum class ArrayRole : std::uint8_t { kUnowned, kElement, kArgumentCarrier };
struct SyntaxFrame {
  SyntaxNode node;
  ScopeId scope;
  std::size_t next_child = 0;
  bool entered = false;
  std::optional<StmtId> loop;
  std::optional<SymbolId> catch_parameter;
  std::optional<StmtId> breakable;
  bool prototype = false;
  bool module_tail = false;
  bool inside_async_iteration = false;
  std::uint32_t elisions = 0;
  bool seed_getter = false;
};
bool ValidUnary(TreeUnary operation) {
  switch (operation) {
    case TreeUnary::kNot: case TreeUnary::kNegate: case TreeUnary::kBitNot:
    case TreeUnary::kPlus: case TreeUnary::kTypeof: case TreeUnary::kSavedPropertyKey: case TreeUnary::kClassKey: return true;
  }
  return false;
}
bool ValidBinary(analysis::BinaryOperator operation) {
  using B = analysis::BinaryOperator;
  switch (operation) {
    case B::kAdd: case B::kSubtract: case B::kMultiply: case B::kDivide:
    case B::kRemainder: case B::kExponent: case B::kEqual: case B::kNotEqual:
    case B::kLess: case B::kLessEqual: case B::kGreater: case B::kGreaterEqual:
    case B::kShiftLeft: case B::kShiftRightUnsigned: case B::kShiftRightSigned:
    case B::kBitAnd: case B::kBitOr: case B::kBitXor: case B::kStrictEqual:
    case B::kStrictNotEqual: case B::kInstanceOf: case B::kIn: return true;
  }
  return false;
}
void CheckCallable(const FunctionTree& tree) {
  if (tree.sendable) {
    const bool form = tree.sendable->literal
        ? (tree.callable == CallableKind::kBaseConstructor || tree.callable == CallableKind::kDerivedConstructor)
        : ((tree.callable == CallableKind::kFunction || tree.callable == CallableKind::kAsyncFunction) &&
            tree.captures.empty() &&
            (!tree.self || tree.self_form != SelfForm::kCreationBinding) &&
            tree.module_domain == analysis::ModuleDomain::kSendable);
    RequireTree(form && tree.sendable->method == tree.method && !tree.concurrent &&
        tree.strictness == Strictness::kStrict && !tree.ImplicitConstructor() &&
        SendableOutput(tree.identity.contract) == SendableOutputPolicy::kArkDirectiveV1, Error::kUnsupportedSyntax);
    if (!tree.sendable->literal) for (const auto& alias : tree.modules) {
      // Only the module entry declares storage. ModuleAliasTree verifies
      // writes, and ModuleDestination excludes mutable imports.
      RequireTree(!alias.local && (alias.access == ModuleAccess::kReadOnly ||
          alias.access == ModuleAccess::kMutable), Error::kUnsupportedSyntax);
    }
    if (!tree.sendable->literal && !tree.self) {
      RequireTree(tree.inferred_name && tree.inferred_name->value < tree.names.size(), Error::kUnsupportedSyntax);
      const auto& name = tree.names[tree.inferred_name->value];
      if (!name.empty()) {
        // A native name avoids a SetFunctionName operation on the shared
        // object. Publication checks its added scope over the whole family.
        RequireTree(IsSourceIdentifier(std::u16string_view{name}) && name != u"eval" && name != u"arguments",
            Error::kUnsupportedSyntax);
        for (const auto& node : tree.expressions) {
          const auto& expression = node.expression;
          // A realm read is resolved at publication. ClassNames checks its
          // destination spelling against the native self scope, including
          // nested closures, before TreePrinter can emit the Sendable name.
          RequireTree(!std::holds_alternative<SymbolConstructorExpr>(expression) &&
              !HostOperationOf(expression), Error::kUnsupportedSyntax);
        }
      }
    }
  }
  if(tree.concurrent)RequireTree(tree.concurrent->Identity()==tree.identity&&tree.concurrent->Method()==tree.method&&
      tree.concurrent->Revision()==tree.value_revision&&tree.concurrent->CfgRevision()==tree.cfg_revision&&
      IsConcurrentCallable(tree.callable) && tree.concurrent->Callable()==tree.callable &&
      (!IsMethodCallable(tree.callable) || tree.home_object==HomeObjectBinding::kClass) &&
      IsAsyncCallable(tree.callable)==(tree.concurrent->Async()!=nullptr)&&tree.strictness==Strictness::kStrict&&
      ConcurrentOutput(tree.identity.contract)==ConcurrentOutputPolicy::kArkDirectiveV1,Error::kUnsupportedSyntax);
  switch (tree.constructor_form) {
    case ConstructorForm::kExplicit: break;
    case ConstructorForm::kImplicit:
      RequireTree(tree.callable == CallableKind::kDerivedConstructor, Error::kUnsupportedSyntax); break;
    default: throw Error::kUnsupportedSyntax;
  }
  switch (tree.parameter_form) {
    case ParameterForm::kFrameFormals: break;
    case ParameterForm::kInvocationRest:
      RequireTree(tree.callable == CallableKind::kDerivedConstructor && !tree.ImplicitConstructor() &&
          tree.strictness == Strictness::kStrict && tree.parameters.size() == 1 &&
          tree.parameters.front().rest && !tree.parameters.front().initializer,
          Error::kUnsupportedSyntax);
      break;
    default: throw Error::kUnsupportedSyntax;
  }
  RequireTree(tree.strictness == Strictness::kStrict || tree.strictness == Strictness::kSloppy,
              Error::kUnsupportedSyntax);
  RequireTree(!tree.repeated_receiver_frame || (tree.callable == CallableKind::kMethod &&
      tree.identity.contract == SourceContract::kLanguageSourceV10 && !tree.concurrent &&
      tree.module_domain == analysis::ModuleDomain::kOrdinary), Error::kUnsupportedSyntax);
  RequireTree(!tree.approximate_rest_close || tree.identity.contract == SourceContract::kLanguageSourceV10,
              Error::kUnsupportedSyntax);
  if (tree.concurrent)
    RequireTree(tree.approximate_async_prelude ==
        (tree.concurrent->Async() && tree.concurrent->Async()->approximate_prelude), Error::kOwnership);
  RequireTree(tree.assumed_parent_reads.empty() || (!tree.concurrent &&
      tree.identity.contract == SourceContract::kLanguageSourceV10), Error::kUnsupportedSyntax);
  RequireTree(!tree.approximate_import_branch || (tree.identity.contract == SourceContract::kLanguageSourceV10 &&
      !tree.concurrent && tree.module_domain == analysis::ModuleDomain::kOrdinary), Error::kUnsupportedSyntax);
  RequireTree(!tree.approximate_resume || (IsAsyncCallable(tree.callable) && !tree.concurrent &&
      tree.identity.contract == SourceContract::kLanguageSourceV10), Error::kUnsupportedSyntax);
  RequireTree(!tree.approximate_async_prelude || (IsAsyncCallable(tree.callable) &&
      tree.identity.contract == SourceContract::kLanguageSourceV10), Error::kUnsupportedSyntax);
  RequireTree(!tree.ark_async_generator_return || tree.callable == CallableKind::kAsyncGenerator,
      Error::kUnsupportedSyntax);
  RequireTree(!tree.generator_invocation_end || IsGeneratorCallable(tree.callable) || (tree.callable == CallableKind::kMethod &&
      tree.strictness == Strictness::kStrict && tree.home_object == HomeObjectBinding::kClass &&
      tree.invocation == InvocationForm::kDeclared && !tree.self), Error::kUnsupportedSyntax);
  switch (tree.callable) {
    case CallableKind::kFunction: case CallableKind::kMethod:
    case CallableKind::kArrow: case CallableKind::kBaseConstructor:
    case CallableKind::kDerivedConstructor: case CallableKind::kAsyncFunction:
    case CallableKind::kAsyncMethod: case CallableKind::kAsyncArrow: case CallableKind::kGenerator:
    case CallableKind::kGeneratorMethod: case CallableKind::kAsyncGenerator: return;
  }
  throw Error::kUnsupportedSyntax;
}

class StructureCheck {
 public:
  StructureCheck(const FunctionTree& tree, std::span<ScopeId> expression_scopes, bool& requires_ark_generator,
                 const GlobalScope* destination, bool class_draft, TreeCensusFailure* census, bool module_entry)
      : tree_(tree),
        scopes_(tree),
        expression_scopes_(expression_scopes),
        requires_ark_generator_(requires_ark_generator),
        destination_(destination),
        class_draft_(class_draft), census_(census), module_entry_(module_entry) {
    expressions_.resize(tree.expressions.size());
    array_elements_.resize(tree.expressions.size());
    statements_.resize(tree.statements.size());
    children_.resize(tree.children.size());
    arguments_.resize(tree.arguments.size());
    properties_.resize(tree.properties.size());
    capture_edges_.resize(tree.closure_captures.size());
    labels_used_.resize(tree.labels.size());
    std::size_t functions = 0;
    for (const auto& node : tree.expressions) {
      functions += std::holds_alternative<FunctionExpr>(node.expression);
      if (const auto* snapshot = std::get_if<ArgumentSnapshotExpr>(&node.expression))
        native_snapshot_ |= snapshot->form == ArgumentSnapshotForm::kNativeEntry;
    }
    functions_.resize(functions);
    RequireTree(tree.expressions.size() <= std::numeric_limits<std::size_t>::max() - tree.statements.size(),
                Error::kResourceLimit);
    capacity_ = tree.expressions.size() + tree.statements.size();
    stack_.reserve(std::min<std::size_t>(capacity_, 16));
  }
  std::size_t Run() {
    if (tree_.class_scope) VerifyClassInnerScope(tree_);
    RequireTree(
        class_draft_ || tree_.class_scope
            ? tree_.class_inner.has_value()
            : (!tree_.class_inner && tree_.capture_requirements.empty()),
        Error::kUnsupportedSyntax);
    CheckCallable(tree_);
    if (native_snapshot_) VerifyNativeArgumentsNames(tree_);
    VerifyAllSwitchSyntax(tree_);
    VerifyTemplateCalls(tree_);
    for (const auto& issue : tree_.recovery_issues) {
      RequireTree(!issue.end || (issue.begin && *issue.begin <= *issue.end), Error::kRange);
      switch (issue.reason) {
        case RecoveryReason::kUnsupportedOperation: case RecoveryReason::kUnsupportedControl:
        case RecoveryReason::kUnavailableValue: case RecoveryReason::kUnresolvedBinding:
        case RecoveryReason::kIncompleteChild: break;
        default: throw Error::kUnsupportedSyntax;
      }
    }
    switch (tree_.invocation) {
      case InvocationForm::kDeclared: break;
      case InvocationForm::kArrowMethod:
      case InvocationForm::kReceiverMethod: {
        RequireTree(IsArrowCallable(tree_.callable) && tree_.strictness == Strictness::kStrict &&
            tree_.inferred_name,
            Error::kUnsupportedSyntax);
        bool carrier_required = false;
        for (const auto& node : tree_.expressions) {
          carrier_required |= tree_.invocation == InvocationForm::kReceiverMethod
              ? std::holds_alternative<ThisExpr>(node.expression)
              : std::holds_alternative<ArgumentSnapshotExpr>(node.expression);
        }
        RequireTree(carrier_required, Error::kUnsupportedSyntax);
        break;
      }
      default: throw Error::kUnsupportedSyntax;
    }
    if (tree_.inferred_name) {
      RequireTree(tree_.inferred_name->value < tree_.names.size(), Error::kName);
      RequireTree((tree_.callable == CallableKind::kFunction ||
          IsArrowCallable(tree_.callable) || tree_.callable == CallableKind::kAsyncFunction ||
          tree_.callable == CallableKind::kGenerator || tree_.callable == CallableKind::kAsyncGenerator ||
          // Object-literal method runtime name; printable only as its key.
          (IsMethodCallable(tree_.callable) && !tree_.self)), Error::kUnsupportedSyntax);
    }
    RequireTree(tree_.parameter_scope.value < tree_.scopes.size() &&
                tree_.body_scope.value < tree_.scopes.size() &&
                tree_.parameter_scope != tree_.body_scope, Error::kScope);
    const auto& parameters = tree_.scopes[tree_.parameter_scope.value];
    const auto& body = tree_.scopes[tree_.body_scope.value];
    const auto ordinary_outer =
        tree_.capture_scope ? tree_.capture_scope : tree_.module_scope;
    const auto outer = tree_.class_inner
                           ? std::optional{tree_.class_inner->scope}
                           : ordinary_outer;
    if (tree_.class_inner) {
      const auto& inner = *tree_.class_inner;
      RequireTree(
          (class_draft_ || tree_.class_scope) &&
              inner.scope.value < tree_.scopes.size() &&
              inner.name.value < tree_.names.size() &&
              tree_.scopes[inner.scope.value].kind == ScopeKind::kClassInner &&
              tree_.scopes[inner.scope.value].parent == ordinary_outer,
          Error::kScope);
    }
    std::optional<ScopeId> self_scope;
    if (tree_.self) {
      const auto& self = tree_.symbols[tree_.self->value];
      self_scope = self.scope;
      RequireTree(self.scope != tree_.parameter_scope &&
          self.scope != tree_.body_scope && tree_.scopes[self.scope.value].parent == outer &&
          tree_.scopes[self.scope.value].kind == ScopeKind::kFunctionSelf, Error::kScope);
      switch (tree_.self_form) {
        case SelfForm::kNamedFunction:
          RequireTree(AllowsNamedSelf(tree_.callable) &&
              tree_.inferred_name == self.name &&
              self.evidence == NameEvidence::kMetadata, Error::kBinding);
          break;
        case SelfForm::kCreationBinding:
          RequireTree((tree_.inferred_name || tree_.callable == CallableKind::kDerivedConstructor) &&
              self.evidence == NameEvidence::kSynthesized, Error::kBinding);
          break;
        case SelfForm::kModuleEntryInput:
          RequireTree(tree_.callable == CallableKind::kFunction && !tree_.inferred_name &&
              tree_.parameters.empty() && !tree_.script_record && !tree_.class_inner &&
              tree_.captures.empty() && self.evidence == NameEvidence::kSynthesized,
              Error::kBinding);
          break;
        default: throw Error::kBinding;
      }
      RequireTree(IsSourceIdentifier(std::u16string_view{tree_.names[self.name.value]}), Error::kName);
    } else RequireTree(tree_.self_form == SelfForm::kNamedFunction, Error::kBinding);
    const auto enclosing = self_scope ? self_scope : outer;
    RequireTree(parameters.kind == ScopeKind::kParameters && parameters.parent == enclosing &&
                body.kind == ScopeKind::kFunctionBody && body.parent == tree_.parameter_scope, Error::kScope);
    RequireTree(
        tree_.capture_scope.has_value() ==
            (!tree_.captures.empty() || !tree_.capture_requirements.empty()),
        Error::kScope);
    RequireTree(tree_.module_scope.has_value() == !tree_.modules.empty(), Error::kScope);
    if (tree_.module_scope) {
      const auto scope = *tree_.module_scope;
      RequireTree(scope.value < tree_.scopes.size() && scope != tree_.parameter_scope && scope != tree_.body_scope &&
          tree_.scopes[scope.value].kind == ScopeKind::kModule && !tree_.scopes[scope.value].parent, Error::kScope);
      scopes_.Enter(scope);
    }
    if (tree_.capture_scope) {
      const auto scope = *tree_.capture_scope;
      RequireTree(scope.value < tree_.scopes.size() && scope != tree_.parameter_scope && scope != tree_.body_scope &&
          tree_.scopes[scope.value].kind == ScopeKind::kCaptures && tree_.scopes[scope.value].parent == tree_.module_scope,
          Error::kScope);
      scopes_.Enter(scope);
    }
    RequireTree(tree_.body.value < tree_.statements.size(), Error::kRange);
    if (tree_.class_inner) scopes_.Enter(tree_.class_inner->scope);
    const auto* root = std::get_if<BlockStmt>(&tree_.statements[tree_.body.value].statement);
    RequireTree(root && root->scope == tree_.body_scope && !root->label, Error::kScope);
    if (self_scope) scopes_.Enter(*self_scope);
    scopes_.Enter(tree_.parameter_scope);
    // Native defaults execute before body scope. Closure creation records
    // references rather than eagerly reading them; its regular scope walk still
    // rejects body-local captures. Initializers own separate occurrences here;
    // input correspondence and ordered initialization remain semantic checks.
    for (const auto& parameter : tree_.parameters) {
      if (!parameter.initializer) continue;
      const auto id = *parameter.initializer;
      RequireTree(id.value < tree_.expressions.size(), Error::kRange);
      const auto& expression = tree_.expressions[id.value].expression;
      RequireTree(SupportedParameterInitializer(tree_, expression), Error::kUnsupportedSyntax);
      std::size_t depth = 1;
      Frame(0, {id, tree_.parameter_scope, 0, false});
      while (depth) {
        auto& frame = stack_[depth - 1];
        if (!frame.entered) {
          Enter(frame);
          frame.entered = true;
        }
        if (auto child = Next(frame)) {
          Frame(depth++, {*child, frame.scope, 0, false});
        } else
          --depth;
      }
    }
    if (tree_.parameter_expressions)
      VerifyParameterExpressionTree(tree_);
    std::size_t depth = 1;
    std::size_t maximum_depth = depth;
    Frame(0, {tree_.body, tree_.parameter_scope, 0, false});
    stack_[0].module_tail = module_entry_;
    while (depth != 0) {
      auto& frame = stack_[depth - 1];
      if (!frame.entered) { Enter(frame); frame.entered = true; }
      const auto child = Next(frame);
      if (child) {
        std::optional<SymbolId> caught;
        bool module_tail = false;
        bool inside_async_iteration = frame.inside_async_iteration;
        if (const auto* parent = std::get_if<StmtId>(&frame.node)) {
          const auto& owner = tree_.statements[parent->value].statement;
          const auto* region = std::get_if<TryStmt>(&owner);
          const auto* statement = std::get_if<StmtId>(&*child);
          if (region && region->handler && statement && *statement == region->handler->body)
            caught = region->handler->parameter;
          if (const auto* loop = std::get_if<ForOfStmt>(&owner); loop && statement && *statement == loop->body)
            inside_async_iteration |= loop->mode == analysis::IteratorMode::kAsync;
          if (frame.module_tail && statement) {
            // A block's remaining statements may have effects. Loop bodies
            // have a back edge. A finalizer's return can replace a pending
            // abrupt completion, even when the try statement is at the tail.
            if (const auto* block = std::get_if<BlockStmt>(&owner))
              module_tail = frame.next_child == block->child_count;
            else if (region)
              module_tail = *statement != region->finalizer;
            else
              module_tail = std::holds_alternative<IfStmt>(owner) ||
                  std::holds_alternative<SwitchStmt>(owner) ||
                  std::holds_alternative<SwitchCaseStmt>(owner);
          }
        }
        Frame(depth++, {*child, frame.scope, 0, false, frame.loop, caught, frame.breakable});
        stack_[depth - 1].module_tail = module_tail;
        stack_[depth - 1].inside_async_iteration = inside_async_iteration;
        maximum_depth = std::max(depth, maximum_depth);
      } else {
        if (const auto* statement = std::get_if<StmtId>(&frame.node)) {
          if (const auto* block = std::get_if<BlockStmt>(&tree_.statements[statement->value].statement))
            scopes_.Leave(block->scope);
          statements_[statement->value] = 2; // Finished owners are not ancestors.
        }
        --depth;
      }
    }
    scopes_.Leave(tree_.parameter_scope);
    if (self_scope) scopes_.Leave(*self_scope);
    if (tree_.class_inner) scopes_.Leave(tree_.class_inner->scope);
    if (tree_.capture_scope) scopes_.Leave(*tree_.capture_scope);
    if (tree_.module_scope) scopes_.Leave(*tree_.module_scope);
    scopes_.Finish();
    for (std::uint32_t i = 0; i < expressions_.size(); ++i) {
      if (!expressions_[i] && census_) {
        *census_ = {TreeCensusError::kOrphanExpression, ExprId{i},
            tree_.expressions[i].origin, {}, std::size_t{}, std::uint64_t{}};
      }
      RequireTree(expressions_[i], Error::kOwnership);
    }
    for (const auto seen : statements_) { RequireTree(seen, Error::kOwnership); }
    for (const auto seen : children_) { RequireTree(seen, Error::kOwnership); }
    for (const auto seen : arguments_) { RequireTree(seen, Error::kOwnership); }
    for (const auto seen : properties_) { RequireTree(seen, Error::kOwnership); }
    for (const auto seen : capture_edges_) { RequireTree(seen, Error::kOwnership); }
    for (const auto used : labels_used_) { RequireTree(used, Error::kTarget); }
    RequireTree(next_function_ == functions_.size(), Error::kOwnership);
    std::sort(functions_.begin(), functions_.end(), [&](auto left, auto right) {
      return left < right;
    });
    for (std::size_t i = 1; i < functions_.size(); ++i) {
      RequireTree(functions_[i - 1] != functions_[i], Error::kOwnership);
    }
    return maximum_depth;
  }

 private:
  void Key(const MemberKey& key) const {
    if (const auto* name = std::get_if<NameId>(&key))
      RequireTree(name->value < tree_.names.size(), Error::kRange);
  }
  void CheckLiteral(const TreeLiteral& literal) const {
    if (const auto* text = std::get_if<TextId>(&literal))
      RequireTree(text->value < tree_.texts.size(), Error::kRange);
    if (const auto* number = std::get_if<NumberLiteral>(&literal)) {
      const auto value = std::bit_cast<double>(number->bits);
      const auto canonical = std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN());
      RequireTree(!std::isnan(value) || number->bits == canonical ||
          analysis::detail::FloatNumberKinds({number->bits}).IsNumber(), Error::kUnsupportedSyntax);
    }
  }
  void Expression(const ExprNode& node, ExprId id) {
    RequireTree(node.origin.value < tree_.origins.size(), Error::kOrigin);
    if (destination_) {
      if (const auto operation = HostOperationOf(node.expression)) {
        const auto binding = ResolveHostOperation(destination_, *operation);
        RequireTree(binding.has_value(), Error::kBinding);
        scopes_.FreeReference(*binding);
      }
    }
    std::visit([&](const auto& expression) {
      using T = std::decay_t<decltype(expression)>;
      if constexpr(std::is_same_v<T,DynamicImportExpr>) {
        // The import job also exposes native/CJS exports. Both independently
        // approved V10 differences apply; neither is inferred from spelling.
        RequireTree(DynamicImports(tree_.identity.contract) && ModuleNamespaces(tree_.identity.contract), Error::kUnsupportedSyntax);
      } else if constexpr(std::is_same_v<T,ArrayPatternExpr>) {
        RequireTree(ArrayPatternAcquisition(tree_.identity.contract), Error::kUnsupportedSyntax);
        if (expression.fallback) {
          RequireTree(expression.action == analysis::PatternAction::kStep &&
              !std::holds_alternative<UndefinedLiteral>(*expression.fallback), Error::kUnsupportedSyntax);
          CheckLiteral(*expression.fallback);
        }
      } else if constexpr(std::is_same_v<T,TemplateObjectExpr>) {
        VerifyTemplateLiteral(expression,tree_.texts,tree_.identity.contract);
      } else if constexpr(std::is_same_v<T,RegExpExpr>) {
        RequireTree(expression.text.value<tree_.texts.size(),Error::kRange);
        auto checked=BuildRegExpLiteral(tree_.texts[expression.text.value],expression.flags);
        if(const auto* e=std::get_if<RegExpLiteralError>(&checked))throw *e==RegExpLiteralError::kResourceLimit?Error::kResourceLimit:*e==RegExpLiteralError::kWorkLimit?Error::kWorkLimit:*e==RegExpLiteralError::kSyntax?Error::kRegExpSyntax:*e==RegExpLiteralError::kSourceRepresentation?Error::kRegExpSource:Error::kRegExpUnproven;
        const auto& literal=std::get<RegExpLiteralPlan>(checked);
      } else if constexpr (std::is_same_v<T, BigIntExpr>) {
        RequireTree(expression.text.value < tree_.texts.size(), Error::kRange);
        RequireTree(ValidBigIntLiteral(tree_.texts[expression.text.value]), Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, TreeLiteral>) {
        CheckLiteral(expression);
      } else if constexpr (std::is_same_v<T, SymbolExpr>) {
        scopes_.Reference(expression.symbol);
        if (expression.approximate_import)
          RequireTree(expression.domain == analysis::ModuleDomain::kOrdinary &&
              expression.loading == analysis::ModuleLoading::kOrdinary &&
              tree_.symbols[expression.symbol.value].kind == BindingKind::kModule, Error::kBinding);
        if (expression.domain == analysis::ModuleDomain::kSendable)
          RequireTree((tree_.module_domain == expression.domain ||
                  StableImportCandidate(tree_.identity.profile, tree_.identity.contract,
                      tree_.module_domain, expression.domain, expression.loading)) &&
              SendableOutput(tree_.identity.contract) == SendableOutputPolicy::kArkDirectiveV1 &&
              tree_.symbols[expression.symbol.value].kind == BindingKind::kModule, Error::kBinding);
        switch (expression.loading) {
          case analysis::ModuleLoading::kOrdinary: break;
          case analysis::ModuleLoading::kLazy:
            RequireTree(IsSourceContract(tree_.identity.contract) &&
                tree_.symbols[expression.symbol.value].kind == BindingKind::kModule, Error::kBinding);
            break;
        }
      } else if constexpr (std::is_same_v<T, GlobalNameExpr>) {
        RequireTree(expression.name.value < tree_.names.size(), Error::kRange);
        if (expression.operation != analysis::GlobalOp::kReadName)
          RequireTree((GlobalScripts(tree_.identity.contract) && tree_.script_record) ||
              IsStrictGlobalNameWrite(tree_, expression), Error::kBinding);
        RequireTree(expression.value.has_value() == !analysis::ReadsGlobal(expression.operation), Error::kOwnership);
        // Publication resolves the actual active lexical scopes, including
        // TDZ. Sibling/body-only names cannot shadow this occurrence. Outer
        // destination bindings remain the responsibility of TreeGlobals.
        RequireTree(IsGlobalNameIdentifier(tree_.names[expression.name.value], expression.operation), Error::kBinding);
        if (destination_) scopes_.FreeReference(tree_.names[expression.name.value]);
      } else if constexpr (std::is_same_v<T, RealmObjectExpr> || std::is_same_v<T, SymbolConstructorExpr>) {
        if (destination_) {
          if constexpr (std::is_same_v<T, RealmObjectExpr>) {
            const auto binding = ResolveRealmBinding(destination_);
            RequireTree(binding.has_value(), Error::kBinding); scopes_.FreeReference(binding->name);
          } else {
            const auto binding = ResolveSymbolBinding(destination_);
            RequireTree(binding.has_value(), Error::kBinding); scopes_.FreeReference(*binding);
          }
        }
      } else if constexpr (std::is_same_v<T, NewTargetExpr>) {
        RequireTree(NativeNewTarget(tree_.identity.contract) && !IsArrowCallable(tree_.callable) &&
            tree_.invocation == InvocationForm::kDeclared && expression.owner == tree_.owner &&
            (expression.form==NewTargetForm::kAbiEntry || expression.form==NewTargetForm::kInstruction), Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, ThisExpr>) {
        RequireTree(expression.owner == tree_.owner && tree_.invocation != InvocationForm::kArrowMethod,
            Error::kBinding);
      } else if constexpr (std::is_same_v<T, ClassExpr>) {
        RequireTree(expression.definition != nullptr, Error::kOwnership);
        RequireTree(expression.keys.first <= tree_.arguments.size() &&
            expression.keys.count <= tree_.arguments.size() - expression.keys.first, Error::kRange);
        RequireTree(expression.key_timing == ClassKeyTiming::kPortable ||
            (expression.key_timing == ClassKeyTiming::kArk && expression.keys.count != 0) ||
            (expression.key_timing == ClassKeyTiming::kSaved && expression.heritage && expression.keys.count &&
             tree_.identity.contract == SourceContract::kLanguageSourceV10), Error::kUnsupportedSyntax);
        ClassCaptures(*expression.definition);
      } else if constexpr (std::is_same_v<T, FunctionExpr>) {
        RequireTree(expression.child != tree_.owner && next_function_ < functions_.size(), Error::kOwnership);
        functions_[next_function_++] = expression.child;
        const auto range = expression.captures;
        RequireTree(range.first <= tree_.closure_captures.size() &&
            range.count <= tree_.closure_captures.size() - range.first, Error::kRange);
        for (std::uint32_t i = 0; i < range.count; ++i) {
          const auto at = range.first + i;
          RequireTree(!capture_edges_[at], Error::kOwnership); capture_edges_[at] = 1;
          const auto symbol = tree_.closure_captures[at];
          scopes_.Reference(symbol);
          RequireTree(
              tree_.symbols[symbol.value].kind == BindingKind::kClassInner ||
                  tree_.symbols[symbol.value].kind ==
                      BindingKind::kCaptureRequirement ||
                  tree_.symbols[symbol.value].kind == BindingKind::kLocal ||
                  tree_.symbols[symbol.value].kind == BindingKind::kCapture,
              Error::kBinding);
        }
      } else if constexpr (std::is_same_v<T, PrivateFieldExpr>) {
        RequireTree(tree_.strictness == Strictness::kStrict &&
            (expression.action == analysis::PrivateFieldAction::kRead ||
             expression.action == analysis::PrivateFieldAction::kHas ||
             expression.action == analysis::PrivateFieldAction::kWrite) &&
            expression.stored_value.has_value() == (expression.action == analysis::PrivateFieldAction::kWrite),
            Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, FieldDefinitionExpr>) {
        if (const auto* name = std::get_if<NameId>(&expression.key))
          RequireTree(name->value < tree_.names.size(), Error::kName);
        else
          RequireTree(tree_.strictness == Strictness::kStrict, Error::kUnsupportedSyntax);
        // The receiver may be the original read's retained binding. Common
        // operand correspondence proves its identity; structure must not force
        // a new inline this read. Native field publication closes its context.
      } else if constexpr (std::is_same_v<T, MemberExpr> || std::is_same_v<T, DeleteExpr>) {
        Key(expression.key);
        if constexpr (std::is_same_v<T, MemberExpr>) {
          RequireTree(expression.lookup == analysis::PropertyLookup::kObject ||
              expression.lookup == analysis::PropertyLookup::kSuper, Error::kUnsupportedSyntax);
          if (expression.lookup == analysis::PropertyLookup::kSuper)
            RequireTree(SuperReceiverForm(tree_, expression.base).has_value(), Error::kUnsupportedSyntax);
        }
        if constexpr(std::is_same_v<T,DeleteExpr>)RequireTree(tree_.strictness==Strictness::kStrict,Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, UnaryExpr>) {
        RequireTree(ValidUnary(expression.operation), Error::kUnsupportedSyntax);
        if (destination_ && expression.operation == TreeUnary::kSavedPropertyKey)
          scopes_.FreeReference(u"Reflect");
      } else if constexpr (std::is_same_v<T, AwaitExpr>) {
        RequireTree(IsAsyncCallable(tree_.callable),
            Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, YieldExpr>) {
        RequireTree((IsGeneratorCallable(tree_.callable) || tree_.generator_invocation_end) &&
            (expression.form == YieldForm::kDirect || expression.form == YieldForm::kDelegate), Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, BinaryExpr>) {
        RequireTree(ValidBinary(expression.operation), Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, ConditionalExpr>) {
        // Child ownership and scope are checked by the shared iterative walk.
      } else if constexpr (std::is_same_v<T, SequenceExpr>) {
        // Native comma expression evaluates each owned child once, in order.
      } else if constexpr (std::is_same_v<T, MemberMutationExpr>) {
        RequireTree(tree_.strictness==Strictness::kStrict,Error::kUnsupportedSyntax);
        Key(expression.target.key);
        if(const auto* update=std::get_if<MemberIncrement>(&expression.operation))
          RequireTree((update->direction==UpdateDirection::kIncrement || update->direction==UpdateDirection::kDecrement) && (update->result==UpdateResult::kPrefix || update->result==UpdateResult::kPostfix),Error::kUnsupportedSyntax);
        else RequireTree(MemberCompoundOperator(std::get<MemberCompound>(expression.operation).operation),Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, UpdateExpr>) {
        RequireTree((expression.direction == UpdateDirection::kIncrement || expression.direction == UpdateDirection::kDecrement) &&
            (expression.result == UpdateResult::kPrefix || expression.result == UpdateResult::kPostfix), Error::kUnsupportedSyntax);
        scopes_.Reference(expression.symbol);
        scopes_.Reference(expression.symbol, true);
      } else if constexpr (std::is_same_v<T, LogicalExpr>) {
        RequireTree(expression.operation == TreeLogical::kAnd || expression.operation == TreeLogical::kOr ||
                    expression.operation == TreeLogical::kNullish,
                    Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, HostIteratorExpr>) {
        RequireTree(HostOperationOf(node.expression).has_value(), Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, ExplicitReceiverCallExpr>) {
        RequireTree(expression.surface == ReceiverCallSurface::kHost ||
            (expression.surface == ReceiverCallSurface::kHostApply && expression.arguments.count == 1) ||
            expression.surface == ReceiverCallSurface::kGroupedOptional, Error::kUnsupportedSyntax);
        RequireTree(expression.arguments.first <= tree_.arguments.size() &&
            expression.arguments.count <= tree_.arguments.size() - expression.arguments.first, Error::kRange);
      } else if constexpr (std::is_same_v<T, ArgumentSnapshotExpr>) {
        RequireTree(expression.form==ArgumentSnapshotForm::kNativeEntry || expression.form==ArgumentSnapshotForm::kExactFactory,Error::kUnsupportedSyntax);
        if(expression.form==ArgumentSnapshotForm::kNativeEntry) {
          RequireTree(NativeArguments(tree_.identity.contract)&&!IsArrowCallable(tree_.callable),Error::kBinding);
        }
        if (destination_ && expression.form==ArgumentSnapshotForm::kExactFactory) {
          const auto binding = ResolveArgumentSnapshotBinding(destination_);
          RequireTree(binding.has_value(), Error::kBinding); scopes_.FreeReference(*binding);
        }
        RequireTree(expression.owner == tree_.owner && tree_.strictness == Strictness::kStrict &&
            (!IsArrowCallable(tree_.callable) || tree_.invocation != InvocationForm::kDeclared), Error::kBinding);
        RequireTree(expression.slots.first <= tree_.arguments.size() &&
            expression.slots.count <= tree_.arguments.size() - expression.slots.first &&
            expression.slots.count == tree_.parameters.size(), Error::kRange);
      } else if constexpr (std::is_same_v<T, ConstructExpr>) {
        if (const auto* arguments = std::get_if<ArgumentRange>(&expression.arguments)) {
          RequireTree(arguments->first <= tree_.arguments.size() &&
              arguments->count <= tree_.arguments.size() - arguments->first, Error::kRange);
        } else {
          const auto& carrier = std::get<ArrayArguments>(expression.arguments);
          const auto array = carrier.array;
          RequireTree(array.value < tree_.expressions.size(), Error::kUnsupportedSyntax);
          if (carrier.form == ArrayArgumentForm::kHostConstructApply) return;
          const auto& child = tree_.expressions[array.value].expression;
          if (carrier.form == ArrayArgumentForm::kArkConstructSpread ||
              carrier.form == ArrayArgumentForm::kCommonJsConstructSpread)
            RequireTree(std::holds_alternative<ArrayExpr>(child), Error::kUnsupportedSyntax);
          else
            RequireTree(carrier.form == ArrayArgumentForm::kExpand, Error::kUnsupportedSyntax);
          const auto* aggregate = std::get_if<ObjectExpr>(&child);
          RequireTree(std::holds_alternative<EmptyArrayExpr>(child) ||
              std::holds_alternative<ArrayExpr>(child) ||
              (aggregate && aggregate->kind == AggregateKind::kArray && !aggregate->elisions),
              Error::kUnsupportedSyntax);
          if (std::holds_alternative<ArrayExpr>(child))
            array_elements_[array.value] = ArrayRole::kArgumentCarrier;
        }
      } else if constexpr (std::is_same_v<T, SuperCallExpr>) {
        RequireTree(tree_.callable == CallableKind::kDerivedConstructor, Error::kUnsupportedSyntax);
        if (const auto* range = std::get_if<ArgumentRange>(&expression.arguments)) {
          RequireTree(range->first <= tree_.arguments.size() &&
              range->count <= tree_.arguments.size() - range->first, Error::kRange);
          RequireTree(expression.source == analysis::SuperArgumentSource::kExplicit ||
              (expression.source == analysis::SuperArgumentSource::kInvocationFrame &&
               tree_.ImplicitConstructor() && range->count == 0), Error::kUnsupportedSyntax);
        } else {
          const auto iterable = std::get<SpreadArguments>(expression.arguments).iterable;
          RequireTree(iterable.value < tree_.expressions.size(), Error::kRange);
          if (expression.source == analysis::SuperArgumentSource::kInvocationFrame) {
            const auto* rest = std::get_if<SymbolExpr>(&tree_.expressions[iterable.value].expression);
            RequireTree(tree_.parameter_form == ParameterForm::kInvocationRest && rest &&
                rest->symbol == tree_.parameters.front().symbol, Error::kUnsupportedSyntax);
          } else RequireTree(expression.source == analysis::SuperArgumentSource::kExplicit, Error::kUnsupportedSyntax);
        }
      } else if constexpr (std::is_same_v<T, PatternFailureExpr>) {
      } else if constexpr (std::is_same_v<T, NamedTdzExpr>) {
        RequireTree(tree_.identity.contract == SourceContract::kLanguageSourceV10, Error::kUnsupportedSyntax);
        RequireTree(expression.name.value < tree_.texts.size(), Error::kRange);
        const auto& name = tree_.texts[expression.name.value];
        RequireTree(IsSourceIdentifier(std::u16string_view{name}), Error::kName);
      } else if constexpr (std::is_same_v<T, ObjectRestExpr>) {
        RequireTree(ObjectRests(tree_.identity.contract) && expression.keys.first<=tree_.arguments.size() && expression.keys.count<=tree_.arguments.size()-expression.keys.first,Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, CallExpr>) {
        if (expression.array_arguments) {
          RequireTree(CallSpread(tree_.identity.contract) == CallSpreadSemantics::kPrivateArgumentsV1 &&
              expression.arguments.count == 0 && expression.array_arguments->value < tree_.expressions.size(), Error::kUnsupportedSyntax);
          const auto& child = tree_.expressions[expression.array_arguments->value].expression;
          const auto* array = std::get_if<ObjectExpr>(&child);
          RequireTree(std::holds_alternative<ArrayExpr>(child) || std::holds_alternative<EmptyArrayExpr>(child) ||
              (array && array->kind == AggregateKind::kArray && !array->elisions),
              Error::kUnsupportedSyntax);
          if (std::holds_alternative<ArrayExpr>(child))
            array_elements_[expression.array_arguments->value] = ArrayRole::kArgumentCarrier;
        }
        RequireTree(expression.arguments.first <= tree_.arguments.size() &&
            expression.arguments.count <= tree_.arguments.size() - expression.arguments.first, Error::kRange);
        RequireTree(expression.reference == CallReference::kValue ||
            expression.reference == CallReference::kMember ||
            expression.reference == CallReference::kGuardedMember, Error::kUnsupportedSyntax);
        if (expression.reference == CallReference::kGuardedMember)
          RequireTree(expression.callee.value < tree_.expressions.size() &&
              std::holds_alternative<SymbolExpr>(tree_.expressions[expression.callee.value].expression), Error::kUnsupportedSyntax);
        if (expression.reference == CallReference::kMember) {
          RequireTree(expression.callee.value < tree_.expressions.size(), Error::kUnsupportedSyntax);
          const auto& callee = tree_.expressions[expression.callee.value].expression;
          const auto* access = std::get_if<PrivateFieldExpr>(&callee);
          RequireTree(std::holds_alternative<MemberExpr>(callee) ||
              (access && access->action == analysis::PrivateFieldAction::kRead), Error::kUnsupportedSyntax);
        }
      } else if constexpr (std::is_same_v<T, ArrayExpr>) {
        RequireTree(IsSourceContract(tree_.identity.contract), Error::kUnsupportedSyntax);
        RequireTree(expression.elements.first <= tree_.arguments.size() &&
            expression.elements.count <= tree_.arguments.size() - expression.elements.first &&
            expression.buffered <= expression.elements.count &&
            expression.trailing_elisions <= UINT32_MAX - expression.elements.count, Error::kRange);
      } else if constexpr (std::is_same_v<T, ArrayElement>) {
        RequireTree(array_elements_[id.value] == ArrayRole::kElement, Error::kOwnership);
      } else if constexpr (std::is_same_v<T, ObjectExpr>) {
        RequireTree(expression.kind == AggregateKind::kObject || expression.kind == AggregateKind::kArray,
            Error::kUnsupportedSyntax);
        RequireTree(expression.properties.first <= tree_.properties.size() &&
            expression.properties.count <= tree_.properties.size() - expression.properties.first, Error::kRange);
        RequireTree(expression.buffered <= expression.properties.count, Error::kRange);
        RequireTree(expression.kind == AggregateKind::kArray || !expression.elisions, Error::kUnsupportedSyntax);
      } else if constexpr (std::is_same_v<T, EmptyArrayExpr> || std::is_same_v<T, EmptyObjectExpr>) {
        // Each allocation occurrence has unique syntax ownership. Identity and
        // execution order are proved separately against its Value IR operation.
      } else {
        static_assert(std::is_same_v<T, AssignmentExpr>);
        if (expression.installation != MemberInstallation::kNone) {
          RequireTree(tree_.identity.contract == SourceContract::kLanguageSourceV10 &&
              std::holds_alternative<MemberTarget>(expression.target) &&
              expression.lookup == analysis::PropertyLookup::kObject &&
              expression.value.value < tree_.expressions.size() &&
              std::holds_alternative<FunctionExpr>(tree_.expressions[expression.value.value].expression),
              Error::kUnsupportedSyntax);
        }
        if (const auto* symbol = std::get_if<SymbolTarget>(&expression.target)) {
          RequireTree(expression.lookup==analysis::PropertyLookup::kObject,Error::kUnsupportedSyntax);
          scopes_.Reference(symbol->symbol, true);
        }
        else {
          const auto& member=std::get<MemberTarget>(expression.target);
          Key(member.key);
          RequireTree(expression.lookup==analysis::PropertyLookup::kObject || expression.lookup==analysis::PropertyLookup::kSuper,Error::kUnsupportedSyntax);
          if(expression.lookup==analysis::PropertyLookup::kSuper)
            RequireTree(tree_.strictness == Strictness::kStrict &&
                SuperReceiverForm(tree_, member.base).has_value(), Error::kUnsupportedSyntax);
        }
      }
    }, node.expression);
  }
  void RequireBlock(StmtId id) const {
    RequireTree(id.value < tree_.statements.size() &&
                std::holds_alternative<BlockStmt>(tree_.statements[id.value].statement), Error::kScope);
  }
  void Transfer(StmtId target, std::optional<LabelId> label, std::optional<StmtId> nearest, bool continues) {
    RequireTree(target.value < statements_.size() && statements_[target.value] == 1, Error::kTarget);
    const auto* loop = std::get_if<LoopStmt>(&tree_.statements[target.value].statement);
    const auto* enumerated = std::get_if<ForInStmt>(&tree_.statements[target.value].statement);
    const auto* iterated = std::get_if<ForOfStmt>(&tree_.statements[target.value].statement);
    const auto* block = std::get_if<BlockStmt>(&tree_.statements[target.value].statement);
    const auto* selection = std::get_if<SwitchStmt>(&tree_.statements[target.value].statement);
    RequireTree(loop || enumerated || iterated || (!continues && (block || selection)), Error::kTarget);
    if ((loop || enumerated || iterated) && target == nearest) { RequireTree(!label, Error::kTarget); return; }
    RequireTree(label && (loop ? loop->label : enumerated ? enumerated->label : iterated ? iterated->label : selection ? selection->label : block->label) == label && label->value < tree_.labels.size() &&
        tree_.labels[label->value] == target, Error::kTarget);
    labels_used_[label->value] = 1;
  }
  void Enter(SyntaxFrame& frame) {
    if (const auto* expression = std::get_if<ExprId>(&frame.node)) {
      RequireTree(expression->value < expressions_.size(), Error::kRange);
      RequireTree(!expressions_[expression->value], Error::kOwnership);
      expressions_[expression->value] = 1;
      expression_scopes_[expression->value] = frame.scope;
      const auto& node = tree_.expressions[expression->value];
      if (!requires_ark_generator_ && tree_.callable == CallableKind::kAsyncGenerator) {
        // Ark awaits delegated values. A direct yield inside a for-await body
        // can bypass iterator closing on injected RETURN. The iterable itself
        // is evaluated before activation and a child callable owns its own body.
        const auto* yield = std::get_if<YieldExpr>(&node.expression);
        requires_ark_generator_ = yield && (yield->form == YieldForm::kDelegate || frame.inside_async_iteration);
      }
      Expression(node, *expression);
      return;
    }
    const auto id = std::get<StmtId>(frame.node);
    RequireTree(id.value < statements_.size(), Error::kRange);
    RequireTree(!statements_[id.value], Error::kOwnership);
    statements_[id.value] = 1;
    const auto& node = tree_.statements[id.value];
    RequireTree(node.origin.value < tree_.origins.size(), Error::kOrigin);
    requires_ark_generator_ |= tree_.ark_async_generator_return && std::holds_alternative<ReturnStmt>(node.statement);
    if (module_entry_ && std::holds_alternative<ReturnStmt>(node.statement))
      RequireTree(frame.module_tail, Error::kUnsupportedSyntax);
    if (const auto* block = std::get_if<BlockStmt>(&node.statement)) {
      if (block->label) RequireTree(block->label->value < tree_.labels.size() &&
          tree_.labels[block->label->value] == id, Error::kTarget);
      RequireTree(block->scope.value < tree_.scopes.size(), Error::kScope);
      const auto& scope = tree_.scopes[block->scope.value];
      const auto kind = frame.catch_parameter ? ScopeKind::kCatch :
          (id == tree_.body ? ScopeKind::kFunctionBody : ScopeKind::kBlock);
      RequireTree(scope.parent == frame.scope &&
                  scope.kind == kind, Error::kScope);
      RequireTree(block->first_child <= tree_.children.size() &&
                  block->child_count <= tree_.children.size() - block->first_child, Error::kRange);
      scopes_.Enter(block->scope);
      if (frame.catch_parameter) scopes_.CatchParameter(*frame.catch_parameter, block->scope);
      frame.scope = block->scope;
    } else if (const auto* declaration = std::get_if<DeclarationStmt>(&node.statement)) {
      if (declaration->form == DeclarationForm::kSendableFunction)
        RequireTree(frame.scope == tree_.body_scope && declaration->initializer &&
            declaration->initializer->value < tree_.expressions.size() &&
            std::holds_alternative<FunctionExpr>(tree_.expressions[declaration->initializer->value].expression),
            Error::kUnsupportedSyntax);
      scopes_.Declare(declaration->symbol, frame.scope, declaration->initializer.has_value());
    } else if (const auto* branch = std::get_if<IfStmt>(&node.statement)) {
      RequireBlock(branch->consequent);
      if (branch->alternate) RequireBlock(*branch->alternate);
    } else if (const auto* selection = std::get_if<SwitchStmt>(&node.statement)) {
      RequireBlock(selection->body);
      if (selection->label) RequireTree(selection->label->value < tree_.labels.size() &&
          tree_.labels[selection->label->value] == id, Error::kTarget);
      frame.breakable = id;
    } else if (const auto* clause = std::get_if<SwitchCaseStmt>(&node.statement)) {
      RequireBlock(clause->body);
    } else if (const auto* region = std::get_if<TryStmt>(&node.statement)) {
      RequireTree(region->handler || region->finalizer, Error::kUnsupportedSyntax);
      RequireBlock(region->body);
      if (region->handler) RequireBlock(region->handler->body);
      if (region->finalizer) RequireBlock(*region->finalizer);
      RequireTree(!std::get<BlockStmt>(tree_.statements[region->body.value].statement).label &&
          (!region->handler || !std::get<BlockStmt>(tree_.statements[region->handler->body.value].statement).label) &&
          (!region->finalizer || !std::get<BlockStmt>(tree_.statements[region->finalizer->value].statement).label),
          Error::kUnsupportedSyntax);
    } else if (const auto* loop = std::get_if<LoopStmt>(&node.statement)) {
      RequireBlock(loop->body);
      if (loop->label) RequireTree(loop->label->value < tree_.labels.size() &&
          tree_.labels[loop->label->value] == id, Error::kTarget);
      frame.loop = id; frame.breakable = id;
    } else if (const auto* enumeration = std::get_if<ForInStmt>(&node.statement)) {
      RequireBlock(enumeration->body);
      // Per-iteration binding needs its own activation certificate before it
      // can enter the published tree; never infer it from a mutable symbol.
      RequireTree(enumeration->binding == ForInBinding::kAssignment, Error::kUnsupportedSyntax);
      scopes_.Reference(enumeration->key, true);
      if (enumeration->label) RequireTree(enumeration->label->value < tree_.labels.size() &&
          tree_.labels[enumeration->label->value] == id, Error::kTarget);
      frame.loop = id; frame.breakable = id;
    } else if (const auto* iteration = std::get_if<ForOfStmt>(&node.statement)) {
      RequireBlock(iteration->body);
      RequireTree(iteration->binding == ForOfBinding::kAssignment, Error::kUnsupportedSyntax);
      RequireTree(iteration->mode == analysis::IteratorMode::kSync ||
          (iteration->mode == analysis::IteratorMode::kAsync && IsAsyncCallable(tree_.callable)),
          Error::kUnsupportedSyntax);
      scopes_.Reference(iteration->target, true);
      if (iteration->label) RequireTree(iteration->label->value < tree_.labels.size() &&
          tree_.labels[iteration->label->value] == id, Error::kTarget);
      frame.loop = id; frame.breakable = id;
    } else if (const auto* transfer = std::get_if<BreakStmt>(&node.statement)) {
      Transfer(transfer->target, transfer->label, frame.breakable, false);
    } else if (const auto* transfer = std::get_if<ContinueStmt>(&node.statement)) {
      Transfer(transfer->target, transfer->label, frame.loop, true);
    } else if (const auto* missing = std::get_if<UnrecoveredStmt>(&node.statement)) {
      RequireTree(missing->issue.value < tree_.recovery_issues.size(), Error::kRange);
      if (const auto id = missing->exit_placeholder) {
        RequireTree(id->value < tree_.expressions.size(), Error::kRange);
        const auto& expression = tree_.expressions[id->value];
        const auto* literal = std::get_if<TreeLiteral>(&expression.expression);
        RequireTree(literal && std::holds_alternative<UndefinedLiteral>(*literal) &&
            expression.origin == node.origin, Error::kOwnership);
      }
    }
  }
  std::optional<SyntaxNode> Next(SyntaxFrame& frame) {
    // A case can own its predicate, two edge programs and a body. Blocks
    // stream their child slice instead of pushing an unbounded sibling list.
    constexpr std::size_t kMaximumFixedChildren = 4;
    std::array<SyntaxNode, kMaximumFixedChildren> children;
    std::size_t count = 0;
    const auto add = [&](auto id) { children[count++] = id; };
    const auto key = [&](const MemberKey& member) {
      if (const auto* computed = std::get_if<ComputedKey>(&member)) add(computed->expression);
    };
    if (const auto* expression = std::get_if<ExprId>(&frame.node)) {
      const auto& syntax = tree_.expressions[expression->value].expression;
      if(const auto* rest=std::get_if<ObjectRestExpr>(&syntax)) {
        if(frame.next_child==0){++frame.next_child;return rest->source;}
        const auto k=frame.next_child++-1;if(k==rest->keys.count)return {};
        const auto slot=rest->keys.first+k;RequireTree(!arguments_[slot],Error::kOwnership);arguments_[slot]=1;return tree_.arguments[slot];
      }
      if (const auto* array = std::get_if<ArrayExpr>(&syntax)) {
        const bool carrier = array_elements_[expression->value] == ArrayRole::kArgumentCarrier;
        RequireTree(!carrier || !array->trailing_elisions, Error::kUnsupportedSyntax);
        if (frame.next_child == array->elements.count) return {};
        const auto slot = array->elements.first + frame.next_child++;
        RequireTree(!arguments_[slot], Error::kOwnership); arguments_[slot] = 1;
        const auto child = tree_.arguments[slot];
        RequireTree(child.value < tree_.expressions.size() &&
            std::holds_alternative<ArrayElement>(tree_.expressions[child.value].expression), Error::kOwnership);
        RequireTree(array_elements_[child.value] == ArrayRole::kUnowned, Error::kOwnership);
        array_elements_[child.value] = ArrayRole::kElement;
        const auto& element = std::get<ArrayElement>(tree_.expressions[child.value].expression);
        if (element.spread_start)
          RequireTree(!carrier && tree_.identity.contract == SourceContract::kLanguageSourceV10 &&
              std::holds_alternative<ArraySpreadElement>(element.element) && !array->buffered &&
              array->elements.count == 1 && !array->trailing_elisions && !element.elisions_before,
              Error::kUnsupportedSyntax);
        RequireTree(element.elisions_before <= UINT32_MAX - array->elements.count -
            array->trailing_elisions - frame.elisions &&
            (frame.next_child > array->buffered || !element.elisions_before), Error::kRange);
        frame.elisions += element.elisions_before;
        // Check each owned element on the single DFS traversal, not by a
        // subtree scan for each enclosing constructor/call. Shared malformed
        // trees are rejected before a second traversal of that element.
        if (carrier)
          RequireTree(!element.elisions_before && !std::holds_alternative<ArrayElision>(element.element),
              Error::kUnsupportedSyntax);
        return child;
      }
      if (const auto* element = std::get_if<ArrayElement>(&syntax)) {
        if (element->spread_start && !frame.next_child) { ++frame.next_child; return element->spread_start; }
        if (frame.next_child++ != element->spread_start.has_value()) return {};
        if (const auto* value = std::get_if<ArrayValueElement>(&element->element)) return value->value;
        if (const auto* spread = std::get_if<ArraySpreadElement>(&element->element)) return spread->iterable;
        return {};
      }
      if (const auto* dynamic = std::get_if<DynamicImportExpr>(&syntax)) {
        if(frame.next_child++)return {};
        return dynamic->specifier;
      }
      if (const auto* pattern = std::get_if<ArrayPatternExpr>(&syntax)) {
        if(frame.next_child++)return {};
        return pattern->operand;
      }
      if (const auto* object = std::get_if<ObjectExpr>(&syntax)) {
        if (frame.next_child == object->properties.count * std::uint64_t{2}) {
          RequireTree(frame.elisions == object->elisions, Error::kOwnership);
          if (object->properties.count && tree_.properties[object->properties.first].effect ==
              ObjectPropertyEffect::kEmptyAccessor) RequireTree(frame.seed_getter, Error::kUnsupportedSyntax);
          return {};
        }
        const auto ordinal = frame.next_child / 2;
        const auto slot = object->properties.first + ordinal;
        const auto key_phase = (frame.next_child++ % 2) == 0;
        if (!key_phase) return tree_.properties[slot].value;
        const auto& property = tree_.properties[slot];
        RequireTree(!properties_[slot], Error::kOwnership); properties_[slot] = 1;
        RequireTree(property.origin.value < tree_.origins.size(), Error::kRange);
        RequireTree(!property.elisions_before || (object->kind == AggregateKind::kArray &&
            ordinal >= object->buffered && property.elisions_before <= object->elisions - frame.elisions),
            Error::kOwnership);
        frame.elisions += property.elisions_before;
        if(property.key)RequireTree(property.key->value < tree_.names.size(),Error::kRange);
        else if (!property.computed_key) RequireTree(object->kind==AggregateKind::kObject &&
            (property.effect == ObjectPropertyEffect::kSetPrototype || ObjectSpreads(tree_.identity.contract)) &&
            property.name_setting==analysis::PropertyNameSetting::kNone,Error::kUnsupportedSyntax);
        if (property.effect == ObjectPropertyEffect::kEmptyAccessor) {
          RequireTree(!ordinal && !object->buffered && object->kind == AggregateKind::kObject &&
              tree_.identity.contract == SourceContract::kLanguageSourceV10 && property.key &&
              !property.computed_key && property.kind == ObjectPropertyKind::kData &&
              property.name_setting == analysis::PropertyNameSetting::kNone &&
              property.value.value < tree_.expressions.size(), Error::kUnsupportedSyntax);
          const auto* literal = std::get_if<TreeLiteral>(&tree_.expressions[property.value.value].expression);
          RequireTree(literal && std::holds_alternative<UndefinedLiteral>(*literal), Error::kUnsupportedSyntax);
        } else if (tree_.properties[object->properties.first].effect == ObjectPropertyEffect::kEmptyAccessor) {
          const auto seed = *tree_.properties[object->properties.first].key;
          if (property.computed_key) {
            RequireTree(!frame.seed_getter && property.kind == ObjectPropertyKind::kGetter, Error::kUnsupportedSyntax);
            frame.seed_getter = true;
          } else {
            RequireTree(property.kind == ObjectPropertyKind::kData && property.key &&
                tree_.names[seed.value] != tree_.names[property.key->value], Error::kUnsupportedSyntax);
          }
        }
        RequireTree(property.effect == ObjectPropertyEffect::kDefine || property.effect == ObjectPropertyEffect::kEmptyAccessor ||
            (property.effect == ObjectPropertyEffect::kSetPrototype && !property.key && object->kind == AggregateKind::kObject), Error::kUnsupportedSyntax);
        RequireTree(property.key_coercion == PropertyKeyCoercion::kBeforeValue ||
            (CoercesKeyAfterValue(property.key_coercion) && property.computed_key &&
             object->kind == AggregateKind::kObject && property.effect == ObjectPropertyEffect::kDefine &&
             property.kind == ObjectPropertyKind::kData &&
             (property.name_setting == analysis::PropertyNameSetting::kNone ||
              (property.key_coercion == PropertyKeyCoercion::kAfterValue &&
               tree_.identity.contract == SourceContract::kLanguageSourceV10 &&
               property.name_setting == analysis::PropertyNameSetting::kPropertyKey &&
               property.value.value < tree_.expressions.size() &&
               std::holds_alternative<ClassExpr>(tree_.expressions[property.value.value].expression)))), Error::kUnsupportedSyntax);
        RequireTree(property.key_coercion != PropertyKeyCoercion::kPortableAfterValue ||
            (tree_.strictness == Strictness::kStrict && ObjectSpreads(tree_.identity.contract)),
            Error::kUnsupportedSyntax);
        // The native grammar permits only one prototype setter per literal.
        // Fold this into the existing single property traversal, never rescan.
        if (property.effect == ObjectPropertyEffect::kSetPrototype) {
          RequireTree(!frame.prototype, Error::kUnsupportedSyntax);
          frame.prototype = true;
        }
        switch (property.kind) {
          case ObjectPropertyKind::kData: break;
          case ObjectPropertyKind::kMethod:
          case ObjectPropertyKind::kGetter:
          case ObjectPropertyKind::kSetter:
            RequireTree(object->kind == AggregateKind::kObject &&
                property.effect == ObjectPropertyEffect::kDefine &&
                ((property.key && !property.computed_key &&
                  property.name_setting == analysis::PropertyNameSetting::kNone) ||
                 (property.computed_key && !property.key &&
                  property.name_setting == analysis::PropertyNameSetting::kPropertyKey &&
                  property.key_coercion == PropertyKeyCoercion::kBeforeValue)) &&
                property.value.value < tree_.expressions.size() &&
                std::holds_alternative<FunctionExpr>(tree_.expressions[property.value.value].expression),
                Error::kUnsupportedSyntax);
            break;
          default: RequireTree(false, Error::kUnsupportedSyntax);
        }
        switch (property.name_setting) {
          case analysis::PropertyNameSetting::kNone: break;
          case analysis::PropertyNameSetting::kPropertyKey: {
            RequireTree(object->kind == AggregateKind::kObject &&
                property.value.value < tree_.expressions.size(), Error::kUnsupportedSyntax);
            const auto& value = tree_.expressions[property.value.value].expression;
            const auto* cls = std::get_if<ClassExpr>(&value);
            RequireTree(std::holds_alternative<FunctionExpr>(value) || (cls && cls->definition &&
                cls->definition->name.empty() && !cls->definition->initializer_site), Error::kUnsupportedSyntax);
            break;
          }
          default: RequireTree(false, Error::kUnsupportedSyntax);
        }
        if (property.computed_key) {
          // `[k]: v`; the name-setting form additionally needs its premise.
          RequireTree(!property.key && object->kind == AggregateKind::kObject &&
              property.effect == ObjectPropertyEffect::kDefine &&
              (property.name_setting == analysis::PropertyNameSetting::kNone ||
               (property.name_setting == analysis::PropertyNameSetting::kPropertyKey &&
                ComputedFunctionNames(tree_.identity.contract))), Error::kUnsupportedSyntax);
          return *property.computed_key;
        }
        if (object->kind == AggregateKind::kArray) {
          RequireTree(property.key.has_value(),Error::kUnsupportedSyntax);
          const auto position = std::uint64_t{ordinal} + frame.elisions;
          RequireTree(position < UINT32_MAX, Error::kUnsupportedSyntax);
          const auto index = std::to_string(position);
          RequireTree(tree_.names[property.key->value] == std::u16string(index.begin(), index.end()), Error::kUnsupportedSyntax);
        }
        ++frame.next_child;
        return property.value;
      }
      if (const auto* call = std::get_if<CallExpr>(&syntax)) {
        if (!call->array_arguments) return NextCall(frame, call->callee, call->arguments);
        if (frame.next_child == 0) { ++frame.next_child; return call->callee; }
        if (frame.next_child == 1) { ++frame.next_child; return *call->array_arguments; }
        return {};
      }
      if (const auto* call = std::get_if<ExplicitReceiverCallExpr>(&syntax))
        return NextCall(frame, call->callee, call->arguments, call->receiver);
      if (const auto* construct = std::get_if<ConstructExpr>(&syntax)) {
        if (const auto* arguments = std::get_if<ArgumentRange>(&construct->arguments))
          return NextCall(frame, construct->constructor, *arguments);
        if (frame.next_child == 0) { ++frame.next_child; return construct->constructor; }
        if (frame.next_child == 1) { ++frame.next_child; return std::get<ArrayArguments>(construct->arguments).array; }
        return {};
      }
      if (const auto* super = std::get_if<SuperCallExpr>(&syntax)) {
        if (const auto* range = std::get_if<ArgumentRange>(&super->arguments)) {
          if (frame.next_child == range->count) return {};
          const auto slot = range->first + frame.next_child++;
          RequireTree(!arguments_[slot], Error::kOwnership); arguments_[slot] = 1;
          return tree_.arguments[slot];
        }
        if (frame.next_child++) return {};
        return std::get<SpreadArguments>(super->arguments).iterable;
      }
      if (const auto* creation = std::get_if<ClassExpr>(&syntax)) {
        if (creation->heritage && frame.next_child == 0) {
          ++frame.next_child;
          return *creation->heritage;
        }
        const auto index = frame.next_child - static_cast<std::uint32_t>(creation->heritage.has_value());
        if (index == creation->keys.count) return {};
        ++frame.next_child;
        const auto slot = creation->keys.first + index;
        RequireTree(!arguments_[slot], Error::kOwnership);
        arguments_[slot] = 1;
        const auto id = tree_.arguments[slot];
        RequireTree(id.value < tree_.expressions.size(), Error::kRange);
        const auto* key = std::get_if<UnaryExpr>(&tree_.expressions[id.value].expression);
        if (creation->key_timing == ClassKeyTiming::kSaved)
          RequireTree(key && key->operation == TreeUnary::kSavedPropertyKey, Error::kUnsupportedSyntax);
        else RequireTree((key && key->operation == TreeUnary::kClassKey) ||
            std::holds_alternative<SymbolExpr>(tree_.expressions[id.value].expression), Error::kUnsupportedSyntax);
        return id;
      }
      if (const auto* snapshot = std::get_if<ArgumentSnapshotExpr>(&syntax)) {
        if (frame.next_child == snapshot->slots.count) return {};
        const auto slot = snapshot->slots.first + frame.next_child++;
        RequireTree(!arguments_[slot], Error::kOwnership); arguments_[slot] = 1;
        const auto id = tree_.arguments[slot];
        RequireTree(id.value < tree_.expressions.size(), Error::kRange);
        const auto& input = tree_.expressions[id.value].expression;
        RequireTree(std::holds_alternative<SymbolExpr>(input) ||
            std::holds_alternative<ThisExpr>(input), Error::kUnsupportedSyntax);
        return id;
      }
      std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, GlobalNameExpr>) { if(node.value)add(*node.value); }
        else if constexpr (std::is_same_v<T, MemberExpr> || std::is_same_v<T, DeleteExpr>) { add(node.base); key(node.key); }
        else if constexpr (std::is_same_v<T, UnaryExpr> || std::is_same_v<T, AwaitExpr> || std::is_same_v<T, YieldExpr> ||
                           std::is_same_v<T, HostIteratorExpr>) add(node.operand);
        else if constexpr (std::is_same_v<T, BinaryExpr> || std::is_same_v<T, LogicalExpr> || std::is_same_v<T, SequenceExpr>) {
          add(node.left); add(node.right);
        } else if constexpr (std::is_same_v<T, ConditionalExpr>) {
          add(node.condition); add(node.consequent); add(node.alternate);
        } else if constexpr (std::is_same_v<T, ClassExpr>) {
          // The indexed block above visits and claims the class operands.
        } else if constexpr (std::is_same_v<T, PrivateFieldExpr>) {
          add(node.receiver);
          if (node.stored_value) add(*node.stored_value);
        } else if constexpr (std::is_same_v<T, FieldDefinitionExpr>) {
          add(node.receiver);
          if (const auto* computed = std::get_if<ComputedKey>(&node.key)) add(computed->expression);
          add(node.value);
        } else if constexpr (std::is_same_v<T, MemberMutationExpr>) {
          add(node.target.base);key(node.target.key);if(const auto* compound=std::get_if<MemberCompound>(&node.operation))add(compound->rhs);
        } else if constexpr (std::is_same_v<T, AssignmentExpr>) {
          if (const auto* member = std::get_if<MemberTarget>(&node.target)) { add(member->base); key(member->key); }
          add(node.value);
        } else {
          static_assert((std::is_same_v<T, RegExpExpr> || std::is_same_v<T, TemplateObjectExpr>) || std::is_same_v<T, ObjectRestExpr> || std::is_same_v<T, PatternFailureExpr> || std::is_same_v<T, NamedTdzExpr> || std::is_same_v<T, BigIntExpr> || std::is_same_v<T, UpdateExpr> || std::is_same_v<T, TreeLiteral> || std::is_same_v<T, SymbolExpr> ||
                        std::is_same_v<T, GlobalNameExpr> ||
                        std::is_same_v<T, RealmObjectExpr> ||
                        std::is_same_v<T, SymbolConstructorExpr> ||
                        std::is_same_v<T, ArgumentSnapshotExpr> ||
                        std::is_same_v<T, DynamicImportExpr> || std::is_same_v<T, ArrayPatternExpr> || std::is_same_v<T, NewTargetExpr> || std::is_same_v<T, ThisExpr> || std::is_same_v<T, CallExpr> ||
                        std::is_same_v<T, ConstructExpr> || std::is_same_v<T, ExplicitReceiverCallExpr> || std::is_same_v<T, SuperCallExpr> || std::is_same_v<T, EmptyArrayExpr> ||
                        std::is_same_v<T, EmptyObjectExpr> || std::is_same_v<T, ObjectExpr> || std::is_same_v<T, ArrayExpr> || std::is_same_v<T, ArrayElement> || std::is_same_v<T, FunctionExpr>);
        }
      }, tree_.expressions[expression->value].expression);
    } else {
      const auto& statement = tree_.statements[std::get<StmtId>(frame.node).value].statement;
      if (const auto* block = std::get_if<BlockStmt>(&statement)) {
        if (frame.next_child == block->child_count) return {};
        const auto child = block->first_child + frame.next_child++;
        RequireTree(!children_[child], Error::kOwnership);
        children_[child] = 1;
        return tree_.children[child];
      }
      std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, DeclarationStmt>) { if (node.initializer) add(*node.initializer); }
        else if constexpr (std::is_same_v<T, ExpressionStmt>) add(node.expression);
        else if constexpr (std::is_same_v<T, IfStmt>) {
          add(node.condition); add(node.consequent); if (node.alternate) add(*node.alternate);
        } else if constexpr (std::is_same_v<T, ReturnStmt>) { if (node.value) add(*node.value); }
        else if constexpr (std::is_same_v<T, UnrecoveredStmt>) { if (node.exit_placeholder) add(*node.exit_placeholder); }
        else if constexpr (std::is_same_v<T, ThrowStmt>) { add(node.value); }
        else if constexpr (std::is_same_v<T, TryStmt>) {
          add(node.body);
          if (node.handler) add(node.handler->body);
          if (node.finalizer) add(*node.finalizer);
        }
        else if constexpr (std::is_same_v<T, SwitchStmt>) add(node.body);
        else if constexpr (std::is_same_v<T, SwitchCaseStmt>) {
          for (const auto expression : {node.condition, node.matched, node.missed})
            if (expression) add(*expression);
          add(node.body);
        }
        else if constexpr (std::is_same_v<T, LoopStmt>) add(node.body);
        else if constexpr (std::is_same_v<T, ForInStmt>) { add(node.object); add(node.body); }
        else if constexpr (std::is_same_v<T, ForOfStmt>) { add(node.iterable); add(node.body); }
        else { static_assert(std::is_same_v<T, BlockStmt> || std::is_same_v<T, BreakStmt> ||
                             std::is_same_v<T, DebuggerStmt> ||
                             std::is_same_v<T, ContinueStmt>); }
      }, statement);
    }
    if (frame.next_child == count) return {};
    return children[frame.next_child++];
  }

  std::optional<SyntaxNode> NextCall(SyntaxFrame& frame, ExprId callee, ArgumentRange arguments,
                                    std::optional<ExprId> receiver = {}) {
    // Stream siblings just like block children; a wide call does not grow the
    // traversal stack. Every argument arena slot must be uniquely owned.
    if (frame.next_child == 0) { ++frame.next_child; return callee; }
    if (receiver && frame.next_child == 1) { ++frame.next_child; return *receiver; }
    const auto ordinal = frame.next_child - 1 - receiver.has_value();
    if (ordinal == arguments.count) return {};
    const auto slot = arguments.first + ordinal;
    RequireTree(!arguments_[slot], Error::kOwnership);
    arguments_[slot] = 1;
    ++frame.next_child;
    return tree_.arguments[slot];
  }

  // Native fields read their keys during class evaluation. Only move a
  // captured read when it names an already materialized property key. Index
  // stores once per creator, not once per initializer or per field.
  struct SavedKey {
    std::optional<ExprId> value;
    enum class State { kPending, kInvalid, kVisiting, kProved } state = State::kPending;
  };
  void IndexSavedKeys() {
    if (!saved_keys_.empty()) return;
    saved_keys_.resize(tree_.symbols.size());
    const auto write = [&](SymbolId symbol, std::optional<ExprId> value) {
      RequireTree(symbol.value < saved_keys_.size(), Error::kRange);
      auto& fact = saved_keys_[symbol.value];
      if (!value || fact.value) { fact.state = SavedKey::State::kInvalid; return; }
      RequireTree(value->value < tree_.expressions.size(), Error::kRange);
      fact.value = value;
    };
    for (const auto& statement : tree_.statements)
      if (const auto* decl = std::get_if<DeclarationStmt>(&statement.statement); decl && decl->initializer)
        write(decl->symbol, decl->initializer);
    for (const auto& node : tree_.expressions) {
      if (const auto* store = std::get_if<AssignmentExpr>(&node.expression)) {
        if (const auto* target = std::get_if<SymbolTarget>(&store->target)) write(target->symbol, store->value);
      } else if (const auto* update = std::get_if<UpdateExpr>(&node.expression)) write(update->symbol, {});
    }
    for (auto symbol : tree_.closure_captures) write(symbol, {});
  }
  void CheckSavedKey(SymbolId symbol) {
    // Lowering may save the conversion to a temporary before copying it
    // into a captured cell. Resolve single-write copies once, rejecting cycles.
    std::pmr::vector<SymbolId> path{&scratch_};
    for (;;) {
      RequireTree(symbol.value < saved_keys_.size(), Error::kRange);
      auto& fact = saved_keys_[symbol.value];
      if (fact.state == SavedKey::State::kProved) break;
      RequireTree(fact.state == SavedKey::State::kPending && fact.value && expressions_[fact.value->value], Error::kBinding);
      fact.state = SavedKey::State::kVisiting;
      path.push_back(symbol);
      const auto& source = tree_.expressions[fact.value->value].expression;
      if (const auto* conversion = std::get_if<UnaryExpr>(&source)) {
        RequireTree(conversion->operation == TreeUnary::kSavedPropertyKey, Error::kBinding);
        break;
      }
      const auto* copy = std::get_if<SymbolExpr>(&source);
      RequireTree(copy != nullptr, Error::kBinding);
      symbol = copy->symbol;
    }
    for (auto id : path) saved_keys_[id.value].state = SavedKey::State::kProved;
  }
  void CheckFieldKeys(const FunctionTree& child) {
    std::pmr::vector<std::optional<SymbolId>> targets{&scratch_};
    for (const auto& node : child.expressions) {
      const auto* field = std::get_if<FieldDefinitionExpr>(&node.expression);
      const auto* key = field ? std::get_if<ComputedKey>(&field->key) : nullptr;
      if (!key) continue;
      if (targets.empty()) {
        IndexSavedKeys();
        targets.resize(child.symbols.size());
        for (const auto& capture : child.captures) {
          RequireTree(capture.symbol.value < targets.size() && capture.target.owner == tree_.owner &&
              capture.target.symbol.value < saved_keys_.size(), Error::kBinding);
          targets[capture.symbol.value] = capture.target.symbol;
        }
      }
      RequireTree(key->expression.value < child.expressions.size(), Error::kRange);
      const auto* read = std::get_if<SymbolExpr>(&child.expressions[key->expression.value].expression);
      RequireTree(read && read->symbol.value < targets.size() && targets[read->symbol.value], Error::kBinding);
      CheckSavedKey(*targets[read->symbol.value]);
    }
  }
  void ClassCaptures(const ClassTree& definition) {
    if (definition.class_self)
      for (const auto& target : definition.class_self->outer) {
        RequireTree(target.owner == tree_.owner, Error::kBinding);
        scopes_.Reference(target.symbol);
      }
    if(const auto failure=VerifySendableClass(definition,definition.DraftPrepared())) {
      if(failure->kind==SendableError::kWorkLimit)throw Error::kWorkLimit;
      throw Error::kBinding;
    }
    const auto captures = [&](const FunctionTree& root) {
      for (const auto& alias : root.captures) {
        RequireTree(alias.target.owner == tree_.owner, Error::kBinding);
        if (root.symbols[alias.symbol.value].kind == BindingKind::kClassInner) {
          RequireTree(root.class_scope && alias.target.symbol.value < tree_.symbols.size(), Error::kBinding);
          if (definition.class_self && definition.class_self->certificate &&
              root.class_scope->SameClass(*definition.class_self->certificate))
            continue; // This class supplies its own lexical class name.
          RequireTree(root.class_scope->Inherits(tree_, tree_.symbols[alias.target.symbol.value]), Error::kBinding);
        }
        scopes_.Reference(alias.target.symbol);
      }
    };
    // A prepared body's internal enclosure is closed. Check its actual outer
    // lexical destination, including TDZ shadowing.
    const auto outer_references = [&](const FunctionTree& child) {
      PhaseArena scratch;
      std::pmr::vector<std::optional<ModuleSymbol>> modules{&scratch};
      if (!child.modules.empty()) {
        modules.resize(child.symbols.size());
        for (const auto& alias : child.modules) {
          RequireTree(alias.symbol.value < modules.size() && !modules[alias.symbol.value], Error::kBinding);
          modules[alias.symbol.value] = alias.target;
        }
      }
      for (const auto& node : child.expressions) {
        if (const auto* global = std::get_if<GlobalNameExpr>(&node.expression)) {
          RequireTree(global->name.value < child.names.size(), Error::kRange);
          scopes_.EnclosingReference(child.names[global->name.value]);
        } else if (const auto* reference = std::get_if<SymbolExpr>(&node.expression)) {
          RequireTree(reference->symbol.value < child.symbols.size(), Error::kRange);
          const auto& symbol = child.symbols[reference->symbol.value];
          if (symbol.kind != BindingKind::kModule) continue;
          RequireTree(symbol.name.value < child.names.size(), Error::kRange);
          // Module identity is checked by the prepared destination; lexical
          // aliases refer to the same record binding in the enclosing tree.
          RequireTree(reference->symbol.value < modules.size() && modules[reference->symbol.value], Error::kBinding);
          scopes_.EnclosingReference(child.names[symbol.name.value], &*modules[reference->symbol.value]);
        } else if (destination_) {
          if (const auto* key = std::get_if<UnaryExpr>(&node.expression);
              key && key->operation == TreeUnary::kSavedPropertyKey) {
            scopes_.EnclosingReference(u"Reflect");
          } else if (std::holds_alternative<RealmObjectExpr>(node.expression)) {
            const auto binding = ResolveRealmBinding(destination_);
            RequireTree(binding.has_value(), Error::kBinding); scopes_.EnclosingReference(binding->name);
          } else if (std::holds_alternative<SymbolConstructorExpr>(node.expression)) {
            const auto binding = ResolveSymbolBinding(destination_);
            RequireTree(binding.has_value(), Error::kBinding); scopes_.EnclosingReference(*binding);
          } else if (const auto operation = HostOperationOf(node.expression)) {
            const auto binding = ResolveHostOperation(destination_, *operation);
            RequireTree(binding.has_value(), Error::kBinding); scopes_.EnclosingReference(*binding);
          } else if (const auto* snapshot=std::get_if<ArgumentSnapshotExpr>(&node.expression); snapshot && snapshot->form==ArgumentSnapshotForm::kExactFactory) {
            const auto binding = ResolveArgumentSnapshotBinding(destination_);
            RequireTree(binding.has_value(), Error::kBinding); scopes_.EnclosingReference(*binding);
          }
        }
      }
    };
    const auto family = [&](const PreparedFamily& prepared) {
      const auto& built = prepared.Family();
      RequireTree(built.root.value < built.members.size(), Error::kOwnership);
      captures(built.members[built.root.value].tree);
      for (const auto& member : built.members) outer_references(member.tree);
    };
    if (definition.constructor) family(*definition.constructor);
    for (const auto& member : definition.members) if (member) family(*member);
    for (const auto& site : definition.definitions)
      for (const auto& member : site.bodies) if (member) family(*member);
    const auto fields = [&](const ClassFieldBody& body) {
      if (!body.Tree().captures.empty()) captures(body.Tree());
      if (const auto* family = body.Family()) {
        for (const auto& member : family->members) outer_references(member.tree);
      } else if (!body.Tree().captures.empty()) outer_references(body.Tree());
    };
    if (definition.initializer) CheckFieldKeys(definition.initializer->Tree());
    if (definition.instance_fields) CheckFieldKeys(definition.instance_fields->Tree());
    if (definition.initializer && !definition.class_self) fields(*definition.initializer);
    if (definition.instance_fields) fields(*definition.instance_fields);
  }
  const FunctionTree& tree_;
  TreeScopeCheck scopes_;
  std::span<ScopeId> expression_scopes_;
  bool& requires_ark_generator_;
  const GlobalScope* destination_;
  bool class_draft_ = false;
  TreeCensusFailure* census_;
  bool module_entry_;
  bool native_snapshot_ = false;
  PhaseArena scratch_;
  std::pmr::vector<SavedKey> saved_keys_{&scratch_};
  std::pmr::vector<std::uint8_t> expressions_{&scratch_};
  std::pmr::vector<std::uint8_t> statements_{&scratch_};
  std::pmr::vector<std::uint8_t> children_{&scratch_};
  std::pmr::vector<std::uint8_t> arguments_{&scratch_};
  std::pmr::vector<std::uint8_t> properties_{&scratch_};
  std::pmr::vector<ArrayRole> array_elements_{&scratch_};
  std::pmr::vector<SyntaxFrame> stack_{&scratch_};
  std::pmr::vector<FunctionOwnerId> functions_{&scratch_};
  std::pmr::vector<std::uint8_t> capture_edges_{&scratch_};
  std::pmr::vector<std::uint8_t> labels_used_{&scratch_};
  // Construction scales with maximum live syntax depth, not tree width.
  // Take the frame by value before growth can invalidate its parent.
  void Frame(std::size_t index, SyntaxFrame frame) {
    RequireTree(index < capacity_, Error::kOwnership);
    if (index == stack_.size()) stack_.push_back(std::move(frame));
    else stack_[index] = std::move(frame);
  }
  std::size_t capacity_ = 0;
  std::size_t next_function_ = 0;
};
}  // namespace

template<class Result>
static std::variant<Result, TreeStructureError> VerifyStructure(
    const FunctionTree& tree, Result result,
    const GlobalScope* destination, bool class_draft, TreeCensusFailure* census = nullptr,
    bool module_entry = false) {
  if (census) *census = {};
  TreePrintTrace trace(true);
  TreePrintSiteScope site(TreePrintSite::kStructureVerification);
  TreePrintLocationScope location(tree);
  try {
    RequireTree(IsSourceContract(tree.identity.contract), Error::kContract);
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    RequireTree(tree.expressions.size() <= kMaxId && tree.statements.size() <= kMaxId &&
                tree.scopes.size() <= kMaxId && tree.symbols.size() <= kMaxId &&
                tree.names.size() <= kMaxId && tree.texts.size() <= kMaxId &&
                tree.origins.size() <= kMaxId && tree.origin_parts.size() <= kMaxId &&
                tree.anchors.size() <= kMaxId && tree.children.size() <= kMaxId &&
                tree.arguments.size() <= kMaxId && tree.properties.size() <= kMaxId &&
                tree.captures.size() <= kMaxId && tree.closure_captures.size() <= kMaxId &&
                tree.modules.size() <= kMaxId && tree.labels.size() <= kMaxId, Error::kResourceLimit);
    if (tree.derived_protocol)
      RequireTree(tree.callable == CallableKind::kDerivedConstructor,
                  Error::kOwnership);
    for (std::size_t i = 0; i < tree.receiver_guards.size(); ++i) {
      RequireTree(i == 0 || tree.receiver_guards[i - 1] < tree.receiver_guards[i], Error::kOwnership);
    }
    // Allocate from the caller before the checker opens nested arenas.
    result.expression_scopes.resize(tree.expressions.size());
    result.maximum_depth =
        StructureCheck(tree, result.expression_scopes, result.requires_ark_generator, destination,
                       class_draft, census, module_entry)
            .Run();
    CheckTreeOrigins(tree);

    return result;
  } catch (Error error) { trace.failure.cause=error;trace.Propagate();return error;
  } catch (const std::bad_alloc&) { trace.Propagate();return Error::kResourceLimit;
  } catch (const std::length_error&) { trace.Propagate();return Error::kResourceLimit; }
}
std::variant<TreeScopeRows, TreeStructureError> VerifyTreeScopes(
    const FunctionTree& tree, PhaseArena& arena, const GlobalScope* destination, TreeCensusFailure* census) {
  return VerifyStructure(tree, TreeScopeRows{arena}, destination, false, census);
}
std::variant<TreeStructure, TreeStructureError> VerifyTreeStructure(
    const FunctionTree& tree,
    const GlobalScope* destination, TreeCensusFailure* census) {
  return VerifyStructure(tree, TreeStructure{tree.value_revision, tree.cfg_revision}, destination, false, census);
}
std::variant<TreeStructure, TreeStructureError> VerifyModuleTreeStructure(
    const FunctionTree& tree, const GlobalScope* destination) {
  return VerifyStructure(tree, TreeStructure{tree.value_revision, tree.cfg_revision}, destination, false, nullptr, true);
}
std::variant<TreeStructure, TreeStructureError> VerifyClassInitializerStructure(
    const FunctionTree& tree) {
  return VerifyStructure(tree, TreeStructure{tree.value_revision, tree.cfg_revision}, nullptr, true);
}
}  // namespace abcd::source

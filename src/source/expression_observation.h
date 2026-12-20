// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXPRESSION_OBSERVATION_H_
#define ABCD_SOURCE_EXPRESSION_OBSERVATION_H_
#include "abcd/source/source_tree.h"
#include "tree_structure.h"
#include <type_traits>
namespace abcd::source {
enum class ExpressionEvaluation : std::uint8_t { kRequired, kInert };
// Intrinsic source operation effects, not child evaluations or successful
// declarative commits. The shared flow adapter owns those separate phases.
// Normal/before-throw masks describe possible effects on each completion;
// Required retention is independent of permission to mutate a captured unit.
struct SourceEffects {
  bool operator==(const SourceEffects&) const = default;
  analysis::LanguageEffect normal=analysis::LanguageEffect::kNone;
  analysis::LanguageEffect before_throw=analysis::LanguageEffect::kNone;
  analysis::ExceptionalCompletion exceptional=analysis::ExceptionalCompletion::kImpossible;
  [[nodiscard]] ExpressionEvaluation Evaluation() const {
    return normal==analysis::LanguageEffect::kNone&&before_throw==analysis::LanguageEffect::kNone&&
        exceptional==analysis::ExceptionalCompletion::kImpossible?ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired;
  }
  // Retaining fresh identity and ordering external observations are different
  // obligations. Allocation alone cannot expose its identity before its value
  // escapes; reads/definitions remain separate dependency observations. A
  // possible allocation failure still fixes order through exceptional effects.
  [[nodiscard]] ExpressionEvaluation Ordering() const {
    const auto observable=[](analysis::LanguageEffect effects) {
      return (static_cast<std::uint16_t>(effects)&
          ~static_cast<std::uint16_t>(analysis::LanguageEffect::kAllocation))!=0;
    };
    return !observable(normal)&&!observable(before_throw)&&
        exceptional==analysis::ExceptionalCompletion::kImpossible?
        ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired;
  }
};
inline bool HasLanguageEffect(analysis::LanguageEffect effects,analysis::LanguageEffect effect) {
  return (static_cast<std::uint16_t>(effects)&static_cast<std::uint16_t>(effect))!=0;
}
// Independent upper bounds for the SAME intrinsic action. UserCode includes
// arbitrary transitive effects; it is not a single disjoint effect bit.
inline SourceEffects IntersectSourceEffects(SourceEffects source,SourceEffects proof) {
  const auto mask=[](analysis::LanguageEffect a,analysis::LanguageEffect b) {
    if(HasLanguageEffect(a,analysis::LanguageEffect::kUserCode))return b;
    if(HasLanguageEffect(b,analysis::LanguageEffect::kUserCode))return a;
    return static_cast<analysis::LanguageEffect>(static_cast<std::uint16_t>(a)&static_cast<std::uint16_t>(b));
  };
  source.normal=mask(source.normal,proof.normal);
  source.before_throw=mask(source.before_throw,proof.before_throw);
  if(proof.exceptional==analysis::ExceptionalCompletion::kImpossible)
    source.exceptional=analysis::ExceptionalCompletion::kImpossible;
  return source;
}
inline SourceEffects CallbackEffects(analysis::LanguageEffect extra=analysis::LanguageEffect::kNone) {
  using L=analysis::LanguageEffect;
  const auto possible=L::kUserCode|L::kHeapRead|L::kHeapWrite|L::kAllocation|extra;
  return {possible,possible,analysis::ExceptionalCompletion::kMayThrow};
}
// Explicit binding and free-name references can be checked at a destination
// scope. Closure environments and implicit source helpers still require the
// enclosing environment until their dependencies join that reference model.
// This exhaustive AST semantic property is not an opcode admission list.
// Callable ownership is fixed by the checked tree's FunctionOwnerId. Local
// scope projection cannot change it; initialization/effects are separate facts.
enum class LexicalDependency : std::uint8_t { kReferences, kCallableOwner, kEnclosingEnvironment };
inline LexicalDependency IntrinsicLexicalDependency(const TreeExpression& expression) {
  if (HostOperationOf(expression)) return LexicalDependency::kEnclosingEnvironment;
  return std::visit([](const auto& node) {
    using T=std::decay_t<decltype(node)>;
    if constexpr(std::is_same_v<T,ThisExpr> || std::is_same_v<T,NewTargetExpr>) return LexicalDependency::kCallableOwner;
    else if constexpr(std::is_same_v<T,MemberExpr>) return node.lookup == analysis::PropertyLookup::kSuper ?
        LexicalDependency::kCallableOwner : LexicalDependency::kReferences;
    else if constexpr(std::is_same_v<T,FunctionExpr> ||
        std::is_same_v<T,ClassExpr> || std::is_same_v<T,RealmObjectExpr> ||
        std::is_same_v<T,SymbolConstructorExpr> || std::is_same_v<T,ArgumentSnapshotExpr> ||
        std::is_same_v<T,SuperCallExpr> || std::is_same_v<T,FieldDefinitionExpr> || std::is_same_v<T,PrivateFieldExpr> ||
        std::is_same_v<T,HostIteratorExpr> || std::is_same_v<T,ExplicitReceiverCallExpr>) return LexicalDependency::kEnclosingEnvironment;
    else {
      static_assert((std::is_same_v<T,RegExpExpr>||std::is_same_v<T,TemplateObjectExpr>) || std::is_same_v<T,ObjectRestExpr> || std::is_same_v<T,DynamicImportExpr> || std::is_same_v<T,ArrayPatternExpr> || std::is_same_v<T,PatternFailureExpr> || std::is_same_v<T,NamedTdzExpr> || std::is_same_v<T,BigIntExpr> || std::is_same_v<T,TreeLiteral> || std::is_same_v<T,SymbolExpr> ||
          std::is_same_v<T,GlobalNameExpr> ||
          std::is_same_v<T,MemberExpr>||std::is_same_v<T,DeleteExpr> || std::is_same_v<T,UnaryExpr> ||
          std::is_same_v<T,AwaitExpr> || std::is_same_v<T,YieldExpr> ||
          std::is_same_v<T,BinaryExpr> || std::is_same_v<T,LogicalExpr> ||
          std::is_same_v<T,ConditionalExpr> || std::is_same_v<T,AssignmentExpr> ||
          std::is_same_v<T,MemberMutationExpr> || std::is_same_v<T,UpdateExpr> || std::is_same_v<T,SequenceExpr> ||
          std::is_same_v<T,CallExpr> || std::is_same_v<T,ConstructExpr> ||
          std::is_same_v<T,EmptyArrayExpr> || std::is_same_v<T,EmptyObjectExpr> ||
          std::is_same_v<T,ObjectExpr>||std::is_same_v<T,ArrayExpr>||std::is_same_v<T,ArrayElement>);
      return LexicalDependency::kReferences;
    }
  },expression);
}
inline analysis::ValueKinds PrimitiveKinds(const TreeLiteral& literal) {
  using K=analysis::ValueKinds;
  return std::visit([](const auto& value) {
    using T=std::decay_t<decltype(value)>;
    if constexpr(std::is_same_v<T,IntegerLiteral>||std::is_same_v<T,NumberLiteral>)return K::Number();
    else if constexpr(std::is_same_v<T,BooleanLiteral>)return K::Boolean();
    else if constexpr(std::is_same_v<T,TextId>)return K::String();
    else if constexpr(std::is_same_v<T,NullLiteral>)return K::ZeroOrOnePrimitive();
    else {static_assert(std::is_same_v<T,UndefinedLiteral>);return K::Language();}
  },literal);
}
inline bool CoercionPrimitive(analysis::ValueKinds kinds) {
  return kinds.IsNumber()||kinds.IsString()||kinds.IsZeroOrOnePrimitive();
}
inline bool CoercionPrimitive(const analysis::ValueProgram& graph,
    const analysis::ValueOperand& operand) {
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  return !value || CoercionPrimitive(graph.values[value->value].domain);
}
// ToNumeric followed by a numeric operation preserves the numeric category,
// not a finite/range proof. Unknown input may produce BigInt or invoke hooks;
// successful value domains do not authorize erasing those effects.
inline analysis::ValueKinds NumericValueKinds(analysis::ValueKinds input) {
  using K=analysis::ValueKinds;
  return input.IsEmpty()?K{}:CoercionPrimitive(input)?K::Number():K::Language();
}
// ECMA-262 normal results only. Bottom is an unresolved equation, never a
// language value. Unknown Number/BigInt and observable cells stay Language;
// initialization, effects and exceptional completion have independent owners.
template<class Read>
inline analysis::ValueKinds ReadNormalValueKinds(const TreeExpression& expression, Read read) {
  using K=analysis::ValueKinds;
  return std::visit([&](const auto& node)->K {
    using T=std::decay_t<decltype(node)>;
    if constexpr(std::is_same_v<T,DynamicImportExpr>) return K::Defined();
    else if constexpr(std::is_same_v<T,ArrayPatternExpr>)
      return node.action==analysis::PatternAction::kAcquire?K::PatternRecord():K::Language();
    else if constexpr(std::is_same_v<T,PatternFailureExpr> || std::is_same_v<T,NamedTdzExpr>) return {};
    else if constexpr(std::is_same_v<T,BigIntExpr>||(std::is_same_v<T,RegExpExpr>||std::is_same_v<T,TemplateObjectExpr>)) return K::Defined();
    else if constexpr(std::is_same_v<T,DeleteExpr>)return K::Boolean();
    else if constexpr(std::is_same_v<T,TreeLiteral>)return PrimitiveKinds(node);
    else if constexpr(std::is_same_v<T,UnaryExpr>) {
      switch(node.operation) {
        case TreeUnary::kNot:return K::Boolean();
        case TreeUnary::kTypeof:return K::String();
        case TreeUnary::kSavedPropertyKey: case TreeUnary::kClassKey:return K::Defined();
        case TreeUnary::kPlus:return K::Number();
        case TreeUnary::kNegate:case TreeUnary::kBitNot: {
          const auto input=read(node.operand);
          return NumericValueKinds(input);
        }
      }
    } else if constexpr(std::is_same_v<T,BinaryExpr>) {
      switch(node.operation) {
        case analysis::BinaryOperator::kStrictEqual:case analysis::BinaryOperator::kStrictNotEqual:
        case analysis::BinaryOperator::kEqual:case analysis::BinaryOperator::kNotEqual:
        case analysis::BinaryOperator::kLess:case analysis::BinaryOperator::kLessEqual:
        case analysis::BinaryOperator::kGreater:case analysis::BinaryOperator::kGreaterEqual:
        case analysis::BinaryOperator::kIn:case analysis::BinaryOperator::kInstanceOf:return K::Boolean();
        case analysis::BinaryOperator::kShiftRightUnsigned:return K::Number();
        case analysis::BinaryOperator::kAdd: {
          const auto left=read(node.left),right=read(node.right);
          if(left.IsEmpty()||right.IsEmpty())return {};
          if(left.IsString()||right.IsString())return K::String();
          return CoercionPrimitive(left)&&CoercionPrimitive(right)?K::Number():K::Language();
        }
        case analysis::BinaryOperator::kSubtract:case analysis::BinaryOperator::kMultiply:
        case analysis::BinaryOperator::kDivide:case analysis::BinaryOperator::kRemainder:
        case analysis::BinaryOperator::kExponent:case analysis::BinaryOperator::kShiftLeft:
        case analysis::BinaryOperator::kShiftRightSigned:case analysis::BinaryOperator::kBitAnd:
        case analysis::BinaryOperator::kBitOr:case analysis::BinaryOperator::kBitXor: {
          const auto left=read(node.left),right=read(node.right);
          if(left.IsEmpty()||right.IsEmpty())return {};
          return CoercionPrimitive(left)&&CoercionPrimitive(right)?K::Number():K::Language();
        }
      }
    } else if constexpr(std::is_same_v<T,PrivateFieldExpr>) {
      if (node.stored_value) return read(*node.stored_value);
      return node.action == analysis::PrivateFieldAction::kHas ? K::Boolean() : K::Language();
    } else if constexpr(std::is_same_v<T,AssignmentExpr>)return read(node.value);
    else if constexpr(std::is_same_v<T,SequenceExpr>)return read(node.right);
    else if constexpr(std::is_same_v<T,ConditionalExpr>)return read(node.consequent).Join(read(node.alternate));
    else if constexpr(std::is_same_v<T,LogicalExpr>)return read(node.left).Join(read(node.right));
    else {
      static_assert(std::is_same_v<T,SymbolExpr>||std::is_same_v<T,GlobalNameExpr>||
          std::is_same_v<T,RealmObjectExpr>||std::is_same_v<T,SymbolConstructorExpr>||
          std::is_same_v<T,ObjectRestExpr>||std::is_same_v<T,NewTargetExpr>||std::is_same_v<T,ThisExpr>||std::is_same_v<T,MemberExpr>||std::is_same_v<T,DeleteExpr>||std::is_same_v<T,AwaitExpr>||
          std::is_same_v<T,YieldExpr>||std::is_same_v<T,MemberMutationExpr>||std::is_same_v<T,UpdateExpr>||std::is_same_v<T,CallExpr>||
          std::is_same_v<T,ConstructExpr>||std::is_same_v<T,EmptyArrayExpr>||std::is_same_v<T,EmptyObjectExpr>||
          std::is_same_v<T,ObjectExpr>||std::is_same_v<T,ArrayExpr>||std::is_same_v<T,ArrayElement>||std::is_same_v<T,FunctionExpr>||std::is_same_v<T,ArgumentSnapshotExpr>||
          std::is_same_v<T,ClassExpr>||std::is_same_v<T,FieldDefinitionExpr>||std::is_same_v<T,SuperCallExpr>||
          std::is_same_v<T,HostIteratorExpr>||std::is_same_v<T,ExplicitReceiverCallExpr>);
      return K::Language();
    }
    throw TreeStructureError::kOwnership;
  },expression);
}
inline analysis::ValueKinds NormalValueKinds(const TreeExpression& expression,
    std::span<const analysis::ValueKinds> kinds) {
  return ReadNormalValueKinds(expression, [&](ExprId id) { return kinds[id.value]; });
}
// ECMA-262 2025 GetValue/PutValue convert a retained reference's key, after
// receiver conversion (and after an assignment RHS). Acquisition is inert.
// Primitive conversion cannot invoke user hooks. Resource-observable contracts
// retain potential string allocation; absent precise domains stay conservative.
inline SourceEffects NormalPropertyKeyEffects(const MemberKey& key,
    std::span<const analysis::ValueKinds> kinds,ResourceFailureScope resources) {
  const auto* computed=std::get_if<ComputedKey>(&key);
  if(!computed)return {};
  const auto domain=kinds.empty()?analysis::ValueKinds::Language():kinds[computed->expression.value];
  if(domain.IsString()||(resources==ResourceFailureScope::kExcluded&&CoercionPrimitive(domain)))return {};
  if(CoercionPrimitive(domain))return {analysis::LanguageEffect::kAllocation,analysis::LanguageEffect::kAllocation,
      analysis::ExceptionalCompletion::kMayThrow};
  return CallbackEffects();
}
inline SourceEffects NormalPropertyReceiverEffects(ExprId base,
    std::span<const analysis::ValueKinds> kinds,ResourceFailureScope resources) {
  const auto domain=kinds.empty()?analysis::ValueKinds::Language():kinds[base.value];
  if(resources==ResourceFailureScope::kExcluded&&(domain.IsString()||domain.IsNumber()||domain.IsBoolean()))return {};
  // RequireObjectCoercible/ToObject may throw or allocate, but neither calls a
  // getter/proxy hook. Access and computed-key conversion have separate events.
  return {analysis::LanguageEffect::kAllocation,analysis::LanguageEffect::kGuard|analysis::LanguageEffect::kAllocation,
      analysis::ExceptionalCompletion::kMayThrow};
}
inline ExpressionEvaluation NormalPropertyKeyEvaluation(const MemberKey& key,
    std::span<const analysis::ValueKinds> kinds,ResourceFailureScope resources) {
  return NormalPropertyKeyEffects(key,kinds,resources).Evaluation();
}
inline ExpressionEvaluation NormalPropertyReceiverEvaluation(ExprId base,
    std::span<const analysis::ValueKinds> kinds,ResourceFailureScope resources) {
  return NormalPropertyReceiverEffects(base,kinds,resources).Evaluation();
}
// One exhaustive ECMA-262 effect table for canonical and projected source.
// Normal operand domains may exclude coercion hooks/language exceptions;
// GetValue, lexical initialization and child completion are separate facts.
// Undefined/Symbol/BigInt lack precise ValueKinds categories and remain unknown.
// Keep operand reads in sync with IntrinsicEffectsIndex::Get. The joint
// solver uses that classification both for memoization and wakeups.
inline SourceEffects NormalValueEffects(const TreeExpression& expression,
    std::span<const analysis::ValueKinds> kinds,ResourceFailureScope resources,
    analysis::ValueKinds captured=analysis::ValueKinds::Language()) {
  using L=analysis::LanguageEffect;using X=analysis::ExceptionalCompletion;
  const SourceEffects guard{L::kGuard,L::kGuard,X::kMayThrow};
  // Fresh allocation retains identity under every contract. Its resource
  // failure is an ordering observation only when the contract includes it.
  const SourceEffects allocation{L::kAllocation,
      resources==ResourceFailureScope::kObservable?L::kAllocation:L::kNone,
      resources==ResourceFailureScope::kObservable?X::kMayThrow:X::kImpossible};
  return std::visit([&](const auto& node)->SourceEffects {
    using T=std::decay_t<decltype(node)>;
    if constexpr(std::is_same_v<T,DynamicImportExpr>) {
      auto effects=CallbackEffects(L::kModuleRead);effects.before_throw=L::kAllocation;
      return effects;
    }
    else if constexpr(std::is_same_v<T,PatternFailureExpr>) return SourceEffects{L::kNone,L::kAllocation,X::kAlwaysThrow};
    else if constexpr(std::is_same_v<T,NamedTdzExpr>)
      return {L::kNone, L::kGuard, X::kAlwaysThrow};
    else if constexpr(std::is_same_v<T,ObjectRestExpr>) return CallbackEffects();
    else if constexpr(std::is_same_v<T,PrivateFieldExpr>)
      return CallbackEffects(L::kEnvironmentRead | L::kLexicalRead);
    // GetIterator/IteratorStep/IteratorClose run user code and may throw.
    else if constexpr(std::is_same_v<T,ArrayPatternExpr>) return CallbackEffects();
    else if constexpr(std::is_same_v<T,HostIteratorExpr>) {
      if (node.operation == IteratorHostOperation::kAcquire) return CallbackEffects();
      return {L::kNone, L::kGuard | L::kAllocation, X::kMayThrow};
    }
    else if constexpr(std::is_same_v<T,TemplateObjectExpr>) return {L::kHeapRead|L::kHeapWrite|L::kUserCode|L::kAllocation,L::kHeapRead|L::kHeapWrite|L::kUserCode|L::kAllocation,X::kMayThrow};
    else if constexpr(std::is_same_v<T,BigIntExpr>||std::is_same_v<T,RegExpExpr>) return {L::kAllocation,L::kAllocation,X::kMayThrow};
    else if constexpr(std::is_same_v<T,NewTargetExpr>) return {node.form==NewTargetForm::kInstruction?L::kArgumentsRead:L::kNone,L::kNone,X::kImpossible};
    else if constexpr(std::is_same_v<T,TreeLiteral>||std::is_same_v<T,SequenceExpr>||
        std::is_same_v<T,LogicalExpr>||std::is_same_v<T,ConditionalExpr>)return {};
    else if constexpr(std::is_same_v<T,UnaryExpr>) {
      const bool primitive=!kinds.empty()&&CoercionPrimitive(kinds[node.operand.value]);
      switch(node.operation) {
        case TreeUnary::kNot:case TreeUnary::kTypeof:return {};
        case TreeUnary::kSavedPropertyKey: case TreeUnary::kClassKey:return NormalPropertyKeyEffects(ComputedKey{node.operand},kinds,resources);
        case TreeUnary::kNegate:case TreeUnary::kBitNot:case TreeUnary::kPlus:
          return primitive?SourceEffects{}:CallbackEffects();
      }
    } else if constexpr(std::is_same_v<T,BinaryExpr>) {
      const auto left=kinds.empty()?analysis::ValueKinds::Language():kinds[node.left.value];
      const auto right=kinds.empty()?analysis::ValueKinds::Language():kinds[node.right.value];
      const bool primitive=CoercionPrimitive(left)&&CoercionPrimitive(right);
      switch(node.operation) {
        case analysis::BinaryOperator::kStrictEqual:case analysis::BinaryOperator::kStrictNotEqual:return {};
        case analysis::BinaryOperator::kAdd:
          if(!primitive)return CallbackEffects();
          if(resources==ResourceFailureScope::kObservable&&(left.IsString()||right.IsString()))return allocation;
          return {};
        case analysis::BinaryOperator::kSubtract:case analysis::BinaryOperator::kMultiply:
        case analysis::BinaryOperator::kDivide:case analysis::BinaryOperator::kRemainder:
        case analysis::BinaryOperator::kExponent:case analysis::BinaryOperator::kEqual:
        case analysis::BinaryOperator::kNotEqual:case analysis::BinaryOperator::kLess:
        case analysis::BinaryOperator::kLessEqual:case analysis::BinaryOperator::kGreater:
        case analysis::BinaryOperator::kGreaterEqual:case analysis::BinaryOperator::kShiftLeft:
        case analysis::BinaryOperator::kShiftRightSigned:case analysis::BinaryOperator::kShiftRightUnsigned:
        case analysis::BinaryOperator::kBitAnd:case analysis::BinaryOperator::kBitOr:
        case analysis::BinaryOperator::kBitXor:return primitive?SourceEffects{}:CallbackEffects();
        case analysis::BinaryOperator::kIn:case analysis::BinaryOperator::kInstanceOf:return CallbackEffects();
      }
    } else if constexpr(std::is_same_v<T,MemberMutationExpr>) {return CallbackEffects();
    } else if constexpr(std::is_same_v<T,UpdateExpr>) {
      // ECMA-262 13.4: GetValue and success-only PutValue belong to separate
      // flow phases. Only this captured operand proves conversion inert.
      return CoercionPrimitive(captured)?SourceEffects{}:CallbackEffects();
    } else if constexpr(std::is_same_v<T,SymbolExpr>) {
      if(node.loading==analysis::ModuleLoading::kLazy) {
        const auto effects=analysis::ModuleReadEffects(node.loading)|L::kGuard;
        return {effects,effects,X::kMayThrow};
      }
      return guard;
    } else if constexpr(std::is_same_v<T,ThisExpr> || std::is_same_v<T,NewTargetExpr>)return guard;
    else if constexpr(std::is_same_v<T,AssignmentExpr>) {
      // Declarative PutValue has no callback; its success-only write belongs
      // to a FlowDefinition. Member PutValue may invoke a setter/proxy trap.
      return std::holds_alternative<SymbolTarget>(node.target)?guard:CallbackEffects();
    } else if constexpr(std::is_same_v<T,ArrayElement>) {
      return std::holds_alternative<ArraySpreadElement>(node.element) ? CallbackEffects() : allocation;
    } else if constexpr(std::is_same_v<T,EmptyArrayExpr>||std::is_same_v<T,EmptyObjectExpr>||
        std::is_same_v<T,ObjectExpr>||std::is_same_v<T,ArrayExpr>||std::is_same_v<T,FunctionExpr>) {
      // Static own data/method/accessor definitions target a fresh ordinary
      // aggregate. Defining an accessor does not invoke its body. Children
      // own callback effects; inherited setters and ToPropertyKey do not run
      // for these already verified static keys.
      return allocation;
    }
    else if constexpr(std::is_same_v<T,AwaitExpr>||std::is_same_v<T,YieldExpr>)return CallbackEffects(L::kSuspension);
    else if constexpr(std::is_same_v<T,GlobalNameExpr>||std::is_same_v<T,RealmObjectExpr>||std::is_same_v<T,SymbolConstructorExpr>)return CallbackEffects(L::kGlobalAccess);
    else {
      static_assert(std::is_same_v<T,MemberExpr>||std::is_same_v<T,DeleteExpr>||
          std::is_same_v<T,CallExpr>||std::is_same_v<T,ExplicitReceiverCallExpr>||std::is_same_v<T,ConstructExpr>||
          std::is_same_v<T,ArgumentSnapshotExpr>||std::is_same_v<T,ClassExpr>||
          std::is_same_v<T,FieldDefinitionExpr>||std::is_same_v<T,SuperCallExpr>);
    }
    return CallbackEffects();
  },expression);
}
// False only where NormalValueEffects is a constant of the node type: fresh
// aggregates and function creation (`allocation`), whose children own their
// own effects. Their operand kinds can never change this event's effect, so a
// solver need not wake it on each operand (an N-field literal would otherwise
// cost N edges for each of its N definition events).
inline bool NormalValueEffectsReadOperands(const TreeExpression& expression) {
  return !std::visit([](const auto& node) {
    using T = std::decay_t<decltype(node)>;
    return std::is_same_v<T,EmptyArrayExpr>||std::is_same_v<T,EmptyObjectExpr>||
        std::is_same_v<T,ObjectExpr>||std::is_same_v<T,ArrayExpr>||std::is_same_v<T,FunctionExpr>;
  },expression);
}
inline ExpressionEvaluation NormalValueEvaluation(const TreeExpression& expression,
    std::span<const analysis::ValueKinds> kinds,ResourceFailureScope resources) {
  return NormalValueEffects(expression,kinds,resources).Evaluation();
}
inline ExpressionEvaluation IntrinsicEvaluation(const TreeExpression& expression) {
  return NormalValueEvaluation(expression,{},ResourceFailureScope::kObservable);
}
}
#endif

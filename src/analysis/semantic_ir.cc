// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/semantic_ir.h"
#include "abcd/abc/profile_capabilities.h"
#include "capture_flow.h"

#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "abcd/abc/control_transfer.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/constant_object.h"
#include "abcd/analysis/private_property.h"
#include "register_copy.h"
#include "semantic_lifter.h"
#include "abcd/analysis/regexp.h"

namespace abcd::analysis {
namespace {
using abc::ControlTransfer;
using abc::DecodedInstruction;
using abc::Opcode;

SemanticFailure Fail(SemanticError kind, abc::CodeOffset pc = {}) {
  return {kind, pc};
}

bool SupportsSemantics(abc::ProfileId profile) {
  return abc::HasPinnedRuntimeSemantics(profile);
}

std::variant<SemanticOperation, SemanticFailure> LiftOperation(
    const abc::BodyInstruction& site, std::uint64_t frame_size, PrivateNameUse private_names) {
  const auto& decoded = site.decoded;
  const auto transfer = abc::GetControlTransfer(decoded.opcode);
  if (!transfer) return Fail(SemanticError::kUnsupportedInstruction, site.offset);
  switch (*transfer) {
    case ControlTransfer::kBranch: {
      if (!site.branch_target)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      const auto predicate = LiftBranchCondition(decoded);
      if (const auto* condition = std::get_if<UnaryExpression>(&predicate))
        return BranchOperation{*condition, *site.branch_target};
      if (std::get<BranchError>(predicate) == BranchError::kUnsupportedOpcode) {
        if (const auto evidence = NonExecutable(decoded.opcode)) {
          auto failure = Fail(SemanticError::kNonExecutableInstruction, site.offset);
          failure.non_executable = evidence;
          return failure;
        }
        return Fail(SemanticError::kUnsupportedInstruction, site.offset);
      }
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    }
    case ControlTransfer::kJump:
      if (!site.branch_target)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      return JumpOperation{*site.branch_target};
    case ControlTransfer::kReturn:
      if (decoded.opcode == Opcode::kRETURN)
        return ReturnOperation{ScalarValue{Accumulator{}}};
      if (decoded.opcode == Opcode::kRETURNUNDEFINED)
        return ReturnOperation{ScalarValue{SpecialValue::kUndefined}};
      return Fail(SemanticError::kUnsupportedInstruction, site.offset);
    case ControlTransfer::kThrow:
      if(decoded.opcode==Opcode::kTHROW_PATTERNNONCOERCIBLE_PREF_NONE && !decoded.operand_count)
        return ThrowOperation{ScalarValue{SpecialValue::kUndefined},ThrowKind::kPatternNonCoercible};
      // The const-assignment register only names the binding in the message.
      if(decoded.opcode==Opcode::kTHROW_NOTEXISTS_PREF_NONE && !decoded.operand_count)
        return ThrowOperation{ScalarValue{SpecialValue::kUndefined},ThrowKind::kIntrinsicTypeError};
      if(decoded.opcode==Opcode::kTHROW_CONSTASSIGNMENT_PREF_V8 && decoded.operand_count==1 &&
         decoded.operands[0].kind==abc::OperandKind::kRegister && decoded.operands[0].raw_bits<frame_size)
        return ThrowOperation{ScalarValue{SpecialValue::kUndefined},ThrowKind::kIntrinsicTypeError};
      if (decoded.opcode == Opcode::kTHROW_PREF_NONE) {
        if (decoded.operand_count != 0)
          return Fail(SemanticError::kMalformedInstruction, site.offset);
        return ThrowOperation{ScalarValue{Accumulator{}}};
      }
      return Fail(SemanticError::kUnsupportedInstruction, site.offset);
    case ControlTransfer::kSuspend:
      return Fail(SemanticError::kUnsupportedInstruction, site.offset);
    case ControlTransfer::kFallthrough:
      break;
  }
  if (decoded.opcode == Opcode::kNOP) return NoOperation{};
  if (decoded.opcode == Opcode::kCALLRUNTIME_NOTIFYCONCURRENTRESULT_PREF_NONE) {
    if (decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return ConcurrentNotification{};
  }
  if (decoded.opcode == Opcode::kASYNCFUNCTIONENTER) {
    if (decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return AsyncEnter{};
  }
  if (decoded.opcode == Opcode::kASYNCFUNCTIONRESOLVE_V8 ||
      decoded.opcode == Opcode::kASYNCFUNCTIONREJECT_V8) {
    const auto lifted = LiftCoroutineInstruction(decoded, frame_size);
    const auto* settle = std::get_if<CoroutineTransfer>(&lifted);
    if (!settle)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    switch (settle->kind) {
      case CoroutineTransferKind::kResolve:
        return AsyncSettle{AsyncSettlement::kResolve, settle->state, settle->value};
      case CoroutineTransferKind::kReject:
        return AsyncSettle{AsyncSettlement::kReject, settle->state, settle->value};
      case CoroutineTransferKind::kAwait:
      case CoroutineTransferKind::kSuspend:
        return Fail(SemanticError::kUnsupportedInstruction, site.offset);
    }
  }
  if (decoded.opcode == Opcode::kDEBUGGER) {
    if (decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return DebuggerOperation{};
  }
  if (decoded.opcode == Opcode::kDYNAMICIMPORT) {
    if (decoded.operand_count != 0) return Fail(SemanticError::kMalformedInstruction, site.offset);
    return DynamicImport{};
  }
  if (decoded.opcode == Opcode::kDEPRECATED_DYNAMICIMPORT_PREF_V8) {
    if (decoded.operand_count != 1 || decoded.operands[0].kind != abc::OperandKind::kRegister ||
        decoded.operands[0].raw_bits >= frame_size) return Fail(SemanticError::kMalformedInstruction, site.offset);
    return DynamicImport{abc::RegisterId{static_cast<std::uint32_t>(decoded.operands[0].raw_bits)}};
  }
  if (decoded.opcode == Opcode::kLDNEWTARGET) {
    if (decoded.operand_count != 0) return Fail(SemanticError::kMalformedInstruction, site.offset);
    return NewTargetLoad{};
  }
  if (decoded.opcode == Opcode::kLDTHIS) {
    if (decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return FrameThisLoad{};
  }
  if (decoded.opcode == Opcode::kLDFUNCTION) {
    if (decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return FrameFunctionLoad{};
  }
  if (decoded.opcode == Opcode::kLDSYMBOL) {
    if (decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return SymbolConstructorLoad{};
  }
  if (decoded.opcode == Opcode::kLDGLOBAL) {
    const auto constant = LiftConstantObjectInstruction(decoded);
    const auto* load = std::get_if<ConstantObjectInstruction>(&constant);
    if (!load || load->kind != ConstantObjectKind::kGlobalObject)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return GlobalObjectLoad{};
  }
  const auto lexical = LiftLexicalInstruction(decoded, frame_size);
  if (!std::holds_alternative<LexicalError>(lexical)) {
    return std::visit([&](const auto& value)
        -> std::variant<SemanticOperation, SemanticFailure> {
      using T = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<T, LexicalError>)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      else
        return SemanticOperation{value};
    }, lexical);
  }
  if (std::get<LexicalError>(lexical) != LexicalError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto creation = LiftFunctionCreation(decoded);
  if (const auto* function = std::get_if<FunctionCreation>(&creation))
    return *function;
  if (std::get<CreationError>(creation) != CreationError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto class_creation = LiftClassCreation(decoded);
  if (const auto* created = std::get_if<ClassCreation>(&class_creation)) {
    if (created->parent.value >= frame_size)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return *created;
  }
  if (std::get<CreationError>(class_creation) !=
      CreationError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto defined = LiftDefineInstruction(decoded, frame_size);
  if (const auto* accessor = std::get_if<DefineAccessor>(&defined))
    return *accessor;
  if (const auto* field = std::get_if<DefinePrivateProperty>(&defined)) {
    if (private_names == PrivateNameUse::kRejectUnproved)
      return Fail(SemanticError::kUnprovedPrivateName, site.offset);
    return PrivateNameOperation{*field};
  }
  if (const auto* error = std::get_if<DefineError>(&defined);
      error && *error != DefineError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto module_store = LiftModuleStore(decoded);
  if (const auto* store = std::get_if<ModuleStore>(&module_store)) return *store;
  if (std::get<ModuleStoreError>(module_store) != ModuleStoreError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto constructor = LiftConstructorCall(decoded, frame_size);
  if (const auto* call = std::get_if<ConstructorCall>(&constructor)) return *call;
  if (std::get<ConstructorCallError>(constructor) != ConstructorCallError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto apply = LiftApplyConstructorCall(decoded, frame_size);
  if (const auto* call = std::get_if<ApplyConstructorCall>(&apply)) return *call;
  if (std::get<ConstructorCallError>(apply) != ConstructorCallError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto object = LiftObjectCreation(decoded);
  if (const auto* empty = std::get_if<EmptyObjectCreation>(&object)) return *empty;
  if (const auto* buffered = std::get_if<BufferedObjectCreation>(&object)) return *buffered;
  if (std::get<ObjectCreationError>(object) != ObjectCreationError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto array = LiftArrayCreation(decoded);
  if (const auto* buffered = std::get_if<BufferedArrayCreation>(&array)) return *buffered;
  if (std::get<ArrayCreationError>(array) != ArrayCreationError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto call = LiftOrdinaryCall(decoded, frame_size);
  if (const auto* value = std::get_if<OrdinaryCall>(&call)) return *value;
  if (std::get<CallError>(call) != CallError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto receiver_call = LiftReceiverCall(decoded, frame_size);
  if (const auto* value = std::get_if<ReceiverCall>(&receiver_call)) return *value;
  if (std::get<CallError>(receiver_call) != CallError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto regexp=LiftRegExpLiteral(decoded);
  if(const auto* literal=std::get_if<RegExpLiteral>(&regexp))return StringLoad{literal->pattern,PoolTextKind::kRegExp,literal->flags};
  if(std::get<ScalarError>(regexp)!=ScalarError::kUnsupportedOpcode)return Fail(SemanticError::kMalformedInstruction,site.offset);
  if (decoded.opcode == Opcode::kLDA_STR_ID16 || decoded.opcode == Opcode::kLDBIGINT_ID16) {
    if (!std::holds_alternative<RegisterEffect>(
            LiftRegisterEffect(decoded, frame_size)))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    // Retain the method-relative pool reference; resolve UTF-16 only at the
    // output boundary. Never use a property-name filter for string values.
    return StringLoad{abc::PoolIndex{
        static_cast<std::uint16_t>(decoded.operands.front().raw_bits)},
        decoded.opcode == Opcode::kLDBIGINT_ID16 ? PoolTextKind::kBigInt : PoolTextKind::kString};
  }
  const auto scalar = LiftScalarInstruction(decoded, frame_size);
  if (const auto* assignment = std::get_if<ScalarAssignment>(&scalar))
    return *assignment;
  if (std::get<ScalarError>(scalar) != ScalarError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);

  const auto iterator = LiftIteratorInstruction(decoded, frame_size);
  if (const auto* acquire = std::get_if<AcquireIterator>(&iterator)) return *acquire;
  if (const auto* check = std::get_if<ObjectCheck>(&iterator)) return *check;
  if (const auto* acquire = std::get_if<PropertyIterator>(&iterator)) return *acquire;
  if (const auto* next = std::get_if<NextPropertyName>(&iterator)) return *next;
  if (const auto* error = std::get_if<IteratorError>(&iterator);
      error && *error != IteratorError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto deleted=LiftPropertyDelete(decoded,frame_size);
  if(const auto* op=std::get_if<PropertyDelete>(&deleted))return *op;
  if(std::get<ScalarError>(deleted)!=ScalarError::kUnsupportedOpcode)return Fail(SemanticError::kMalformedInstruction,site.offset);
  const auto object_rest=LiftObjectRest(decoded,frame_size);
  if(const auto* op=std::get_if<ObjectRest>(&object_rest))return *op;
  if(std::get<ScalarError>(object_rest)!=ScalarError::kUnsupportedOpcode)return Fail(SemanticError::kMalformedInstruction,site.offset);
  const auto copied=LiftCopyProperties(decoded,frame_size);
  if(const auto* p=std::get_if<CopyProperties>(&copied))return *p;
  if(std::get<ScalarError>(copied)!=ScalarError::kUnsupportedOpcode)return Fail(SemanticError::kMalformedInstruction,site.offset);
  const auto implicit = LiftThisProperty(decoded,frame_size);
  if(const auto* p=std::get_if<ThisProperty>(&implicit))return *p;
  if(std::get<ThisPropertyError>(implicit)!=ThisPropertyError::kUnsupportedOpcode)return Fail(SemanticError::kMalformedInstruction,site.offset);
  const auto named = LiftNamedRead(decoded, frame_size);
  if (const auto* read = std::get_if<NamedRead>(&named)) return *read;
  if (std::get<NamedReadError>(named) != NamedReadError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto named_write = LiftNamedWrite(decoded, frame_size);
  if (const auto* write = std::get_if<NamedWrite>(&named_write)) return *write;
  if (std::get<NamedWriteError>(named_write) !=
      NamedWriteError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto own_write = LiftOwnWrite(decoded, frame_size);
  if (const auto* write = std::get_if<OwnWrite>(&own_write)) return *write;
  if (std::get<OwnWriteError>(own_write) != OwnWriteError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto computed = LiftComputedOwnWrite(decoded, frame_size);
  if (const auto* operation = std::get_if<ComputedOwnWrite>(&computed)) return *operation;
  if (std::get<OwnWriteError>(computed) != OwnWriteError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto spread = LiftArraySpread(decoded, frame_size);
  if (const auto* operation = std::get_if<ArraySpread>(&spread)) return *operation;
  if (std::get<ArraySpreadError>(spread) != ArraySpreadError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto indexed_write = LiftIndexedWrite(decoded, frame_size);
  if (const auto* write = std::get_if<IndexedWrite>(&indexed_write)) return *write;
  if (std::get<IndexedWriteError>(indexed_write) != IndexedWriteError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto value_write = LiftValueWrite(decoded, frame_size);
  if (const auto* write = std::get_if<ValueWrite>(&value_write)) return *write;
  if (std::get<ValueWriteError>(value_write) !=
      ValueWriteError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto module = LiftModuleLoad(decoded);
  if (const auto* load = std::get_if<ModuleLoad>(&module)) return *load;
  if (std::get<ModuleLoadError>(module) != ModuleLoadError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto hole = LiftHoleInstruction(decoded, frame_size);
  if (const auto* guard = std::get_if<HoleGuard>(&hole)) return *guard;
  if (const auto* load = std::get_if<LoadHole>(&hole)) return *load;
  if (std::get<HoleError>(hole) != HoleError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto super = LiftSuperInstruction(decoded, frame_size);
  if (const auto* forward = std::get_if<SuperForward>(&super)) return *forward;
  if (const auto* range = std::get_if<SuperRange>(&super)) return *range;
  if (const auto* spread = std::get_if<SuperSpread>(&super)) return *spread;
  if (const auto* check = std::get_if<SuperCheck>(&super)) return *check;
  if (const auto* error = std::get_if<SuperError>(&super);
      error && *error != SuperError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto rest = LiftRestArguments(decoded);
  if (const auto* copy = std::get_if<RestCopy>(&rest)) return *copy;
  if (std::get<RestError>(rest) != RestError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto iter_result = LiftIterResult(decoded, frame_size);
  if (const auto* created = std::get_if<IterResult>(&iter_result)) return *created;
  if (std::get<IterResultError>(iter_result) != IterResultError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto global = LiftGlobalAccess(decoded);
  if (const auto* access = std::get_if<GlobalAccess>(&global)) return *access;
  if (std::get<GlobalAccessError>(global) !=
      GlobalAccessError::kUnsupportedOpcode)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  const auto private_property = LiftPrivateProperty(decoded, frame_size);
  if (const auto* error = std::get_if<PrivatePropertyError>(&private_property)) {
    if (*error != PrivatePropertyError::kUnsupportedOpcode)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
  } else {
    // A valid lexical operand does not establish a source private name or
    // distinguish a symbol, function template, accessor, or brand slot.
    if (private_names == PrivateNameUse::kRejectUnproved)
      return Fail(SemanticError::kUnprovedPrivateName, site.offset);
    return std::visit([&](const auto& operation) -> std::variant<SemanticOperation, SemanticFailure> {
      if constexpr (std::is_same_v<std::decay_t<decltype(operation)>, PrivatePropertyError>)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      else
        return PrivateNameOperation{operation};
    }, private_property);
  }
  return Fail(SemanticError::kUnsupportedInstruction, site.offset);
}

SemanticEffects Effects(const SemanticOperation& operation,
                        RegisterEffect registers) {
  SemanticEffects effects;
  effects.normal_registers = registers;
  std::visit(
      [&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, ScalarAssignment>) {
          const auto* atom = std::get_if<ScalarValue>(&value.expression);
          if (atom && std::holds_alternative<EmptyArray>(*atom)) {
            // v7 CREATEEMPTYARRAY calls RuntimeCreateEmptyArray and commits
            // acc without an abrupt-completion check. Fresh identity remains
            // an allocation effect even though the scalar value is compact.
            // Never classify this as a pure copy or duplicate its evaluation.
            effects.normal = LanguageEffect::kAllocation;
          } else if (const auto* intrinsic = std::get_if<UnaryExpression>(&value.expression);
                     intrinsic && (intrinsic->op == UnaryOperator::kTemplateObject ||
                                   intrinsic->op == UnaryOperator::kToPropertyKey)) {
            // Property-key conversion can call a coercion hook and allocate
            // its string result. Any effects before a throw remain observable.
            effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                LanguageEffect::kUserCode | LanguageEffect::kAllocation;
            effects.before_throw = effects.normal;
            effects.exceptional = ExceptionalCompletion::kMayThrow;
          } else if (std::holds_alternative<PropertyRead>(value.expression)) {
            effects.normal = LanguageEffect::kHeapRead |
                             LanguageEffect::kUserCode;
            effects.before_throw = effects.normal;
            effects.exceptional = ExceptionalCompletion::kMayThrow;
          } else if (value.completion == CompletionEffect::kMayThrow) {
            effects.normal = LanguageEffect::kUserCode;
            effects.before_throw = effects.normal;
            effects.exceptional = ExceptionalCompletion::kMayThrow;
          }
        } else if constexpr (std::is_same_v<T, ConcurrentNotification>) {
          effects.normal = LanguageEffect::kConcurrentNotification | LanguageEffect::kUserCode;
        } else if constexpr (std::is_same_v<T, AsyncEnter>) {
          // Pinned RuntimeAsyncFunctionEnter uses the retained intrinsic,
          // not a lookup or call of the application-visible Promise binding.
          effects.normal = LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, AsyncSettle>) {
          // RuntimeAsyncFunctionResolveOrReject creates resolving functions
          // on EVERY invocation and returns the retained promise. Resolving
          // can synchronously read then; rejection can notify the host. Keep
          // both ordered and fallible, including effects before a throw.
          effects.normal = LanguageEffect::kAllocation |
                           LanguageEffect::kHeapRead |
                           LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, LexicalLoad>) {
          // Pinned interpreter-inl.cpp LDLEXVAR: raw cell read, no user
          // getter and no TDZ check. Bounds and Hole proof are separate.
          effects.normal = LanguageEffect::kEnvironmentRead |
                           LanguageEffect::kLexicalRead;
        } else if constexpr (std::is_same_v<T, LexicalStore>) {
          effects.normal = LanguageEffect::kEnvironmentRead |
                           LanguageEffect::kLexicalWrite;
        } else if constexpr (std::is_same_v<T, PushEnvironment>) {
          // NEWLEXENV installs env/acc only after successful allocation.
          // Its new cells contain Hole; env identity is not a JS value.
          effects.before_throw = LanguageEffect::kEnvironmentRead |
                                 LanguageEffect::kAllocation;
          effects.normal = effects.before_throw |
                           LanguageEffect::kEnvironmentWrite;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
          // RuntimeNewLexicalEnv allocates internal Hole-filled storage; it
          // invokes no language conversion, property access or user callback.
          // This does not make allocation, environment commit or cell initial-
          // ization one action. Resource policy is applied by the source owner.
          effects.exception_cause = ExceptionCause::kResourceExhaustion;
        } else if constexpr (std::is_same_v<T, PopEnvironment>) {
          effects.normal = LanguageEffect::kEnvironmentRead |
                           LanguageEffect::kEnvironmentWrite;
        } else if constexpr (std::is_same_v<T, PrivateNameOperation> || std::is_same_v<T, BoundPrivateField> ||
                             std::is_same_v<T, CreatePrivateNames>) {
          // Pinned runtime_stubs-inl.h. Creation can initialize some slots
          // before it fails. Reads, writes and membership can reach accessors
          // or proxy prototype queries before their receiver is proved.
          effects.normal = LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalRead;
          const bool creates = [&] {
            if constexpr (std::is_same_v<T, PrivateNameOperation>)
              return std::holds_alternative<CreatePrivateNames>(value);
            return std::is_same_v<T, CreatePrivateNames>;
          }();
          if (creates) {
            effects.normal = effects.normal | LanguageEffect::kAllocation | LanguageEffect::kLexicalWrite;
          } else {
            effects.normal = effects.normal | LanguageEffect::kHeapRead |
                LanguageEffect::kHeapWrite | LanguageEffect::kUserCode | LanguageEffect::kAllocation;
          }
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, CurrentEnvironment>) {
          effects.normal = LanguageEffect::kEnvironmentRead;
        } else if constexpr (std::is_same_v<T, PushSendableEnvironment>) {
          // OH7 RuntimeNewSendableEnv parents a Hole-filled shared allocation
          // from the current module. Both interpreters publish the new head
          // and write acc only after checking the allocation's result.
          effects.before_throw = LanguageEffect::kAllocation |
                                 LanguageEffect::kModuleRead;
          effects.normal = effects.before_throw | LanguageEffect::kModuleWrite;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
          effects.exception_cause = ExceptionCause::kResourceExhaustion;
        } else if constexpr (std::is_same_v<T, SendableLoad>) {
          // These raw slot accesses have no TDZ guard or language dispatch.
          // Module identity, parent depth and slot bounds need separate proof.
          effects.normal = LanguageEffect::kModuleRead | LanguageEffect::kLexicalRead;
        } else if constexpr (std::is_same_v<T, SendableStore>) {
          effects.normal = LanguageEffect::kModuleRead | LanguageEffect::kLexicalWrite;
        } else if constexpr (std::is_same_v<T, SendableClassLoad>) {
          effects.normal = LanguageEffect::kEnvironmentRead;
        } else if constexpr (std::is_same_v<T, ClassCreation>) {
          // Pinned RuntimeCreateClassWithBuffer and
          // RuntimeSetClassInheritanceRelationship capture env/module and
          // may invoke a parent.prototype getter. Only normal completion
          // commits acc; no fresh-class or pure-allocation shortcut here.
          effects.normal = LanguageEffect::kEnvironmentRead |
                           LanguageEffect::kModuleRead |
                           LanguageEffect::kHeapRead |
                           LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode |
                           LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, FunctionCreation>) {
          // Conservative effects until target attributes are resolved.
          // Ordinary and sendable creation differ in capture; this does not
          // authorize either wrapper or deduplication of dynamic allocations.
          effects.normal = LanguageEffect::kEnvironmentRead |
                           LanguageEffect::kModuleRead |
                           LanguageEffect::kHeapRead |
                           LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, EmptyObjectCreation> ||
                             std::is_same_v<T, IterResult> ||
                             std::is_same_v<T, BufferedArrayCreation> ||
                             std::is_same_v<T, BufferedObjectCreation>) {
          effects.normal = LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ApplyConstructorCall>) {
          // RuntimeNewObjApply first copies JSArray indices to a TaggedArray,
          // then constructs with func as newTarget. Index getters can throw.
          effects.normal = LanguageEffect::kAllocation | LanguageEffect::kHeapRead |
                           LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, OrdinaryCall> ||
                             std::is_same_v<T, ReceiverCall> ||
                             std::is_same_v<T, ConstructorCall>) {
          effects.normal = LanguageEffect::kHeapRead |
                           LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
          if constexpr (std::is_same_v<T, ReceiverCall>) {
            // RuntimeCallSpread / RuntimeGetCallSpreadArgs acquire the array's
            // iterator before extraction. Raw APPLY never means a pure copy.
            if (value.form == CallArgumentForm::kApplyArray)
              effects.normal = effects.normal | LanguageEffect::kAllocation;
          }
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, SuperForward> || std::is_same_v<T, SuperRange> || std::is_same_v<T, SuperSpread>) {
          // Range uses invocation context; spread additionally reads the
          // current constructor from acc and its argument array from a register.
          // Both obtain newTarget from the invocation. Parent lookup/argument
          // handling and user construction may throw after effects; only normal
          // completion commits acc. Receiver initialization is a later protocol.
          effects.normal = LanguageEffect::kHeapRead |
                           LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode |
                           LanguageEffect::kAllocation;
          if constexpr (std::is_same_v<T, SuperForward>)
            effects.normal = effects.normal | LanguageEffect::kArgumentsRead;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ThrowOperation>) {
          // Pinned interpreter THROW_PREF_NONE passes acc to Throw and jumps
          // directly to exception dispatch. No coercion, normal destination,
          // or fallthrough may be invented; SSA still checks the value read.
          if(ThrowsIntrinsicTypeError(value.kind))effects.before_throw=LanguageEffect::kAllocation;
          effects.exceptional = ExceptionalCompletion::kAlwaysThrow;
        } else if constexpr (std::is_same_v<T, AwaitValue> || std::is_same_v<T, YieldValue>) {
          effects.normal = LanguageEffect::kSuspension |
                           LanguageEffect::kUserCode |
                           LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ArrayPatternOperation>) {
          // GetIterator/@@iterator, next() calls, done/value getters and
          // return() all run user code; every step may throw.
          effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode | LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, PropertyIterator> ||
                             std::is_same_v<T, NextPropertyName> || std::is_same_v<T, AcquireIterator>) {
          // Pinned enumeration may run proxy traps. Iterator acquisition can
          // run getters and call the selected method; async acquisition can
          // also allocate an async-from-sync wrapper. These effects precede
          // Commit even on failure. The opcode itself does not suspend.
          effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode | LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, PropertyDelete>) {
          effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode | LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, DynamicImport>) {
          // RuntimeStubs::RuntimeDynamicImport queues the retained specifier;
          // BuiltinsPromiseJob::DynamicImportJob performs conversion/loading.
          // Conservative callback bounds retain ordering; publication gates the
          // approved difference in conversion timing, never duplicates a job.
          effects.normal = LanguageEffect::kAllocation | LanguageEffect::kModuleRead |
              LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
          // Conversion/loading rejects the retained promise, not this frame.
          // Only promise/job allocation can fail before its successful Commit.
          effects.before_throw = LanguageEffect::kAllocation;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, NewTargetLoad>) {
          // Observe the invocation frame even when unused: the V7 AOT-path
          // premise must not disappear through pure-value elimination.
          effects.normal = LanguageEffect::kArgumentsRead;
        } else if constexpr (std::is_same_v<T, StringLoad>) {
          if (value.kind != PoolTextKind::kString) {
            effects.normal = LanguageEffect::kAllocation;
            effects.before_throw = effects.normal;
            effects.exceptional = ExceptionalCompletion::kMayThrow;
          }
        } else if constexpr (std::is_same_v<T, CopyProperties> || std::is_same_v<T, ObjectRest>) {
          effects.normal=LanguageEffect::kHeapRead|LanguageEffect::kHeapWrite|LanguageEffect::kUserCode|LanguageEffect::kAllocation;
          effects.before_throw=effects.normal;effects.exceptional=ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ThisProperty>) {
          effects.normal = (WritesThisProperty(value.kind)?LanguageEffect::kHeapWrite:LanguageEffect::kHeapRead)|LanguageEffect::kUserCode;
          effects.before_throw=effects.normal;effects.exceptional=ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, NamedRead>) {
          effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kUserCode;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, DefineAccessor>) {
          // ToPropertyKey may execute user code. Naming accessors and defining
          // the descriptor can mutate heap state before an abrupt completion.
          effects.normal = LanguageEffect::kHeapRead |
                           LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode |
                           LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ArraySpread>) {
          effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode | LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, IndexedWrite> || std::is_same_v<T, ComputedOwnWrite>) {
          // Own-index definition may inspect descriptors/array length, invoke
          // a proxy and allocate storage before success or abrupt completion.
          effects.normal = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode | LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, NamedWrite> ||
                             std::is_same_v<T, OwnWrite> ||
                             std::is_same_v<T, ValueWrite>) {
          effects.normal = LanguageEffect::kHeapWrite |
                           LanguageEffect::kUserCode;
          if constexpr (std::is_same_v<T, OwnWrite>) {
            if (value.name_setting != PropertyNameSetting::kNone)
              effects.normal = effects.normal | LanguageEffect::kHeapRead | LanguageEffect::kAllocation;
          }
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ModuleLoad>) {
          effects.normal = ModuleReadEffects(value.loading);
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, ModuleStore>) {
          effects.normal = LanguageEffect::kModuleWrite;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, RestCopy> ||
                             std::is_same_v<T, ArgumentSnapshot>) {
          effects.normal = LanguageEffect::kArgumentsRead |
                           LanguageEffect::kAllocation;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, SuperCheck>) {
          switch (value.kind) {
            case SuperCheckKind::kRequireInitialized:
            case SuperCheckKind::kRequireUninitialized:
              effects.normal = LanguageEffect::kGuard;
              effects.before_throw = effects.normal;
              effects.exceptional = ExceptionalCompletion::kMayThrow;
              break;
            case SuperCheckKind::kNoop:
              break;
          }
        } else if constexpr (std::is_same_v<T, HoleGuard> || std::is_same_v<T, ObjectCheck>) {
          effects.normal = LanguageEffect::kGuard;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else if constexpr (std::is_same_v<T, DebuggerOperation>) {
          effects.normal = LanguageEffect::kDebugger;
        } else if constexpr (std::is_same_v<T, GlobalAccess>) {
          effects.normal = LanguageEffect::kGlobalAccess |
                           LanguageEffect::kUserCode;
          effects.before_throw = effects.normal;
          effects.exceptional = ExceptionalCompletion::kMayThrow;
        } else {
          static_assert(std::is_same_v<T, NoOperation> ||
                        std::is_same_v<T, LoadHole> ||
                        std::is_same_v<T, GlobalObjectLoad> ||
                        std::is_same_v<T, SymbolConstructorLoad> ||
                        std::is_same_v<T, FrameThisLoad> ||
                        std::is_same_v<T, FrameFunctionLoad> ||
                        std::is_same_v<T, BranchOperation> ||
                        std::is_same_v<T, JumpOperation> ||
                        std::is_same_v<T, ReturnOperation>);
        }
      },
      operation);
  return effects;
}
}  // namespace

bool AcceptsPatternRecordCopy(const SemanticOperation& operation) {
  return detail::RegisterTransport(operation);
}
bool AcceptsPropertyEnumerator(const SemanticOperation& operation) {
  return std::holds_alternative<NextPropertyName>(operation) || detail::RegisterTransport(operation);
}

InstructionLift LiftSemanticInstruction(const abc::BodyInstruction& site,
                                        abc::ProfileId profile,
                                        std::uint64_t frame_size,
                                        const abc::FrameLayout* frame,
                                        PrivateNameUse private_names) {
  if (!SupportsSemantics(profile))
    return Fail(SemanticError::kUnsupportedProfile, site.offset);
  if (site.decoded.opcode == Opcode::kCREATEGENERATOROBJ_V8 ||
      site.decoded.opcode == Opcode::kCREATEASYNCGENERATOROBJ_V8) {
    // Generator creation is owned by the callable's normalization proof.
    // Retain a typed gap without admitting the raw object as a source value.
    const auto registers = abc::GetRegisterAccesses(site.decoded, frame_size);
    if (!std::holds_alternative<abc::RegisterAccesses>(registers))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    return Fail(SemanticError::kUnnormalizedGeneratorEntry, site.offset);
  }
  if (site.decoded.opcode == Opcode::kGETUNMAPPEDARGS) {
    if (site.decoded.operand_count != 0)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    if (!frame) return Fail(SemanticError::kUnsupportedInstruction, site.offset);
    if (frame->registers != frame_size)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    const auto built = ArgumentWindow::Build(*frame);
    const auto* window = std::get_if<ArgumentWindow>(&built);
    if (!window) return Fail(SemanticError::kMalformedInstruction, site.offset);
    RegisterEffect registers;
    registers.range = RegisterRange{window->First(), window->Count()};
    registers.write = Accumulator{};
    SemanticOperation snapshot = ArgumentSnapshot{*window};
    return SemanticInstruction{site.offset, snapshot, Effects(snapshot, registers)};
  }
  auto operation = LiftOperation(site, frame_size, private_names);
  if (const auto* failure = std::get_if<SemanticFailure>(&operation)) return *failure;
  const auto registers = LiftRegisterEffect(site.decoded, frame_size);
  if (const auto* error = std::get_if<ScalarError>(&registers))
    return Fail(*error == ScalarError::kUnsupportedOpcode
                    ? SemanticError::kUnsupportedInstruction
                    : SemanticError::kMalformedInstruction, site.offset);
  auto semantic = std::get<SemanticOperation>(std::move(operation));
  auto effects = Effects(semantic, std::get<RegisterEffect>(registers));
  return SemanticInstruction{site.offset, std::move(semantic), effects};
}

InstructionLift detail::SemanticLifter::Lift(const abc::BodyInstruction& site) {
  if (!SupportsSemantics(profile_))
    return Fail(SemanticError::kUnsupportedProfile, site.offset);
  if (next_pattern_ < patterns_.size() && patterns_[next_pattern_].pc < site.offset)
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  if (next_pattern_ < patterns_.size() && patterns_[next_pattern_].pc == site.offset) {
    // The certified first instruction also carries the normalized control edge.
    // Its register effects are replaced by those of the protocol operation.
    const auto& pattern = patterns_[next_pattern_++];
    const auto opcode = site.decoded.opcode;
    const bool acquire = pattern.action == PatternAction::kAcquire;
    if (pattern.record.value >= frame_size_ || pattern.anchor != opcode ||
        (pattern.fallback && pattern.action != PatternAction::kStep) ||
        site.branch_target || abc::GetControlTransfer(opcode) != ControlTransfer::kFallthrough ||
        (acquire && opcode != Opcode::kGETITERATOR_IMM8 && opcode != Opcode::kGETITERATOR_IMM16))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    SemanticOperation operation = ArrayPatternOperation{pattern.action,
        acquire ? ScalarSlot{Accumulator{}} : ScalarSlot{pattern.record}, pattern.fallback};
    RegisterEffect registers;
    if (acquire) registers.reads[registers.read_count++] = Accumulator{};
    else registers.reads[registers.read_count++] = pattern.record;
    if (pattern.action != PatternAction::kClose) registers.write = Accumulator{};
    const auto effects = Effects(operation, registers);
    return SemanticInstruction{site.offset, std::move(operation), effects};
  }
  if (!yields_.empty()) {
    // Async generator source awaits and intrinsic yields share this lifter.
    // Certificates cannot claim the same normalized instruction.
    if ((next_yield_ < yields_.size() && yields_[next_yield_].pc < site.offset) ||
        (next_yield_mode_ < yields_.size() && yields_[next_yield_mode_].mode_pc && *yields_[next_yield_mode_].mode_pc < site.offset))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    while (next_yield_capture_ < yields_.size() && !yields_[next_yield_capture_].return_test_capture)
      ++next_yield_capture_;
    if (next_yield_capture_ < yields_.size() && *yields_[next_yield_capture_].return_test_capture <= site.offset) {
      const auto& yielded = yields_[next_yield_capture_];
      const auto lifted = LiftScalarInstruction(site.decoded, frame_size_);
      const auto* copy = std::get_if<ScalarAssignment>(&lifted);
      const auto* input = copy ? std::get_if<ScalarValue>(&copy->expression) : nullptr;
      if (*yielded.return_test_capture != site.offset || !yielded.origin.return_route ||
          !yielded.mode_pc || *yielded.mode_pc >= site.offset || next_yield_capture_ >= next_yield_mode_ ||
          !input || !std::holds_alternative<Accumulator>(*input) ||
          !std::holds_alternative<abc::RegisterId>(copy->destination) || copy->completion != CompletionEffect::kNormal)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      ++next_yield_capture_;
      // Only original RETURN selects this arm. The source resume-mode slot
      // models NEXT, so its synthetic comparison result cannot feed cleanup.
      SemanticOperation operation = ScalarAssignment{copy->destination, ScalarValue{SpecialValue::kTrue}};
      RegisterEffect registers; registers.write = copy->destination;
      const auto effects = Effects(operation, registers);
      return SemanticInstruction{site.offset, std::move(operation), effects};
    }
    if (next_yield_ < yields_.size() && yields_[next_yield_].pc == site.offset) {
      const auto& yielded = yields_[next_yield_];
      if ((next_await_ < awaits_.size() && awaits_[next_await_].pc == site.offset) ||
          (next_mode_ < awaits_.size() && awaits_[next_mode_].mode_pc == site.offset))
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      if (yielded.origin.form == YieldForm::kDelegate) {
        const auto opcode = site.decoded.opcode;
        const bool asynchronous = yielded.origin.execution == YieldExecution::kAsynchronous;
        const bool acquisition = asynchronous ? opcode == abc::Opcode::kGETASYNCITERATOR_IMM8 :
            opcode == abc::Opcode::kGETITERATOR_IMM8 || opcode == abc::Opcode::kGETITERATOR_IMM16;
        if (next_yield_ != next_yield_mode_ || yielded.mode_pc || !yielded.origin.private_registers ||
            yielded.origin.return_route || yielded.origin.awaited_rejections || !acquisition ||
            (yielded.origin.return_iterator && (!asynchronous || *yielded.origin.return_iterator >= yielded.origin.create)) ||
            (asynchronous && !std::holds_alternative<DelegateErasedDefinitions>(*yielded.origin.private_registers)))
          return Fail(SemanticError::kMalformedInstruction, site.offset);
        ++next_yield_; ++next_yield_mode_;
        SemanticOperation operation = YieldValue{Accumulator{}, yielded.origin};
        RegisterEffect registers; registers.reads[registers.read_count++] = Accumulator{}; registers.write = Accumulator{};
        const auto effects = Effects(operation, registers);
        return SemanticInstruction{site.offset, std::move(operation), effects};
      }
      if (yielded.origin.return_iterator) return Fail(SemanticError::kMalformedInstruction, site.offset);
      if (yielded.origin.execution == YieldExecution::kAsynchronous) {
        if (yielded.origin.form != YieldForm::kDirect || !yielded.origin.private_registers || !yielded.origin.awaited_rejections ||
            next_yield_ != next_yield_mode_ || !yielded.mode_pc || *yielded.mode_pc <= yielded.pc ||
            (next_yield_ + 1 < yields_.size() && yields_[next_yield_ + 1].pc <= *yielded.mode_pc) ||
            site.decoded.opcode != abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8 || site.decoded.operand_count != 1 ||
            site.decoded.operands[0].kind != abc::OperandKind::kRegister ||
            site.decoded.operands[0].raw_bits != yielded.origin.state.value || yielded.origin.state.value >= frame_size_)
          return Fail(SemanticError::kMalformedInstruction, site.offset);
        ++next_yield_;
        SemanticOperation operation = YieldValue{Accumulator{}, yielded.origin};
        RegisterEffect registers; registers.reads[registers.read_count++] = Accumulator{}; registers.write = Accumulator{};
        const auto effects = Effects(operation, registers);
        return SemanticInstruction{site.offset, std::move(operation), effects};
      }
      if (yielded.origin.execution != YieldExecution::kSynchronous || yielded.origin.awaited_rejections)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      if (yielded.origin.form != YieldForm::kDirect || yielded.origin.private_registers ||
          next_yield_ != next_yield_mode_ || (!yielded.mode_pc || *yielded.mode_pc <= yielded.pc) ||
          (next_yield_ + 1 < yields_.size() && yields_[next_yield_ + 1].pc <= *yielded.mode_pc) ||
          site.decoded.opcode != abc::Opcode::kCREATEITERRESULTOBJ_V8_V8 || site.decoded.operand_count != 2 ||
          site.decoded.operands[0].kind != abc::OperandKind::kRegister ||
          site.decoded.operands[0].raw_bits != yielded.origin.value.value || yielded.origin.value.value >= frame_size_)
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      ++next_yield_;
      SemanticOperation operation = YieldValue{yielded.origin.value, yielded.origin};
      RegisterEffect registers;
      registers.reads[registers.read_count++] = yielded.origin.value; registers.write = Accumulator{};
      const auto effects = Effects(operation, registers);
      return SemanticInstruction{site.offset, std::move(operation), effects};
    }
    if (next_yield_mode_ < yields_.size() && yields_[next_yield_mode_].mode_pc == site.offset) {
      if (next_yield_mode_ >= next_yield_ || site.decoded.opcode != abc::Opcode::kGETRESUMEMODE ||
          (next_await_ < awaits_.size() && awaits_[next_await_].pc == site.offset) ||
          (next_mode_ < awaits_.size() && awaits_[next_mode_].mode_pc == site.offset))
        return Fail(SemanticError::kMalformedInstruction, site.offset);
      ++next_yield_mode_;
      SemanticOperation operation = ScalarAssignment{Accumulator{}, ScalarValue{IntegerLiteral{
          static_cast<std::int32_t>(CoroutineResumeMode::kNext)}}};
      RegisterEffect registers; registers.write = Accumulator{};
      const auto effects = Effects(operation, registers);
      return SemanticInstruction{site.offset, std::move(operation), effects};
    }
  }
  if ((next_mode_ < awaits_.size() &&
       awaits_[next_mode_].mode_pc < site.offset) ||
      (next_await_ < awaits_.size() &&
       awaits_[next_await_].pc < site.offset))
    return Fail(SemanticError::kMalformedInstruction, site.offset);
  if (next_mode_ < awaits_.size() &&
      awaits_[next_mode_].mode_pc == site.offset) {
    if (next_mode_ >= next_await_)
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    ++next_mode_;
    const auto lifted = LiftCoroutineInstruction(site.decoded, frame_size_);
    const auto* read = std::get_if<CoroutineRead>(&lifted);
    if (!read || read->kind != CoroutineReadKind::kResumeMode ||
        !std::holds_alternative<Accumulator>(read->state))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    // Rejection leaves through the native await's exception edge. Only its
    // normal continuation reaches this exact NEXT mode definition.
    SemanticOperation operation = ScalarAssignment{
        Accumulator{}, ScalarValue{IntegerLiteral{
            static_cast<std::int32_t>(CoroutineResumeMode::kNext)}}};
    RegisterEffect registers;
    registers.write = Accumulator{};
    const auto effects = Effects(operation, registers);
    return SemanticInstruction{site.offset, std::move(operation), effects};
  }
  if (next_await_ < awaits_.size() &&
      awaits_[next_await_].pc == site.offset) {
    const auto& awaited = awaits_[next_await_];
    if (next_mode_ != next_await_ || awaited.mode_pc <= awaited.pc ||
        (next_await_ + 1 < awaits_.size() &&
         awaits_[next_await_ + 1].pc <= awaited.mode_pc))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    ++next_await_;
    const auto lifted = LiftCoroutineInstruction(site.decoded, frame_size_);
    const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
    const auto* state = transfer
        ? std::get_if<abc::RegisterId>(&transfer->state) : nullptr;
    if (!transfer || transfer->kind != CoroutineTransferKind::kAwait ||
        !state || *state != awaited.origin.state ||
        !std::holds_alternative<Accumulator>(transfer->value))
      return Fail(SemanticError::kMalformedInstruction, site.offset);
    // Normal and exception SSA must consume these source effects, not the
    // raw opcode's discarded private-state operand. Owner proof is separate.
    SemanticOperation operation = AwaitValue{Accumulator{}, awaited.origin};
    RegisterEffect registers;
    registers.reads[registers.read_count++] = Accumulator{};
    registers.write = Accumulator{};
    const auto effects = Effects(operation, registers);
    return SemanticInstruction{site.offset, std::move(operation), effects};
  }
  if (!private_installations_.empty() && private_installations_.front().pc <= site.offset) {
    const auto& fact = private_installations_.front();
    if (fact.pc != site.offset || private_names_ != PrivateNameUse::kRejectUnproved)
      return Fail(SemanticError::kPrivateInstallationPremise, fact.pc);
    auto lifted = LiftSemanticInstruction(site, profile_, frame_size_, frame_, PrivateNameUse::kObserve);
    auto* instruction = std::get_if<SemanticInstruction>(&lifted);
    if (!instruction) return lifted;
    const auto* installation = PrivateInstallation(instruction->operation);
    if (!installation || *installation != fact.operation)
      return Fail(SemanticError::kPrivateInstallationPremise, site.offset);
    // Preserve the original exceptional effects and unchanged accumulator.
    instruction->operation = fact.operation;
    private_installations_ = private_installations_.subspan(1);
    return std::move(*instruction);
  }
  if (private_fields_.empty() || site.offset < private_fields_.front().pc)
    return LiftSemanticInstruction(site, profile_, frame_size_, frame_, private_names_);
  const auto& fact = private_fields_.front();
  if (fact.pc < site.offset) return Fail(SemanticError::kPrivateFieldPremise, fact.pc);
  if (private_names_ != PrivateNameUse::kRejectUnproved)
    return Fail(SemanticError::kPrivateFieldPremise, site.offset);
  auto lifted = LiftSemanticInstruction(site, profile_, frame_size_, frame_, PrivateNameUse::kObserve);
  auto* instruction = std::get_if<SemanticInstruction>(&lifted);
  if (!instruction) return lifted;
  const auto* operation = std::get_if<PrivateNameOperation>(&instruction->operation);
  if (!operation) return Fail(SemanticError::kPrivateFieldPremise, site.offset);
  const auto bind = [&](std::uint16_t level, std::uint16_t slot,
                        std::optional<abc::RegisterId> object) -> InstructionLift {
    if (level != fact.address.depth.value || slot != fact.address.slot.value)
      return Fail(SemanticError::kPrivateFieldPremise, site.offset);
    // Refine identity only. Keep the raw operation's reads, write, effects
    // and throw state until the source destination proves compatible behavior.
    instruction->operation = BoundPrivateField{fact.field, fact.address, fact.action, object};
    private_fields_ = private_fields_.subspan(1);
    return std::move(*instruction);
  };
  switch (fact.action) {
    case PrivateFieldAction::kRead:
      if (const auto* load = std::get_if<PrivateLoad>(operation))
        return bind(load->name.level, load->name.slot, {});
      break;
    case PrivateFieldAction::kWrite:
      if (const auto* store = std::get_if<PrivateStore>(operation))
        return bind(store->name.level, store->name.slot, store->object);
      break;
    case PrivateFieldAction::kHas:
      if (const auto* has = std::get_if<PrivateHas>(operation))
        return bind(has->name.level, has->name.slot, {});
      break;
    case PrivateFieldAction::kDefine:
      if (const auto* define = std::get_if<DefinePrivateProperty>(operation))
        return bind(define->lexical_level, define->lexical_slot, define->object);
      break;
  }
  return Fail(SemanticError::kPrivateFieldPremise, site.offset);
}

namespace {
SemanticResult BuildNormalSemanticMethod(const abc::MethodBody& body,
                                   abc::ProfileId profile,
                                   std::uint64_t frame_size,
                                   SemanticBudget budget,
                                   std::span<const AwaitSite> awaits,
                                   const abc::FrameLayout* frame, PrivateNameUse private_names,
                                   std::span<const PrivateFieldSite> private_fields = {},
                                   std::span<const PrivateInstallationSite> private_installations = {}) {
  if (!SupportsSemantics(profile))
    return Fail(SemanticError::kUnsupportedProfile);
  if (!body.tries.empty() || !body.handlers.empty())
    return Fail(SemanticError::kExceptionRegions);
  auto built = BuildNormalFlow(body, {budget.bytes});
  if (const auto* failure = std::get_if<FlowFailure>(&built))
    return Fail(failure->kind == FlowError::kResourceLimit
                    ? SemanticError::kResourceLimit
                    : SemanticError::kFlow,
                failure->offset);
  auto flow = std::get<NormalFlow>(std::move(built));
  const auto graph_bytes = flow.blocks.capacity() * sizeof(FlowBlock);
  if (graph_bytes > budget.bytes)
    return Fail(SemanticError::kResourceLimit);
  if (body.instructions.size() > budget.work)
    return SemanticFailure{SemanticError::kSsa, {}, SsaError::kWorkLimit};
  IdfQuota quota{budget.work - body.instructions.size()};
  try {
  const auto available = budget.bytes - graph_bytes;
  if (body.instructions.size() > available / sizeof(SemanticInstruction))
    return Fail(SemanticError::kResourceLimit);
  std::vector<SemanticInstruction> instructions;
  instructions.reserve(body.instructions.size());
  if (instructions.capacity() > available / sizeof(SemanticInstruction))
    return Fail(SemanticError::kResourceLimit);
  // Lift once before SSA. The exact same typed normal effects drive def/use,
  // renaming and subsequent source validation; future recovered operations
  // must not silently revert to the original VM operand effects in SSA.
  detail::SemanticLifter lifter{profile, frame_size, awaits, frame, {}, {}, private_names, private_fields,
      private_installations};
  for (const auto& site : body.instructions) {
    auto lifted = lifter.Lift(site);
    if (auto* failure = std::get_if<SemanticFailure>(&lifted)) {
      if (failure->kind == SemanticError::kUnnormalizedGeneratorEntry) {
        failure->allocated_bytes = graph_bytes + instructions.capacity() * sizeof(SemanticInstruction);
        failure->work_units = instructions.size() + 1;
      }
      return *failure;
    }
    instructions.push_back(std::get<SemanticInstruction>(std::move(lifted)));
  }
  if (const auto unused = lifter.UnusedPrivatePremise()) return *unused;
  if (!lifter.Complete())
    return Fail(SemanticError::kMalformedInstruction);
  const auto instruction_bytes =
      instructions.capacity() * sizeof(SemanticInstruction);
  auto renamed = RegisterSsa::Build(
      body, flow, frame_size, quota, {available - instruction_bytes}, instructions);
  if (auto* ssa = std::get_if<RegisterSsa>(&renamed)) {
    const auto ssa_bytes = ssa->AllocatedBytes();
    if (ssa_bytes > available - instruction_bytes)
      return Fail(SemanticError::kResourceLimit);
    return SemanticMethod{std::move(instructions), std::move(flow),
                          std::move(*ssa), graph_bytes + ssa_bytes +
                              instruction_bytes};
  }
  return std::visit([](const auto& failure) -> SemanticFailure {
    using T = std::decay_t<decltype(failure)>;
    if constexpr (std::is_same_v<T, RegisterSsa>) {
      std::terminate();
    } else if constexpr (std::is_same_v<T, RegisterUseFailure>) {
      return {failure.kind == RegisterUseError::kResourceLimit
                  ? SemanticError::kResourceLimit : SemanticError::kSsa,
              failure.offset, failure};
    } else {
      return {failure == T::kResourceLimit ? SemanticError::kResourceLimit
                                           : SemanticError::kSsa,
              {}, failure};
    }
  }, renamed);
  } catch (const std::bad_alloc&) {
    return Fail(SemanticError::kResourceLimit);
  } catch (const std::length_error&) {
    return Fail(SemanticError::kResourceLimit);
  }
}
}  // namespace

SemanticResult BuildSemanticMethod(const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size, SemanticBudget budget, std::span<const AwaitSite> awaits,
    const abc::FrameLayout* frame, std::span<const PrivateFieldSite> private_fields,
    std::span<const PrivateInstallationSite> private_installations) {
  return BuildNormalSemanticMethod(body, profile, frame_size, budget, awaits, frame,
      PrivateNameUse::kRejectUnproved, private_fields, private_installations);
}

SemanticResult BuildCaptureSemanticMethod(const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size, SemanticBudget budget) {
  return BuildNormalSemanticMethod(body, profile, frame_size, budget, {}, nullptr,
      PrivateNameUse::kObserve);
}
}  // namespace abcd::analysis

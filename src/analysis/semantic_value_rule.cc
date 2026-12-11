// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "register_value_rule.h"

#include <type_traits>

#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis::detail {
std::variant<ValueRule, ScalarError> DescribeRegisterValue(
    const SemanticInstruction& instruction, CallResultValues calls, FrameReceiver receiver, ArithmeticSemantics arithmetic, GlobalReadValues globals) {
  if (!instruction.effects.normal_registers.write)
    return ScalarError::kMalformedInstruction;
  // This is the typed counterpart of the decoded rule boundary. Preserve its
  // conservative facts; adding a new IR alternative must require review here,
  // not default to Language or silently re-read its original opcode.
  return std::visit([calls, receiver, arithmetic, globals](const auto& operation)
      -> std::variant<ValueRule, ScalarError> {
    using T = std::decay_t<decltype(operation)>;
    if constexpr (std::is_same_v<T, ScalarAssignment>) {
      return DescribeScalarValue(operation, arithmetic);
    } else if constexpr (std::is_same_v<T, PropertyIterator>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::PropertyEnumerator()};
    } else if constexpr (std::is_same_v<T, NextPropertyName>) {
      // Proxy slow keys in the pinned runtime are not proved String-only.
      // Exhaustion is Undefined; protocol ownership is checked separately.
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
    } else if constexpr (std::is_same_v<T, AcquireIterator>) {
      return IteratorAcquisitionRule(operation.mode, calls);
    } else if constexpr (std::is_same_v<T, PropertyDelete>) {
      return ValueRule{ValueRuleKind::kFixed,ValueKinds::Boolean()};
    } else if constexpr (std::is_same_v<T, ArrayPatternOperation>) {
      // The acquisition record is internal; a step yields a Language element.
      if (operation.action == PatternAction::kAcquire)
        return ValueRule{ValueRuleKind::kFixed, ValueKinds::PatternRecord()};
      // IteratorValue of an object result, or undefined once done.
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
    } else if constexpr (std::is_same_v<T, NamedRead> ||
                         std::is_same_v<T, AwaitValue> || std::is_same_v<T, YieldValue>) {
      return ValueRule{ValueRuleKind::kLanguageOperation, {}};
    } else if constexpr (std::is_same_v<T, BoundPrivateField>) {
      switch (operation.action) {
        case PrivateFieldAction::kRead: return ValueRule{ValueRuleKind::kLanguageOperation, {}};
        case PrivateFieldAction::kHas: return ValueRule{ValueRuleKind::kFixed, ValueKinds::Boolean()};
        case PrivateFieldAction::kWrite:
        case PrivateFieldAction::kDefine: return ScalarError::kMalformedInstruction;
      }
      return ScalarError::kMalformedInstruction;
    } else if constexpr (std::is_same_v<T, AsyncEnter> ||
                         std::is_same_v<T, AsyncSettle> ||
                         std::is_same_v<T, PrivateNameOperation> ||
                         std::is_same_v<T, CreatePrivateNames>) {
      // Raw protocol lifting is not an owner/state proof. Do not let a
      // generic Language fact admit an escaping async state, an unowned
      // settle, or a read from an unproved private name.
      return ScalarError::kUnsupportedOpcode;
    } else if constexpr (std::is_same_v<T, ArraySpread>) {
      return ValueRule{ValueRuleKind::kArrayCursor, {}, arithmetic, ArraySpread::kCursorRead};
    } else if constexpr (std::is_same_v<T, LoadHole>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Hole()};
    } else if constexpr (std::is_same_v<T, PushEnvironment>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Environment()};
    } else if constexpr (std::is_same_v<T, PushSendableEnvironment>) {
      // A module's shared allocation is internal and cannot stand in for
      // the frame's ordinary LexicalEnv token.
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::OtherInternal()};
    } else if constexpr (std::is_same_v<T, StringLoad>) {
      return ValueRule{ValueRuleKind::kFixed, operation.kind != PoolTextKind::kString ? ValueKinds::Defined() : ValueKinds::String()};
    } else if constexpr (std::is_same_v<T, ThisProperty>) {
      return ValueRule{ValueRuleKind::kFixed,ValueKinds::Language()};
    } else if constexpr (std::is_same_v<T, ObjectRest>) {
      return ValueRule{ValueRuleKind::kFixed,ValueKinds::Language()};
    } else if constexpr (std::is_same_v<T, CopyProperties>) {
      return ValueRule{ValueRuleKind::kJoin, {}, arithmetic, 0};
    } else if constexpr (std::is_same_v<T, DynamicImport>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Defined()};
    } else if constexpr (std::is_same_v<T, NewTargetLoad>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
    } else if constexpr (std::is_same_v<T, GlobalObjectLoad> ||
                         std::is_same_v<T, SymbolConstructorLoad> ||
                         std::is_same_v<T, FrameFunctionLoad> ||
                         std::is_same_v<T, SendableClassLoad> ||
                         std::is_same_v<T, ArgumentSnapshot>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Defined()};
    } else if constexpr (std::is_same_v<T, FrameThisLoad>) {
      // Neither the existence nor the entry domain of an ABI receiver slot
      // proves frame.thisObj is initialized at this instruction.
      switch (receiver) {
        case FrameReceiver::kInitialized:
          return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
        case FrameReceiver::kUnknown:
          return ValueRule{ValueRuleKind::kFixed, ValueKinds::Unknown()};
      }
      return ScalarError::kMalformedInstruction;
    } else if constexpr (std::is_same_v<T, ConstructorCall> || std::is_same_v<T, ApplyConstructorCall> ||
                         std::is_same_v<T, SuperForward> || std::is_same_v<T, SuperRange> || std::is_same_v<T, SuperSpread> ||
                         std::is_same_v<T, ReceiverCall> ||
                         std::is_same_v<T, EmptyObjectCreation> ||
                         std::is_same_v<T, IterResult> ||
                         std::is_same_v<T, BufferedObjectCreation> ||
                         std::is_same_v<T, BufferedArrayCreation> ||
                         std::is_same_v<T, RestCopy> ||
                         std::is_same_v<T, FunctionCreation> ||
                         std::is_same_v<T, ClassCreation> ||
                         std::is_same_v<T, DefineAccessor>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
    } else if constexpr (std::is_same_v<T, GlobalAccess>) {
      switch (operation.operation) {
        case GlobalOp::kReadName:
          return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
        case GlobalOp::kReadVar:
          return ValueRule{ValueRuleKind::kFixed, globals == GlobalReadValues::kLanguage ? ValueKinds::Language() : ValueKinds::Unknown()};
        case GlobalOp::kWriteName:
        case GlobalOp::kWriteVar:
        case GlobalOp::kInitConst:
        case GlobalOp::kInitMutable:
          return ScalarError::kMalformedInstruction;
      }
      return ScalarError::kMalformedInstruction;
    } else if constexpr (std::is_same_v<T, OrdinaryCall>) {
      switch (calls) {
        case CallResultValues::kUnknown:
          return ValueRule{ValueRuleKind::kFixed, ValueKinds::Unknown()};
        case CallResultValues::kLanguage:
          return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
      }
      return ScalarError::kMalformedInstruction;
    } else if constexpr (std::is_same_v<T, ModuleLoad>) {
      // GetModuleNamespaceInternal returns the module namespace (or, for a
      // native/CJS request, its exports object): never Hole or internal.
      if (operation.request_namespace)
        return ValueRule{ValueRuleKind::kFixed, ValueKinds::Language()};
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Unknown()};
    } else if constexpr (std::is_same_v<T, LexicalLoad> || std::is_same_v<T, SendableLoad> ||
                         std::is_same_v<T, CurrentEnvironment>) {
      return ValueRule{ValueRuleKind::kFixed, ValueKinds::Unknown()};
    } else {
      static_assert(std::is_same_v<T, ConcurrentNotification> || std::is_same_v<T, NoOperation> ||
                    std::is_same_v<T, DebuggerOperation> ||
                    std::is_same_v<T, NamedWrite> ||
                    std::is_same_v<T, OwnWrite> ||
                    std::is_same_v<T, IndexedWrite> || std::is_same_v<T, ComputedOwnWrite> ||
                    std::is_same_v<T, ValueWrite> ||
                    std::is_same_v<T, HoleGuard> || std::is_same_v<T, ObjectCheck> ||
                    std::is_same_v<T, BranchOperation> ||
                    std::is_same_v<T, JumpOperation> ||
                    std::is_same_v<T, ReturnOperation> ||
                    std::is_same_v<T, ThrowOperation> ||
                    std::is_same_v<T, ModuleStore> ||
                    std::is_same_v<T, LexicalStore> || std::is_same_v<T, SendableStore> ||
                    std::is_same_v<T, PopEnvironment> ||
                    std::is_same_v<T, SuperCheck>);
      return ScalarError::kMalformedInstruction;
    }
  }, instruction.operation);
}
}  // namespace abcd::analysis::detail

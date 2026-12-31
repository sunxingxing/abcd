// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evaluation_plan.h"
#include "member_installation.h"

#include <array>
#include <type_traits>

namespace abcd::source {
namespace {
using Role = analysis::OperandRole;
constexpr std::array<Role, 0> kNoOperands{};
constexpr std::array kHome{Role::kHomeObject};
constexpr std::array kDescriptor{Role::kBase, Role::kKey, Role::kGetter, Role::kSetter, Role::kNameFlag};
constexpr std::array kInput{Role::kInput};
constexpr std::array kBinary{Role::kLeft, Role::kRight};
constexpr std::array kNamedRead{Role::kBase};
constexpr std::array kPropertyRead{Role::kBase, Role::kKey};
constexpr std::array kNamedWrite{Role::kBase, Role::kStoredValue};
constexpr std::array kPropertyWrite{Role::kBase, Role::kKey, Role::kStoredValue};
constexpr std::array kThisKey{Role::kKey};
constexpr std::array kThisWrite{Role::kKey,Role::kStoredValue};
constexpr std::array kBranch{Role::kCondition};
constexpr std::array kReturn{Role::kReturnValue};
constexpr std::array kThrow{Role::kThrownValue};
constexpr std::array kCall{Role::kCallee};
constexpr std::array kReceiverCall{Role::kCallee, Role::kReceiver};
constexpr std::array kConstruct{Role::kConstructor};
constexpr std::array kConstructApply{Role::kConstructor, Role::kInput};
constexpr std::array kCellStore{Role::kStoredValue};
constexpr std::array kHeritage{Role::kHeritage};
constexpr std::array kReceiverGuard{Role::kGuardValue};
constexpr std::array kSpreadSuper{Role::kConstructor, Role::kInput};
constexpr std::array kIterResult{Role::kInput, Role::kCondition};
}  // namespace

std::optional<EvaluationShape> DescribeMemberEvaluation(const analysis::ValueProgram& graph,
    const analysis::ValueOp& op, SourceContract contract) {
  if (contract == SourceContract::kLanguageSourceV10) {
    if (std::holds_alternative<analysis::ValueDefineAccessor>(op.operation) &&
        DynamicInstallation(graph, op) != MemberInstallation::kNone)
      return EvaluationShape{kDescriptor, true};
    if (IsInstalledMethod(graph, op)) return EvaluationShape{kHome, true};
  }
  return DescribeEvaluation(op.operation);
}

std::optional<EvaluationShape> DescribeEvaluation(const analysis::ValueOperation& operation) {
  return std::visit([](const auto& op) -> std::optional<EvaluationShape> {
    using T = std::decay_t<decltype(op)>;
    if constexpr (std::is_same_v<T, analysis::ValueCopy>) {
      EvaluationShape shape{kInput, true}; shape.source = SourceEvaluation::kPure; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueUnary>) {
      EvaluationShape shape{kInput, true};
      if (op.op == analysis::UnaryOperator::kFalseOrZero || op.op == analysis::UnaryOperator::kTrueOrNonzeroNumber)
        shape.source = SourceEvaluation::kSnapshotInputs;
      if (op.op == analysis::UnaryOperator::kToPropertyKey)
        shape.source = SourceEvaluation::kUnsupported;
      return shape;
    } else if constexpr (std::is_same_v<T, analysis::ValueAwait> || std::is_same_v<T, analysis::ValueYield>) {
      EvaluationShape shape{kInput, true}; shape.source = SourceEvaluation::kSuspending; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueBinary>) return EvaluationShape{kBinary, true};
    else if constexpr (std::is_same_v<T, analysis::ValueDynamicImport>) return EvaluationShape{kInput,true};
    else if constexpr (std::is_same_v<T, analysis::ValueIteratorAcquire>) return EvaluationShape{kInput, true};
    else if constexpr (std::is_same_v<T, analysis::ValueObjectCheck>) return EvaluationShape{kReceiverGuard, false};
    // Certified array-pattern protocol actions (array-patterns.md). Native
    // syntax requires the separately verified contiguous pattern surface.
    else if constexpr (std::is_same_v<T, analysis::ValueArrayPattern>) {
      EvaluationShape shape{kInput, op.action != analysis::PatternAction::kClose};
      if (op.action != analysis::PatternAction::kAcquire) shape.inputs = InputEvaluation::kPatternRecord;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueObjectRest>) {
      // The native pattern consumes earlier observations and key snapshots.
      // Its source surface owns the Get and copy statements separately.
      EvaluationShape shape{kNamedRead, true, op.keys};
      shape.inputs = InputEvaluation::kMaterialized;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueCopyProperties>) {
      switch (op.kind) {
        case analysis::ObjectMutationKind::kCopyProperties:
        case analysis::ObjectMutationKind::kSetPrototype: return EvaluationShape{kNamedWrite,true};
      }
      return {};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueThisProperty>) {
      if(!analysis::WritesThisProperty(op.kind))return EvaluationShape{analysis::NamedThisProperty(op.kind)?std::span<const Role>(kNoOperands):std::span<const Role>(kThisKey),true};
      EvaluationShape shape{analysis::NamedThisProperty(op.kind)?std::span<const Role>(kCellStore):std::span<const Role>(kThisWrite),false};
      shape.assignment_result=Role::kStoredValue;return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueNamedRead> ||
                       std::is_same_v<T, analysis::ValuePropertyRead>) {
      EvaluationShape shape{std::is_same_v<T, analysis::ValueNamedRead> ?
          std::span<const Role>{kNamedRead} : std::span<const Role>{kPropertyRead}, true};
      shape.implicit_base = op.lookup == analysis::PropertyLookup::kSuper;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValuePrivateField>) {
      switch (op.action) {
        case analysis::PrivateFieldAction::kRead:
        case analysis::PrivateFieldAction::kHas: return EvaluationShape{kNamedRead, true};
        case analysis::PrivateFieldAction::kDefine: return EvaluationShape{kNamedWrite, false};
        case analysis::PrivateFieldAction::kWrite: {
          EvaluationShape shape{kNamedWrite, false};
          shape.stored_value = StoredValuePlacement::kMaterialize;
          shape.assignment_result = Role::kStoredValue;
          return shape;
        }
      }
      return {};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueLexicalLoad>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueModuleRead>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::PushSendableEnvironment>) {
      EvaluationShape shape{kNoOperands, true};
      shape.source = SourceEvaluation::kUnsupported;
      return shape;
    } else if constexpr (std::is_same_v<T, analysis::SendableLoad> ||
                         std::is_same_v<T, analysis::SendableClassLoad>) {
      // Compose ordered reads; the tree must independently bind the original
      // slot or SFunctionEnv to its source symbol.
      return EvaluationShape{kNoOperands, true};
    } else if constexpr (std::is_same_v<T, analysis::SendableStore>) {
      return EvaluationShape{kCellStore, false};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueModuleWrite>) return EvaluationShape{kCellStore, false};
    else if constexpr (std::is_same_v<T, analysis::ValueGlobalWrite>) {
      // A checked name assignment yields its RHS even when a setter changes
      // the binding. Script instantiation and lexical initialization stay roots.
      EvaluationShape shape{kCellStore, false};
      if (op.operation == analysis::GlobalOp::kWriteName) shape.assignment_result = Role::kStoredValue;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueLexicalStore>) {
      EvaluationShape shape{kCellStore, false}; shape.assignment_result = Role::kStoredValue; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValuePropertyDelete>) return EvaluationShape{kPropertyRead, true};
    else if constexpr (std::is_same_v<T, analysis::ValuePropertyWrite>) {
      EvaluationShape shape{kPropertyWrite, false};
      // Simple computed assignment reads base and key before the RHS, then
      // converts the key during PutValue (ECMA-262 property access and
      // assignment). The original store owns that conversion and [[Set]].
      // Standalone stores and super's checked receiver lookup retain the
      // materialized RHS. The common schedule checks ordinary result fusion.
      shape.implicit_base = op.lookup == analysis::PropertyLookup::kSuper;
      shape.stored_value = shape.implicit_base ?
          StoredValuePlacement::kMaterialize : StoredValuePlacement::kMaterializeStandalone;
      shape.assignment_result = Role::kStoredValue;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueNamedWrite>) {
      EvaluationShape shape{kNamedWrite, false};
      // Ark acquires the super Reference during the store, after the RHS.
      // Keep the value's original evaluation before source Reference lookup.
      shape.implicit_base = op.lookup == analysis::PropertyLookup::kSuper;
      if (shape.implicit_base)
        shape.stored_value = StoredValuePlacement::kMaterialize;
      shape.assignment_result = Role::kStoredValue;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueComputedOwnWrite>) {
      if (op.name_setting != analysis::PropertyNameSetting::kPropertyKey &&
          op.kind != analysis::OwnWriteKind::kDefineField && op.kind != analysis::OwnWriteKind::kStore) return {};
      return EvaluationShape{kPropertyWrite, false};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueIndexedWrite>)
      return EvaluationShape{kNamedWrite, false};
    else if constexpr (std::is_same_v<T, analysis::ValueOwnWrite>) {
      switch (op.kind) {
        case analysis::OwnWriteKind::kStore: case analysis::OwnWriteKind::kDefineField:
          return EvaluationShape{kNamedWrite, false};
      }
      return {};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueBranch>) {
      EvaluationShape shape{kBranch, false}; shape.control = ControlEvaluation::kNormal;
      if (op.predicate == analysis::UnaryOperator::kFalseOrZero || op.predicate == analysis::UnaryOperator::kTrueOrNonzeroNumber)
        shape.source = SourceEvaluation::kSnapshotInputs;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueConcurrentNotification> || std::is_same_v<T, analysis::ValueReturn>) return EvaluationShape{kReturn, false};
    else if constexpr (std::is_same_v<T, analysis::ValueThrow>) return EvaluationShape{op.kind==analysis::ThrowKind::kValue?std::span<const Role>(kThrow):std::span<const Role>(kNoOperands), false};
    else if constexpr (std::is_same_v<T, analysis::ValueJump> || std::is_same_v<T, analysis::ValueNop>) {
      EvaluationShape shape{kNoOperands, false}; shape.control = ControlEvaluation::kNormal; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueDebugger>) return EvaluationShape{kNoOperands, false};
    else if constexpr (std::is_same_v<T, analysis::ValueNewTarget>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueFrameThis>) {
      EvaluationShape shape{kNoOperands, true}; shape.receiver = ReceiverValue::kCurrent; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueFrameFunction>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueGlobalObject>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueSymbolConstructor>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueRestArguments>) return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueArgumentSnapshot>) {
      EvaluationShape shape{kNoOperands, true, op.slots};
      shape.inputs = InputEvaluation::kConditionalArgument;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueString>) {
      EvaluationShape shape{kNoOperands, true}; shape.source = op.kind != analysis::PoolTextKind::kString ? SourceEvaluation::kDirect : SourceEvaluation::kPure; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueHole>) {
      EvaluationShape shape{kNoOperands, true}; shape.source = SourceEvaluation::kUnsupported; return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueFunctionCreation>) {
      if (op.kind == analysis::CreationKind::kFunction && op.home_object == analysis::HomeObjectInput::kCurrentFunction)
        return EvaluationShape{kNoOperands, true};
      return {};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueClassCreation>) {
      EvaluationShape shape{kHeritage, true};
      shape.inputs = InputEvaluation::kClassHeritage;
      return shape;
    }
    else if constexpr (std::is_same_v<T, analysis::ValueObjectAllocation>) {
      return EvaluationShape{kNoOperands, true};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueArrayAllocation>)
      return EvaluationShape{kNoOperands, true};
    else if constexpr (std::is_same_v<T, analysis::ValueIterResult>)
      return EvaluationShape{kIterResult, true};
    else if constexpr (std::is_same_v<T, analysis::ValueGlobalRead>) {
      switch (op.lookup) {
        case analysis::GlobalLookup::kName:
          return EvaluationShape{kNoOperands, true};
        case analysis::GlobalLookup::kVar: return EvaluationShape{kNoOperands, true};
      }
      return {};
    }
    else if constexpr (std::is_same_v<T, analysis::ValueInvoke>) {
      switch (op.receiver) {
        case analysis::InvokeReceiver::kUndefined: return EvaluationShape{kCall, true, op.arguments};
        case analysis::InvokeReceiver::kExplicit: return EvaluationShape{kReceiverCall, true, op.arguments};
      }
      return {};
    } else if constexpr (std::is_same_v<T, analysis::ValueSuperCall>) {
      if (op.callee != analysis::SuperCalleeSource::kInvocationFunction) return {};
      switch (op.source) {
        case analysis::SuperArgumentSource::kExplicit: {
          EvaluationShape shape{kNoOperands, true, op.arguments}; shape.source = SourceEvaluation::kInvocation;
          shape.receiver = ReceiverValue::kInitialized; return shape;
        }
        case analysis::SuperArgumentSource::kInvocationFrame: {
          if (op.arguments || op.cache_slot) return {};
          EvaluationShape shape{kConstruct, true};
          shape.inputs = InputEvaluation::kInvocationConstructor;
          shape.invocation_constructor = true;
          shape.source = SourceEvaluation::kInvocation;
          shape.receiver = ReceiverValue::kInitialized;
          return shape;
        }
      }
      return {};
    } else if constexpr (std::is_same_v<T, analysis::ValueSuperSpread>) {
      // Scheduling preserves the explicit constructor and aggregate array;
      // it does not authorize native spread syntax or an argument-list rewrite.
      EvaluationShape shape{kSpreadSuper, true};
      shape.invocation_constructor = true;
      shape.source = SourceEvaluation::kInvocation;
      shape.receiver = ReceiverValue::kInitialized;
      return shape;
    } else if constexpr (std::is_same_v<T, analysis::ValueSuperCheck>) {
      EvaluationShape shape{kReceiverGuard, false};
      shape.inputs = InputEvaluation::kReceiverGuard;
      return shape;
    } else if constexpr (std::is_same_v<T, analysis::ValueConstructApply>) {
      return EvaluationShape{kConstructApply, true};
    } else if constexpr (std::is_same_v<T, analysis::ValueConstruct>)
      return EvaluationShape{kConstruct, true, op.arguments};
    else {
      // Accessors require descriptor composition; spreads require a checked
      // private-array/cursor projection. Raw lifting never grants source syntax.
      static_assert(std::is_same_v<T, analysis::ValueEnumeration> || std::is_same_v<T, analysis::ValueArraySpread> || std::is_same_v<T, analysis::ValueDefineAccessor> || std::is_same_v<T, analysis::ValueGuard> || std::is_same_v<T, analysis::ValueHole> ||
                    std::is_same_v<T, analysis::ValueLexicalLoad> || std::is_same_v<T, analysis::ValueLexicalStore> ||
                    std::is_same_v<T, analysis::ValueEnvironmentPush> || std::is_same_v<T, analysis::ValueEnvironmentPop> ||
                    std::is_same_v<T, analysis::ValueCurrentEnvironment> ||
                    std::is_same_v<T, analysis::CreatePrivateNames> ||
                    std::is_same_v<T, analysis::ValueNop>);
      return {};
    }
  }, operation);
}

std::optional<EvaluationFailure> CheckArgumentSnapshot(
    const analysis::ValueProgram& graph, const analysis::ValueOp& operation) {
  const auto* snapshot = std::get_if<analysis::ValueArgumentSnapshot>(&operation.operation);
  if (!snapshot) return {};
  if (!graph.arguments || !std::holds_alternative<analysis::ArgumentWindow>(
      analysis::ArgumentWindow::Build(graph.arguments->frame)) ||
      snapshot->slots != graph.arguments->frame.parameters)
    return EvaluationError::kOwnership;
  constexpr auto kEffects = analysis::LanguageEffect::kArgumentsRead |
      analysis::LanguageEffect::kAllocation;
  if (operation.normal != kEffects || operation.before_throw != kEffects ||
      operation.exceptional != analysis::ExceptionalCompletion::kMayThrow)
    return EvaluationError::kInvalidGraph;
  return {};
}

std::optional<EvaluationFailure> CheckEvaluationUse(
    const analysis::ValueProgram& graph, const analysis::OperandUse& use,
    const EvaluationShape& shape, std::uint32_t ordinal) {
  const bool conditional = shape.inputs == InputEvaluation::kConditionalArgument;
  const bool heritage = shape.inputs == InputEvaluation::kClassHeritage;
  const bool receiver_guard = shape.inputs == InputEvaluation::kReceiverGuard;
  const bool record = shape.inputs == InputEvaluation::kPatternRecord;
  const auto purpose = use.role == Role::kHomeObject || use.role == Role::kNameFlag || conditional || heritage || receiver_guard || record || shape.inputs == InputEvaluation::kInvocationConstructor ? analysis::ReadPurpose::kProtocol : analysis::ReadPurpose::kOperand;
  if (use.purpose != purpose) return EvaluationError::kProtocolOperand;
  if (use.role != shape.Role(ordinal)) return EvaluationError::kInvalidGraph;
  if (record) {
    const auto* value = std::get_if<analysis::ValueId>(&use.operand);
    if (!value || value->value >= graph.values.size()) return EvaluationError::kInvalidGraph;
    if (graph.values[value->value].domain != analysis::ValueKinds::PatternRecord())
      return EvaluationError::kProtocolOperand;
  }
  // Hole is absence of extends, never a source value or undefined. Mixed
  // internal/language domains need further control recovery, not a guess.
  if (heritage) {
    if (const auto* value = std::get_if<analysis::ValueId>(&use.operand)) {
      if (value->value >= graph.values.size()) return EvaluationError::kInvalidGraph;
      const auto domain = graph.values[value->value].domain;
      if (!domain.IsLanguage() && domain != analysis::ValueKinds::Hole())
        return EvaluationError::kProtocolOperand;
    }
  }
  if (conditional) {
    const auto* value = std::get_if<analysis::ValueId>(&use.operand);
    if (!value || value->value >= graph.values.size() || !use.input ||
        use.input->ordinal != ordinal ||
        !graph.values[value->value].domain.IsLanguage())
      return EvaluationError::kInvalidGraph;
  }
  return {};
}

bool IsClosedPureValue(const analysis::ValueProgram& graph, analysis::OpId id) {
  const auto& op = graph.ops[id.value];
  const auto shape = DescribeEvaluation(op.operation);
  return op.life == analysis::ValueLife::kLive && op.result &&
      graph.values[op.result->value].domain.IsLanguage() && shape && shape->expression &&
      shape->source == SourceEvaluation::kPure && shape->inputs == InputEvaluation::kEager &&
      shape->Count() == 0 && op.use_count == 0 &&
      op.normal == analysis::LanguageEffect::kNone && op.before_throw == analysis::LanguageEffect::kNone &&
      op.exceptional == analysis::ExceptionalCompletion::kImpossible;
}
bool OrderedEvaluation(const analysis::ValueOp& op) {
  if (op.normal != analysis::LanguageEffect::kNone ||
      op.before_throw != analysis::LanguageEffect::kNone ||
      op.exceptional != analysis::ExceptionalCompletion::kImpossible) return true;
  // Keep memory/reference reads ordered even if a malformed effects contract
  // reaches this boundary. Imported semantic effects remain independently checked.
  return std::visit([](const auto& operation) {
    using T = std::decay_t<decltype(operation)>;
    if constexpr (std::is_same_v<T, analysis::ValueCopy> ||
                  std::is_same_v<T, analysis::ValueUnary> ||
                  std::is_same_v<T, analysis::ValueBinary> ||
                  std::is_same_v<T, analysis::ValueString> || std::is_same_v<T, analysis::ValueHole>) return false;
    else {
      static_assert(std::is_same_v<T, analysis::ValueDynamicImport> || std::is_same_v<T, analysis::ValueObjectRest> || std::is_same_v<T, analysis::ValueCopyProperties> || std::is_same_v<T, analysis::ValueThisProperty> || std::is_same_v<T, analysis::ValueAwait> || std::is_same_v<T, analysis::ValueYield> || std::is_same_v<T, analysis::ValueNamedRead> ||
                    std::is_same_v<T, analysis::ValuePrivateField> ||
                    std::is_same_v<T, analysis::CreatePrivateNames> ||
                    std::is_same_v<T, analysis::ValueConcurrentNotification> || std::is_same_v<T, analysis::ValueDebugger> ||
                    std::is_same_v<T, analysis::ValueNewTarget> || std::is_same_v<T, analysis::ValueFrameThis> ||
                    std::is_same_v<T, analysis::ValueFrameFunction> ||
                    std::is_same_v<T, analysis::ValueGlobalObject> ||
                    std::is_same_v<T, analysis::ValueSymbolConstructor> ||
                    std::is_same_v<T, analysis::ValueRestArguments> ||
                    std::is_same_v<T, analysis::ValueArgumentSnapshot> ||
                    std::is_same_v<T, analysis::ValueModuleRead> ||
                    std::is_same_v<T, analysis::ValueGlobalWrite> ||
                    std::is_same_v<T, analysis::ValueModuleWrite> ||
                    std::is_same_v<T, analysis::ValueFunctionCreation> || std::is_same_v<T, analysis::ValueClassCreation> ||
                    std::is_same_v<T, analysis::ValueLexicalLoad> || std::is_same_v<T, analysis::ValueLexicalStore> ||
                    std::is_same_v<T, analysis::ValueEnvironmentPush> || std::is_same_v<T, analysis::ValueEnvironmentPop> ||
                    std::is_same_v<T, analysis::ValueCurrentEnvironment> ||
                    std::is_same_v<T, analysis::PushSendableEnvironment> || std::is_same_v<T, analysis::SendableLoad> ||
                    std::is_same_v<T, analysis::SendableStore> || std::is_same_v<T, analysis::SendableClassLoad> ||
                    std::is_same_v<T, analysis::ValueGlobalRead> ||
                    std::is_same_v<T, analysis::ValuePropertyRead> ||
                    std::is_same_v<T, analysis::ValuePropertyWrite> || std::is_same_v<T, analysis::ValuePropertyDelete> || std::is_same_v<T, analysis::ValueIteratorAcquire> || std::is_same_v<T, analysis::ValueArrayPattern> || std::is_same_v<T, analysis::ValueObjectCheck> || std::is_same_v<T, analysis::ValueEnumeration> ||
                    std::is_same_v<T, analysis::ValueNamedWrite> ||
                    std::is_same_v<T, analysis::ValueOwnWrite> ||
                    std::is_same_v<T, analysis::ValueIndexedWrite> || std::is_same_v<T, analysis::ValueArraySpread> || std::is_same_v<T, analysis::ValueComputedOwnWrite> ||
                    std::is_same_v<T, analysis::ValueSuperCall> || std::is_same_v<T, analysis::ValueSuperSpread> || std::is_same_v<T, analysis::ValueSuperCheck> || std::is_same_v<T, analysis::ValueDefineAccessor> ||
                    std::is_same_v<T, analysis::ValueBranch> ||
                    std::is_same_v<T, analysis::ValueReturn> ||
                    std::is_same_v<T, analysis::ValueThrow> || std::is_same_v<T, analysis::ValueHole> ||
                    std::is_same_v<T, analysis::ValueJump> ||
                    std::is_same_v<T, analysis::ValueGuard> ||
                    std::is_same_v<T, analysis::ValueInvoke> || std::is_same_v<T, analysis::ValueConstruct> || std::is_same_v<T, analysis::ValueConstructApply> ||
                    std::is_same_v<T, analysis::ValueArrayAllocation> ||
                    std::is_same_v<T, analysis::ValueObjectAllocation> ||
                    std::is_same_v<T, analysis::ValueIterResult> ||
                    std::is_same_v<T, analysis::ValueNop>);
      return true;
    }
  }, op.operation);
}
}  // namespace abcd::source

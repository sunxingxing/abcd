// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SOURCE_TREE_H_
#define ABCD_SOURCE_SOURCE_TREE_H_

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "abcd/analysis/value_ir.h"
#include "abcd/source/class_inner_binding.h"
#include "abcd/source/concurrent_directive.h"
#include "abcd/source/evaluation_kind.h"
#include "abcd/source/exception_region_failure.h"
#include "abcd/source/iterator_host.h"
#include "abcd/source/source_ids.h"
#include "abcd/source/source_route.h"

namespace abcd::source {
class ClassInnerScopeProof;
struct ConditionalFrameBinding;
struct CloseFrameSelection;
struct PropertyId { std::uint32_t value = 0; auto operator<=>(const PropertyId&) const = default; };
struct SymbolId { std::uint32_t value = 0; auto operator<=>(const SymbolId&) const = default; };
struct ParameterId { std::uint32_t value = 0; auto operator<=>(const ParameterId&) const = default; };
struct ScopeId { std::uint32_t value = 0; auto operator<=>(const ScopeId&) const = default; };
struct NameId { std::uint32_t value = 0; auto operator<=>(const NameId&) const = default; };
struct TextId { std::uint32_t value = 0; auto operator<=>(const TextId&) const = default; };
struct ModuleOwnerId { std::uint32_t value = 0; auto operator<=>(const ModuleOwnerId&) const = default; };
enum class CallableKind : std::uint8_t {
  kFunction, kMethod, kArrow, kBaseConstructor, kDerivedConstructor,
  kAsyncFunction, kAsyncMethod, kAsyncArrow, kGenerator, kGeneratorMethod, kAsyncGenerator
};
constexpr bool IsArrowCallable(CallableKind kind) {
  return kind == CallableKind::kArrow || kind == CallableKind::kAsyncArrow;
}
// Native named function expressions provide immutable lexical self bindings.
// Methods do not; arrows use a separately checked creation-time binding.
constexpr bool AllowsNamedSelf(CallableKind kind) {
  return kind == CallableKind::kFunction || kind == CallableKind::kAsyncFunction ||
         kind == CallableKind::kGenerator || kind == CallableKind::kAsyncGenerator;
}
constexpr bool IsAsyncCallable(CallableKind kind) {
  return kind == CallableKind::kAsyncFunction || kind == CallableKind::kAsyncMethod || kind == CallableKind::kAsyncArrow ||
      kind == CallableKind::kAsyncGenerator;
}
constexpr bool IsGeneratorCallable(CallableKind kind) {
  return kind == CallableKind::kGenerator || kind == CallableKind::kGeneratorMethod || kind == CallableKind::kAsyncGenerator;
}
constexpr bool IsMethodCallable(CallableKind kind) {
  return kind == CallableKind::kMethod || kind == CallableKind::kAsyncMethod || kind == CallableKind::kGeneratorMethod;
}
constexpr bool IsConcurrentCallable(CallableKind kind) {
  return kind == CallableKind::kFunction || kind == CallableKind::kAsyncFunction ||
      kind == CallableKind::kMethod || kind == CallableKind::kAsyncMethod;
}
// LexicalClass is a family obligation: the actual arrow creation must inherit
// a class home, and its captured receiver must equal that home's lexical this.
enum class HomeObjectBinding : std::uint8_t { kNone, kClass, kLexicalClass, kObject };
enum class Strictness : std::uint8_t { kStrict, kSloppy };
enum class ScopeKind : std::uint8_t {
  kParameters,
  kFunctionBody,
  kBlock,
  kCaptures,
  kModule,
  kFunctionSelf,
  kCatch,
  kClassInner
};
enum class BindingKind : std::uint8_t {
  kParameter,
  kLocal,
  kFunctionSelf,
  kCompilerTemporary,
  kCapture,
  kModule,
  kCatchParameter,
  kClassInner,
  kCaptureRequirement
};
enum class SelfForm : std::uint8_t { kNamedFunction, kCreationBinding, kModuleEntryInput };
// Retain the ABC callable kind. A strict nonconstructible method can supply
// its own arguments, or a verified invocation receiver (and arguments).
enum class InvocationForm : std::uint8_t { kDeclared, kArrowMethod, kReceiverMethod };
enum class NameEvidence : std::uint8_t { kMetadata, kDebugRange, kSynthesized, kRenamedModuleSlot };
enum class DeclarationKind : std::uint8_t { kParameter, kLet, kConst, kCatchParameter };
struct TreeScope {
  ScopeKind kind;
  std::optional<ScopeId> parent;
};
struct TreeSymbol {
  ScopeId scope;
  NameId name;
  BindingKind kind;
  DeclarationKind declaration;
  NameEvidence evidence;
  std::optional<TemporaryReason> temporary;
};
struct TreeParameter {
  SymbolId symbol;
  std::optional<ExprId> initializer;
  bool rest = false;
};
struct CapturedSymbol {
  FunctionOwnerId owner;
  SymbolId symbol;
  bool operator==(const CapturedSymbol&) const = default;
};
// A local AST reference to an enclosing source binding, not a declaration or
// copied scalar. A family/creation check must validate target and spelling.
struct TreeCapture { SymbolId symbol; CapturedSymbol target; };
struct ModuleSymbol {
  ModuleOwnerId owner;
  SymbolId symbol;
  auto operator<=>(const ModuleSymbol&) const = default;
};
enum class ModuleAccess : std::uint8_t { kReadOnly, kMutable };
// Alias to an enclosing source module symbol, not an ABC slot, declaration or
// snapshot. ReadOnly forbids assignment through an import; its value stays live.
// A record proof must bind owner/target/name/access before source publication.
struct TreeModuleAlias {
  SymbolId symbol;
  ModuleSymbol target;
  ModuleAccess access;
  // Owned by this module initializer; its declaration occurs at the first
  // original store. Imported/enclosing aliases never become local declarations.
  bool local = false;
};
struct UndefinedLiteral { bool operator==(const UndefinedLiteral&) const = default; };
struct NullLiteral { bool operator==(const NullLiteral&) const = default; };
struct BooleanLiteral { bool value; bool operator==(const BooleanLiteral&) const = default; };
struct IntegerLiteral { std::int32_t value; bool operator==(const IntegerLiteral&) const = default; };
struct NumberLiteral { std::uint64_t bits; bool operator==(const NumberLiteral&) const = default; };
using TreeLiteral = std::variant<UndefinedLiteral, NullLiteral, BooleanLiteral,
                                 IntegerLiteral, NumberLiteral, TextId>;
enum class NewTargetForm : std::uint8_t { kAbiEntry, kInstruction };
struct NewTargetExpr { FunctionOwnerId owner; NewTargetForm form = NewTargetForm::kAbiEntry; };
struct TemplateQuasi { TextId raw; std::optional<TextId> cooked; bool operator==(const TemplateQuasi&) const = default; };
struct TemplateObjectExpr { std::shared_ptr<const std::vector<TemplateQuasi>> quasis; };
struct RegExpExpr { TextId text; analysis::RegExpFlags flags; };
struct BigIntExpr { TextId text; };
// Intrinsic carriers require the independently verified native rest projection.
struct PatternFailureExpr {};
// Self-bound class heritage evaluates this exact name while its private
// class binding is uninitialized. The source guard owns its effect/PC.
struct NamedTdzExpr { TextId name; };
struct SymbolExpr {
  SymbolId symbol;
  analysis::ModuleLoading loading = analysis::ModuleLoading::kOrdinary;
  analysis::ModuleDomain domain = analysis::ModuleDomain::kOrdinary;
  bool approximate_import = false;
};
// Free global-name lookup, not a lexical Symbol or globalThis property read.
// Publication additionally requires an unshadowed enclosing source context.
enum class GlobalDeclaration : std::uint8_t { kNone, kVar, kLet, kConst, kFunction };
struct GlobalNameExpr {
  NameId name;
  std::optional<ExprId> value;
  analysis::GlobalOp operation = analysis::GlobalOp::kReadName;
  GlobalDeclaration declaration = GlobalDeclaration::kNone;
};
// Original realm identity; the publication destination supplies its binding.
struct RealmObjectExpr {};
struct SymbolConstructorExpr {};
struct ThisExpr { FunctionOwnerId owner; };
struct ComputedKey { ExprId expression; bool operator==(const ComputedKey&) const = default; };
using MemberKey = std::variant<NameId, ComputedKey>;
struct MemberExpr { ExprId base; MemberKey key; analysis::PropertyLookup lookup = analysis::PropertyLookup::kObject; };
// An Ark field access uses an enclosing class's private lexical identity.
// The stored value is present only for writes and is evaluated before access.
struct PrivateFieldExpr {
  analysis::PrivateFieldId field;
  analysis::PrivateFieldAction action;
  ExprId receiver;
  std::optional<ExprId> stored_value;
};
enum class TreeUnary : std::uint8_t { kNot, kNegate, kBitNot, kPlus, kTypeof, kClassKey, kSavedPropertyKey };
// Unary operands are values, not unresolved References. In particular typeof
// must perform GetValue (including a possible global lookup failure) first.
struct UnaryExpr { TreeUnary operation; ExprId operand; };
struct AwaitExpr { ExprId operand; };
enum class YieldForm : std::uint8_t { kDirect, kDelegate };
struct YieldExpr { ExprId operand; YieldForm form = YieldForm::kDirect; };
struct BinaryExpr { analysis::BinaryOperator operation; ExprId left; ExprId right; };
// All forms evaluate the left once and conditionally evaluate the right.
// Nullish tests only null/undefined, never ToBoolean or user coercion.
enum class TreeLogical : std::uint8_t { kAnd, kOr, kNullish };
struct LogicalExpr { TreeLogical operation; ExprId left; ExprId right; };
// Evaluate the condition once, then exactly one arm. The node alone does not
// authorize CFG contraction; source recovery must prove ownership and order.
struct ConditionalExpr { ExprId condition; ExprId consequent; ExprId alternate; };
struct SymbolTarget { SymbolId symbol; };
struct MemberTarget { ExprId base; MemberKey key; bool operator==(const MemberTarget&) const = default; };
using AssignmentTarget = std::variant<SymbolTarget, MemberTarget>;
enum class MemberInstallation : std::uint8_t { kNone, kMethod, kGetter, kSetter };
struct AssignmentExpr { AssignmentTarget target; ExprId value; analysis::PropertyLookup lookup = analysis::PropertyLookup::kObject; MemberInstallation installation = MemberInstallation::kNone; };
// Native syntax. Value-IR updates compute a new value without overwriting the
// input SSA binding; their builder uses a separately owned private symbol.
enum class UpdateDirection : std::uint8_t { kIncrement, kDecrement };
enum class UpdateResult : std::uint8_t { kPrefix, kPostfix };
struct UpdateExpr { SymbolId symbol; UpdateDirection direction; UpdateResult result; };
struct MemberIncrement {
  UpdateDirection direction;
  UpdateResult result;
  bool operator==(const MemberIncrement&)const=default;
};
using NativeMemberOperation = std::variant<MemberIncrement, analysis::BinaryOperator>;
// One retained Reference: base/key are evaluated once. The implicit Get,
// conversion/RHS, calculation and strict Set have individually verified ports.
struct MemberCompound {
  analysis::BinaryOperator operation;
  ExprId rhs;
  bool operator==(const MemberCompound&) const = default;
};
struct MemberMutationExpr {
  MemberTarget target;
  // A compound operation always has an RHS; an increment never has one.
  // Keep this payload within the existing CallExpr arena width so functions
  // without native updates pay no per-expression storage tax.
  std::variant<MemberIncrement, MemberCompound> operation;
  bool operator==(const MemberMutationExpr&) const = default;
};
struct DeleteExpr { ExprId base; MemberKey key; };
struct SequenceExpr { ExprId left; ExprId right; };
// Each argument slot and expression occurrence has exactly one syntax owner.
// Call references are explicit: value calls must not acquire member this or
// direct-eval semantics merely because their callee prints as an identifier.
struct ArgumentRange { std::uint32_t first; std::uint32_t count; };
struct ObjectRestExpr { ExprId source; ArgumentRange keys; };
// kGuardedMember: `o.m?.(...)`. The callee is the predicate snapshot of a
// member read and the receiver is that read's base. It has no stand-alone
// syntax: only the native optional-call projection prints it, as the member
// expression itself (the snapshot assignment is never materialized).
enum class CallReference : std::uint8_t { kValue, kMember, kGuardedMember };
struct CallExpr {
  ExprId callee; ArgumentRange arguments; CallReference reference;
  // Syntax-only argument carrier. Its independent construction/call proof is
  // required; printing omits brackets, never adds a second spread iteration.
  std::optional<ExprId> array_arguments;
};
// A private complete array can supply native arguments without invoking its
// iterator. Keep its original creation/initializer origins as one owned child.
enum class ArrayArgumentForm : std::uint8_t { kExpand, kHostConstructApply, kArkConstructSpread, kCommonJsConstructSpread };
struct ArrayArguments {
  ExprId array;
  ArrayArgumentForm form = ArrayArgumentForm::kExpand;
};
using ConstructArguments = std::variant<ArgumentRange, ArrayArguments>;
struct ConstructExpr { ExprId constructor; ConstructArguments arguments; };
// The parent constructor and newTarget are supplied by the derived invocation.
struct SpreadArguments { ExprId iterable; };
using SuperArguments = std::variant<ArgumentRange, SpreadArguments>;
// Native binding checks have physical source phases; they are not harmless
// guard anchors. IDs refer to the independently checked original value graph.
struct DerivedBindingCheck {
  analysis::OpId guard, construction;
  bool operator==(const DerivedBindingCheck&) const = default;
};
struct DerivedNativeProtocol {
  std::vector<analysis::OpId> calls, returns, reads;
  std::vector<DerivedBindingCheck> bindings;
  std::vector<analysis::OpId> implicit_returns;
  bool operator==(const DerivedNativeProtocol&) const = default;
  std::size_t AllocatedBytes() const {
    return (calls.capacity() + returns.capacity() + reads.capacity() + implicit_returns.capacity()) *
               sizeof(analysis::OpId) +
           bindings.capacity() * sizeof(DerivedBindingCheck);
  }
};
struct SuperCallExpr {
  SuperArguments arguments;
  analysis::SuperArgumentSource source = analysis::SuperArgumentSource::kExplicit;
};
// Fresh pinned arguments object. Slots are conditional current-value leaves;
// count and extra tail belong to this owner's unexposed native invocation.
// Publication requires an explicit exact factory, not a mutable global helper.
enum class ArgumentSnapshotForm : std::uint8_t { kExactFactory, kNativeEntry };
struct ArgumentSnapshotExpr { FunctionOwnerId owner; ArgumentRange slots; ArgumentSnapshotForm form = ArgumentSnapshotForm::kExactFactory; };
// Fresh creation of an owned child function, not a function value constant.
// The family must contain and verify that child before publication. No raw
// method/pool/register ID is an executable operand in this node.
// Capture edges are lexical references checked at creation, not evaluated JS
// arguments. Moving this node requires a separate capture-lifetime proof.
struct CaptureRange { std::uint32_t first; std::uint32_t count; };
struct FunctionExpr { FunctionOwnerId child; CaptureRange captures; };
struct ClassTree;
enum class ClassKeyTiming : std::uint8_t { kPortable, kArk, kSaved };
// An owned source class definition, bound to this exact creation occurrence.
// The adapter consumes absent heritage as an internal Hole, never a JS value.
struct ClassExpr {
  std::shared_ptr<const ClassTree> definition;
  // Evaluated once in the creating scope, before native class initialization.
  // Absence means no extends; a present null expression means extends null.
  std::optional<ExprId> heritage;
  // Native computed member names own one ToPropertyKey event each. The
  // corresponding kClassKey or kSavedPropertyKey nodes appear in source evaluation order.
  ArgumentRange keys{};
  ClassKeyTiming key_timing = ClassKeyTiming::kPortable;
};
// Fresh empty aggregates are expression occurrences, never TreeLiteral values.
// Buffered elements, descriptors and own-defines need a separate initializer
// proof before being folded into either node.
struct EmptyArrayExpr {};
// ArrayElement is syntax owned exclusively by an ArrayExpr. Each ExprNode
// carries the original write/spread origin; spread's iterator protocol is an
// intrinsic throwing action distinct from evaluating its iterable child.
struct ArrayValueElement { ExprId value; };
struct ArraySpreadElement { ExprId iterable; };
struct ArrayElision {};
struct ArrayElement {
  std::variant<ArrayValueElement, ArraySpreadElement, ArrayElision> element;
  std::uint32_t elisions_before = 0;
  std::optional<ExprId> spread_start{};
};
struct ArrayExpr {
  ArgumentRange elements;
  std::uint32_t buffered = 0;
  std::uint32_t trailing_elisions = 0;
};
struct EmptyObjectExpr {};
struct PropertyRange { std::uint32_t first; std::uint32_t count; };
enum class AggregateKind : std::uint8_t { kObject, kArray };
struct ObjectExpr {
  PropertyRange properties;
  AggregateKind kind = AggregateKind::kObject;
  // Original buffer positions remain a prefix. A later own definition may
  // replace its last matching position only while preserving RHS order.
  std::uint32_t buffered = 0;
  // Missing own elements up to the last present element. Call/construct
  // expansion requires a dense argument carrier.
  std::uint32_t elisions = 0;
};
// Computed string data property by default. A verified prototype mutation has
// its own effect and no key; it is never inferred from the spelling __proto__.
// Array aggregates reuse the ordered property arena with canonical decimal keys;
// keys must equal positions including elisions and are implicit in array syntax.
// An empty buffer accessor reserves its key before a computed getter. The
// undefined child represents an absent component, never a synthesized method.
enum class ObjectPropertyEffect : std::uint8_t { kDefine, kSetPrototype, kEmptyAccessor };
enum class ObjectPropertyKind : std::uint8_t { kData, kMethod, kGetter, kSetter };
enum class PropertyKeyCoercion : std::uint8_t { kBeforeValue, kAfterValue, kPortableAfterValue };
constexpr bool CoercesKeyAfterValue(PropertyKeyCoercion coercion) {
  return coercion == PropertyKeyCoercion::kAfterValue || coercion == PropertyKeyCoercion::kPortableAfterValue;
}
struct DataProperty {
  std::optional<NameId> key; ExprId value; TreeOriginId origin;
  // An ordered own definition with native anonymous NamedEvaluation; verified
  // against the original store, private construction and creation identity.
  analysis::PropertyNameSetting name_setting = analysis::PropertyNameSetting::kNone;
  ObjectPropertyEffect effect = ObjectPropertyEffect::kDefine;
  // Evaluated exactly once before the anonymous value and own definition.
  std::optional<ExprId> computed_key;
  // Native object member: value is the FunctionExpr of a non-constructor
  // method child with this literal as home object. Getter/setter components
  // occupy separate ordered syntax entries; descriptor merging is upstream.
  // Kind never grants capture, name, effect-order or source correspondence.
  ObjectPropertyKind kind = ObjectPropertyKind::kData;
  // The key expression still executes first. Ark's computed definition
  // coerces its saved result only after the value completes successfully.
  PropertyKeyCoercion key_coercion = PropertyKeyCoercion::kBeforeValue;
  std::uint32_t elisions_before = 0;
};
// This operation is not [[Set]]. Only a field-definition destination may
// print it; ordinary function expression output must refuse it.
// Private names retain their class identity until the enclosing class owns
// publication. A synthesized spelling is not a substitute for that identity.
struct FieldDefinitionExpr {
  ExprId receiver;
  std::variant<NameId, analysis::PrivateFieldId, ComputedKey> key;
  ExprId value;
};
struct DynamicImportExpr { ExprId specifier; };
struct HostIteratorExpr { IteratorHostOperation operation; ExprId operand; };
enum class ReceiverCallSurface : std::uint8_t { kHost, kGroupedOptional, kHostApply };
struct ExplicitReceiverCallExpr {
  ExprId callee, receiver;
  ArgumentRange arguments;
  ReceiverCallSurface surface = ReceiverCallSurface::kHost;
};
// One certified array-pattern protocol action (array-patterns.md): acquire
// reads the iterable, step/close read the private pattern record. Prints only
// inside the verified contiguous ArrayPatternSurface as native `[t, ...] = e`.
struct ArrayPatternExpr {
  analysis::PatternAction action;
  ExprId operand;
  std::optional<TreeLiteral> fallback = {};
};
using TreeExpression = std::variant<TreeLiteral, SymbolExpr, GlobalNameExpr, RealmObjectExpr,
    SymbolConstructorExpr, ThisExpr, MemberExpr, PrivateFieldExpr,
                                    UnaryExpr, AwaitExpr, YieldExpr, BinaryExpr, LogicalExpr, ConditionalExpr, AssignmentExpr, UpdateExpr, SequenceExpr,
                                    CallExpr, ConstructExpr, EmptyArrayExpr, EmptyObjectExpr, ObjectExpr, FunctionExpr,
                                    ArgumentSnapshotExpr, ClassExpr, FieldDefinitionExpr, SuperCallExpr, ArrayExpr, ArrayElement, DeleteExpr, MemberMutationExpr, BigIntExpr, NewTargetExpr, ObjectRestExpr, PatternFailureExpr, RegExpExpr, TemplateObjectExpr, DynamicImportExpr, ArrayPatternExpr, NamedTdzExpr, HostIteratorExpr, ExplicitReceiverCallExpr>;
inline std::optional<HostOperation> HostOperationOf(const TreeExpression& expression) {
  if (const auto* iterator = std::get_if<HostIteratorExpr>(&expression)) {
    switch (iterator->operation) {
      case IteratorHostOperation::kAcquire: return HostOperation::kAcquireIterator;
      case IteratorHostOperation::kCheckObject: return HostOperation::kCheckObject;
    }
  }
  if (const auto* call = std::get_if<ExplicitReceiverCallExpr>(&expression);
      call && (call->surface == ReceiverCallSurface::kHost ||
               call->surface == ReceiverCallSurface::kHostApply)) return HostOperation::kCallReceiver;
  if (const auto* construct = std::get_if<ConstructExpr>(&expression))
    if (const auto* arguments = std::get_if<ArrayArguments>(&construct->arguments);
        arguments && arguments->form == ArrayArgumentForm::kHostConstructApply)
      return HostOperation::kConstructApply;
  return {};
}
struct ExprNode { TreeExpression expression; TreeOriginId origin; };
struct LabelId { std::uint32_t value; auto operator<=>(const LabelId&) const = default; };
struct BlockStmt {
  ScopeId scope;
  std::uint32_t first_child;
  std::uint32_t child_count;
  std::optional<LabelId> label;
};
enum class DeclarationForm : std::uint8_t { kVariable, kSendableFunction };
struct DeclarationStmt {
  SymbolId symbol;
  std::optional<ExprId> initializer;
  DeclarationForm form = DeclarationForm::kVariable;
};
struct ExpressionStmt { ExprId expression; };
struct IfStmt {
  ExprId condition;
  StmtId consequent;
  std::optional<StmtId> alternate;
  // Number of nested guards represented by this condition, for layout
  // comparisons with enclosing alternatives. Never controls execution.
  std::uint32_t folded_guards = 0;
};
// Canonical comparisons retain the original predicate ExprIds. The verified
// switch projection normally prints a shared discriminant and lazy case keys.
// Edge programs or a discriminant on the right require full predicates.
// Keep the operand order even when strict equality itself is symmetric.
struct SwitchStmt {
  StmtId body;
  std::optional<LabelId> label;
  bool predicate_cases = false;
};
struct SwitchCaseStmt {
  std::optional<ExprId> condition;
  StmtId body;
  // Edge programs belong to dispatch. Falling through to the body skips them.
  std::optional<ExprId> matched{}, missed{};
  bool discriminant_on_left = true;
};
// A constructor's bare return reads the receiver at function completion.
// Retain the original result expression for operand and position validation.
struct ReturnStmt {
  std::optional<ExprId> value;
  bool implicit_receiver = false;
  bool without_await = false;
};
struct ThrowStmt { ExprId value; };
struct CatchClause { SymbolId parameter; StmtId body; };
// All regions own block statements. The handler's catch scope alone binds its
// parameter; protected body/finalizer remain siblings. Syntax is not proof of
// ABC handler coverage or finally completion preservation (T09).
struct TryStmt {
  StmtId body;
  std::optional<CatchClause> handler;
  std::optional<StmtId> finalizer;
};
// Canonical verified loop ownership retains its header predicate in the body.
// LoopSyntax projects owned completion prefixes/transitions into while/for
// after verification; effects, copies and transfer identities remain here.
struct LoopStmt { StmtId body; std::optional<LabelId> label; };
// Native enumeration has a success-only key write: exhaustion never writes
// undefined. Its enumerator is intrinsic state, not a source binding.
enum class ForInBinding : std::uint8_t { kAssignment, kPerIterationLet };
struct ForInStmt {
  ExprId object;
  SymbolId key;
  StmtId body;
  ForInBinding binding = ForInBinding::kAssignment;
  std::optional<LabelId> label;
};
// Assignment form retains the original declaration and its zero-iteration
// value. Per-iteration lexical activation needs a separate certificate.
enum class ForOfBinding : std::uint8_t { kAssignment, kPerIterationLet };
enum class ForOfLowering : std::uint8_t { kLanguage, kArkInlineClose };
struct ForOfStmt {
  ExprId iterable;
  SymbolId target;
  StmtId body;
  ForOfBinding binding = ForOfBinding::kAssignment;
  std::optional<LabelId> label;
  ForOfLowering lowering = ForOfLowering::kLanguage;
  analysis::IteratorMode mode = analysis::IteratorMode::kSync;
};
// Targets are enclosing syntax owners, never CFG/region IDs. Outer transfers
// carry a preassigned label; the printer must not infer or retarget a jump.
struct BreakStmt { StmtId target; std::optional<LabelId> label; };
struct ContinueStmt { StmtId target; std::optional<LabelId> label; };
struct DebuggerStmt {};
enum class RecoveryMode : std::uint8_t { kCompleteOnly, kAllowPartial };
struct RecoveryIssueId { std::uint32_t value = 0; auto operator<=>(const RecoveryIssueId&) const = default; };
enum class RecoveryReason : std::uint8_t {
  kUnsupportedOperation, kUnsupportedControl, kUnavailableValue, kUnresolvedBinding,
  kIncompleteChild
};
struct RecoveryIssue {
  RecoveryReason reason;
  std::optional<abc::CodeOffset> begin;
  std::optional<abc::CodeOffset> end;
  std::optional<FrameSlotRangeEvidence> frame_slot_range;
};
// A readable gap, never an executable stand-in for an unknown operation.
// Builders must omit dependent statements rather than invent values across it.
struct UnrecoveredStmt {
  RecoveryIssueId issue;
  // The checked projection's inert exit leaf can keep its arena identity.
  std::optional<ExprId> exit_placeholder;
};
using TreeStatement = std::variant<BlockStmt, DeclarationStmt, ExpressionStmt, IfStmt, ReturnStmt,
                                   LoopStmt, BreakStmt, ContinueStmt, DebuggerStmt, ThrowStmt, TryStmt,
                                   UnrecoveredStmt, ForInStmt, ForOfStmt, SwitchStmt, SwitchCaseStmt>;
struct StmtNode { TreeStatement statement; TreeOriginId origin; };

// Origins/validation side tables may refer to working IDs. Executable node
// operands above never do. Combined origins share references, not PC copies.
struct OriginalSite {
  analysis::InputSiteId site;
  abc::CodeOffset pc;
  std::optional<abc::CodeOffset> original = {};
};
// Part ranges partition origin_parts in origin order. Parts reference earlier
// origins; sharing is through IDs, not overlapping adjacency-list ranges.
struct CombinedOrigin { std::uint32_t first_part; std::uint32_t part_count; };
struct ElidedOrigin {
  analysis::InputSiteId site;
  abc::CodeOffset pc;
  std::optional<abc::CodeOffset> original = {};
};
struct EdgeOrigin { analysis::EdgeId edge; };
struct EntryOrigin {};
// Structural loop syntax has no additional instruction PC. Header identity is
// provenance only; executable loop and transfer operands remain syntax IDs.
struct LoopOrigin { analysis::WorkBlockId header; };
// Lexical forward scope and normal terminal completion, distinct from loops.
struct RegionOrigin { ControlId entry; std::optional<ControlId> target; };
struct BlockExitOrigin { analysis::WorkBlockId block; };
struct TryOrigin { analysis::TryId region; };
struct BindingOrigin { SymbolId symbol; };
using TreeOrigin = std::variant<OriginalSite, CombinedOrigin, ElidedOrigin, EdgeOrigin, BindingOrigin, LoopOrigin, EntryOrigin, TryOrigin, RegionOrigin, BlockExitOrigin>;
struct BlockBoundary {
  StmtId block;
  // A zero-width position before child[index], or after all children at count.
  // Internal CFG jumps cannot be mapped to the enclosing block's exit token.
  std::uint32_t index;
};
struct FunctionExit {};
using AnchorPosition = std::variant<BlockBoundary, FunctionExit>;
struct TreeAnchor { AnchorPosition position; TreeOriginId origin; };
struct OpPlacement {
  analysis::OpId operation;
  std::variant<ExprId, StmtId, AnchorId, PropertyId> node;
};
// Prologue operations moved to complete formal syntax, not body instructions.
// This side table requires a default-signature proof before publication.
struct SignaturePlacement {
  analysis::OpId operation;
  ParameterId parameter;
  TreeOriginId origin;
};
// Correspondence for a pending-return/rethrow cleanup projection. Executable
// behavior lives in ordinary AST nodes; the printer does not read this table.
struct FinalizerComposition {
  analysis::TryId region;
  StmtId enclosure;
  struct RetainedReturn { analysis::OpId terminal; StmtId statement; };
  // Selector order of independently checked original close continuations.
  // Empty for ordinary paired cleanup and shared rethrow compositions.
  std::vector<RetainedReturn> retained_returns;
};
enum class YieldCleanupPlacement : std::uint8_t { kBranchArm, kFollowing };
struct YieldReturnComposition {
  analysis::OpId yield;
  StmtId enclosure, branch;
  std::optional<StmtId> completion;
  YieldCleanupPlacement cleanup;
  // Original private preserving RETURN stays outside native finally. Its
  // actual cleanup site becomes a break to the labelled cleanup owner, so
  // nested loops/try/finally keep their real exit and cleanup semantics.
  std::optional<StmtId> completion_block;
  std::optional<StmtId> preserving_exit;
  std::optional<StmtId> cleanup_arm;
};
enum class ParameterForm : std::uint8_t { kFrameFormals, kInvocationRest };
enum class ConstructorForm : std::uint8_t { kExplicit, kImplicit };
struct SendableDirective {
  abc::EntityOffset method, creator;
  abc::CodeOffset creation_pc;
  abc::PoolIndex target;
  // A class constructor is paired with its class buffer. A Sendable DEFINEFUNC
  // has its own target pool reference and no class buffer.
  std::optional<abc::PoolIndex> literal;
  bool operator==(const SendableDirective&) const = default;
};
class ScriptScopeProof;
class ParameterExpressionSource;
class PhasedParameterDefaults;
struct FunctionTree {
  std::shared_ptr<const PhasedParameterDefaults> phased_defaults;
  struct ClassScope {
    ClassNameBinding binding;
    ScopeId scope;
    NameId name;
  };
  struct CaptureRequirement {
    SymbolId symbol;
    analysis::CapturedSlot storage;
    analysis::CaptureDomain domain;
  };
  // Unpublished class-initializer syntax. A requirement is NOT an alias or an
  // initialized external binding. Ordinary structure/publication rejects it.
  std::optional<ClassScope> class_inner;
  std::shared_ptr<const ClassInnerScopeProof> class_scope;
  std::vector<CaptureRequirement> capture_requirements;
  // Native class absence of an explicit constructor; whole-function CFG/SSA
  // proof supplies its executable default behavior, including raw forwarding.
  ConstructorForm constructor_form = ConstructorForm::kExplicit;
  ParameterForm parameter_form = ParameterForm::kFrameFormals;
  HomeObjectBinding home_object = HomeObjectBinding::kNone;
  bool ImplicitConstructor() const { return constructor_form == ConstructorForm::kImplicit; }
  // Original guard operations retained as non-executing source anchors.
  // The adapter proves the same derived protocol or an initialized captured
  // receiver preserved through its complete original creation family.
  std::vector<analysis::OpId> receiver_guards;
  std::optional<DerivedNativeProtocol> derived_protocol;
  RouteInputIdentity identity;
  abc::EntityOffset method;
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  FunctionOwnerId owner;
  CallableKind callable;
  bool approximate_resume = false;
  bool approximate_import_branch = false;
  std::vector<abc::CodeOffset> assumed_parent_reads{};
  // The proved allocation separates invocation-time source events from the
  // generator body. An ordinary class method keeps a private native generator.
  std::optional<abc::CodeOffset> generator_invocation_end;
  // Pinned Ark explicit return settles the resumed value on either await outcome.
  bool ark_async_generator_return = false;
  bool approximate_async_prelude = false;
  bool approximate_rest_close = false;
  std::optional<abc::CodeOffset> repeated_receiver_frame{};
  Strictness strictness;
  std::optional<SymbolId> self;
  ScopeId parameter_scope;
  ScopeId body_scope;
  std::optional<ScopeId> capture_scope;
  StmtId body;
  std::vector<TreeParameter> parameters;
  std::vector<TreeCapture> captures;
  std::vector<TreeScope> scopes;
  std::vector<TreeSymbol> symbols;
  std::vector<std::u16string> names;
  std::vector<std::u16string> texts;
  std::vector<ExprNode> expressions;
  std::vector<DataProperty> properties;
  std::vector<ExprId> arguments;
  // Implicit lexical references owned by FunctionExpr, not runtime arguments.
  // The child capture table must match these before a family can be published.
  std::vector<SymbolId> closure_captures;
  std::vector<StmtNode> statements;
  std::vector<StmtId> children;
  std::vector<TreeOrigin> origins;
  std::vector<TreeOriginId> origin_parts;
  std::vector<TreeAnchor> anchors;
  std::vector<OpPlacement> operations;
  std::vector<SignaturePlacement> signature;
  std::vector<RecoveryIssue> recovery_issues;
  // A representative binding view reconstructs the body on ordinary arrivals.
  // It cannot certify lexical reads after a caught iterator-close failure.
  std::shared_ptr<const ConditionalFrameBinding> conditional_binding_join;
  std::shared_ptr<const CloseFrameSelection> close_frame_selection;
  std::optional<abc::CodeOffset> close_frame_entry_access;
  // A constructor with a non-inert parameter prologue must emit its public
  // initializer at this exact original boundary, never at method entry.
  std::optional<abc::CodeOffset> delayed_instance_call;
  // Block-indexed physical slot order for native Ark lexical capture.
  std::vector<std::vector<SymbolId>> native_capture_slots;
  std::optional<ScopeId> module_scope;
  std::vector<TreeModuleAlias> modules;
  // Creation-proven runtime name. Without self, computed data-property
  // NamedEvaluation preserves it without depending on a mutable intrinsic.
  // NamedFunction self uses this spelling; CreationBinding keeps it distinct
  // from the private const and uses the same computed naming boundary.
  // Empty strings are names too; absence is missing evidence, not an empty name.
  std::optional<NameId> inferred_name;
  // All forms name this exact callable immutably. CreationBinding uses a
  // private creation-time const. ModuleEntryInput requires a loader binding.
  SelfForm self_form = SelfForm::kNamedFunction;
  InvocationForm invocation = InvocationForm::kDeclared;
  // LabelId -> loop or block statement, function-local and separate from names.
  std::vector<StmtId> labels;
  std::vector<FinalizerComposition> finalizers;
  std::vector<YieldReturnComposition> yield_returns;
  // Invocation-private identity used only by a closed VM Hole protocol.
  std::optional<SymbolId> hole;
  std::optional<ConcurrentDirective> concurrent;
  std::optional<SendableDirective> sendable;
  analysis::ModuleDomain module_domain = analysis::ModuleDomain::kOrdinary;
  std::shared_ptr<const ParameterExpressionSource> parameter_expressions;
  std::optional<abc::EntityOffset> script_record;
  std::shared_ptr<const ScriptScopeProof> script_scope;
};
// FunctionTree is the direct printer input, not a source-publication token.
// Structural safety checks do not imply complete recovery or IR equivalence.
struct TreeStorage { std::size_t bytes; std::uint64_t work; };
inline bool IsReceiverGuard(const FunctionTree& tree, analysis::OpId operation) {
  return std::binary_search(tree.receiver_guards.begin(), tree.receiver_guards.end(), operation);
}
}  // namespace abcd::source
#endif

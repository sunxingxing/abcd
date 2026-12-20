// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECOVERY_FLOW_H_
#define ABCD_SOURCE_RECOVERY_FLOW_H_
#include "expression_transport.h"
#include "tree_structure.h"
#include "expression_observation.h"
#include "primitive_value.h"
#include "original_flow.h"
#include "flow_scopes.h"
#include "cell_access.h"
#include "truth_domains.h"
#include <limits>
#include <memory_resource>
#include <span>
#include <vector>
#include <type_traits>
namespace abcd::source {
struct FlowPoint { std::uint32_t value = 0; auto operator<=>(const FlowPoint&) const = default; };
// Checked raw result and its current source evaluation interval. The normal
// continuation excludes the throwing route and never certifies a later store.
// Missing entries are correspondence gaps, not permission to reuse raw effects.
struct FlowOriginalResult { ExprId expression; FlowPoint entry,normal; };
// The completed input may lead to a shared source decision point. Keep its
// own entry/normal interval: the successor alone cannot establish this
// occurrence's execution. This fact does not identify a selected value.
struct FlowOriginalControl {ExprId expression;FlowPoint entry,normal;OriginalControlKind kind;std::optional<PureTruthTest> test;};
struct FlowControlDomains {TruthDomains evaluated,true_values,false_values;};
// A folded pure test has Before/Commit on its qualified input domain, not an
// unconditional physical point. Resolve the operation through the current
// control occurrence; never discard its path by using input.normal alone.
struct FlowControlPhase {analysis::OpId operation;};
// Interior states of a verified native action composition have no individual
// physical point. Keeping them typed prevents pre-guard values or effects from
// borrowing the native action's successful completion.
struct FlowRegionPhase {OriginalActionRegionId region;};
// Hoisted invocation creation has a value relationship, not a physical raw
// control point. Its source initialization remains outside body handlers.
struct FlowInvocationPhase {ParameterId parameter;};
// An erased initialized guard qualifies a captured value. Its VM location is
// not the load's physical action or a later expression's completion.
struct FlowGuardPhase {analysis::OpId operation;};
// A shared raw binding guard has alternative physical native BindThisValue
// ports on disjoint construction paths. It is never an ignored anchor.
struct FlowDerivedBindingPhase {
  analysis::OpId operation;
};
struct FlowForwardedTryPhase {analysis::TryId region; analysis::WorkBlockId block;};
struct FlowForwardedPhase {StmtId statement; analysis::WorkBlockId block;};
enum class FlowIterationPhaseKind : std::uint8_t { kPrivate, kBindingCommit };
struct FlowIterationPhase { IteratorProtocolId protocol; analysis::WorkBlockId original; FlowIterationPhaseKind kind=FlowIterationPhaseKind::kPrivate; };
using FlowOriginalPhase =
    std::variant<FlowPoint, FlowControlPhase, FlowRegionPhase,
                 FlowInvocationPhase, FlowGuardPhase, FlowDerivedBindingPhase,
                 FlowForwardedPhase, FlowForwardedTryPhase, FlowIterationPhase>;
struct FlowIterationEvent {ForOfEventKind kind;FlowPoint before,commit,thrown;};
struct FlowIteratorAwait { FlowPoint before, resumed, rejected; };
// A native close is effectful and has completion-dependent exception priority.
// It is never a transparent handler forwarding record.
enum class FlowCompletion : std::uint8_t;
struct FlowPendingPayload { FlowPoint entry; bool operator==(const FlowPendingPayload&)const=default; };
struct FlowCloseErrorPayload { FlowPoint operation; bool operator==(const FlowCloseErrorPayload&)const=default; };
using FlowClosePayload=std::variant<FlowPendingPayload,FlowCloseErrorPayload>;
struct FlowCloseOutcome {
  analysis::CloseOutcomeKind outcome;
  analysis::PendingCompletionKind completion;
  FlowClosePayload payload;
  FlowPoint target;
};
struct FlowCloseAwait { FlowIteratorAwait port; FlowCloseOutcome outcome; };
inline constexpr std::size_t kCloseOutcomeCount=static_cast<std::size_t>(analysis::CloseOutcomeKind::kPrimitiveResult);
struct FlowIterationClose {
  StmtId loop;
  analysis::PendingCompletionKind pending;
  FlowPoint entry,read,missing,call,check,success,getter_error,call_error,primitive;
  FlowPoint target,thrown;
  FlowCompletion completion;
  std::array<FlowCloseOutcome,kCloseOutcomeCount> outcomes;
  // Ark tests the activation's closed state before reading return. The
  // taken branch retains this close's incoming completion unchanged.
  std::optional<FlowPoint> guard_bypass;
  std::optional<FlowCloseAwait> await;
};
struct FlowIteration {
  StmtId statement;
  FlowPoint rhs,done,write,commit,body,exit,thrown;
  std::optional<FlowPoint> finalizer;
  std::array<FlowIterationEvent,kForOfEventCount> events;
  std::uint32_t throw_close;
  std::optional<StmtId> enclosing;
  std::optional<FlowIteratorAwait> await;
};
// Native ports are separate even when a VM result has no source expression.
struct FlowEnumeration {
  StmtId statement;
  FlowPoint rhs, acquire_before, acquire_commit, next_before, next_commit;
  FlowPoint done, key_write, key_commit, body, exit;
  FlowPoint thrown;
  std::optional<FlowPoint> finalizer;
};
// Commits are path qualified; only initialized commits define the formal in
// the residual. The raw argument value has no fabricated source ExprId.
enum class ParameterEventStage : std::uint8_t { kTest, kInitializer, kGuard, kCellCommit };
enum class ParameterExceptionPort : std::uint8_t {
  kNone,
  kCaller,
  kDomainImpossible
};
struct FlowParameterExpressionEvent {
  ParameterId parameter;
  analysis::OpId operation;
  ParameterEventStage stage;
  FlowPoint before, commit;
  std::optional<FlowPoint> exception;
  ParameterExceptionPort exception_kind = ParameterExceptionPort::kNone;
  bool operator==(const FlowParameterExpressionEvent&) const = default;
};
struct FlowParameterGuard {
  ExprId expression;
  analysis::OpId operation;
  FlowPoint before, commit;
};
struct FlowParameterDefault {
  ParameterId parameter;
  FlowPoint argument, decision, provided, missing, initialized;
  ExprId initializer;
  FlowPoint caller_exception;
};
struct FlowDefinitionId { std::uint32_t value = 0; auto operator<=>(const FlowDefinitionId&) const = default; };
struct FlowInputId { std::uint32_t value = 0; auto operator<=>(const FlowInputId&) const = default; };
struct DiscardedId { std::uint32_t value = 0; auto operator<=>(const DiscardedId&) const = default; };
// An ignored expression result, with effects composed by the semantic adapter.
// Membership does not authorize changing control or binding lifetime.
struct DiscardedEvaluation {
  StmtId statement;
  ExpressionEvaluation effect = ExpressionEvaluation::kInert;
  // An initializer's result feeds this binding rather than an external value.
  // Value demand does not by itself authorize removing its lexical completion.
  std::optional<SymbolId> initializer;
  std::optional<ExprId> evaluation;
};
enum class FlowCompletion : std::uint8_t { kNormal, kThrow, kReturn, kJump, kTaken, kNotTaken, kResumeNext, kResumeThrow, kResumeReturn, kConservativeCleanup };
enum class FlowDefinitionKind : std::uint8_t {
  kParameter,
  kRestParameter,
  kUndefined,
  kInitializer,
  kAssignment,
  kUpdate,
  kCatch,
  kUndefinedStore,
  kFunctionSelf,
  kIterationCopy,
  kClassInner
};
enum class FlowEventKind : std::uint8_t { kControl, kTruthBranch, kNullishBranch, kRead, kEvaluation, kAggregateDefinition, kEnterScope, kLeaveScope, kDefinition, kSuspend, kPropertyReference, kEnterLoopEnvironment, kCopyInput, kEnterIterationEnvironment, kLeaveLoopEnvironment, kEnumerationAcquire, kEnumerationNext, kEnumerationBind, kConcurrentNotification, kObjectSpread, kObjectPrototype };
enum class FlowValueUse : std::uint8_t { kUnmodeled, kDiscarded, kObserved };
enum class FlowWriteEffect : std::uint8_t { kObservable, kInert };
enum class FlowBindingExposure : std::uint8_t { kObservable, kPrivate };
struct SourceRegionId {std::uint32_t value=0;auto operator<=>(const SourceRegionId&)const=default;};
struct SourcePosition {std::size_t value=0;auto operator<=>(const SourcePosition&)const=default;};
struct SourceRegion {SourcePosition first,last;};
struct OriginalBindingScope {std::optional<SourceRegionId> region;};
struct ProjectedBindingScope {SourceRegionId region;};
struct UnmodeledBindingScope {};
// Explicit external environment: self/module/capture/parameter activation
// encloses the body. Absence of a local region never establishes this fact.
struct EnclosingBindingScope {};
// Lexical containment only: dynamic cell identity, initialization completion
// and source spelling remain separate obligations. Missing projection facts
// cannot authorize access to a narrowed declaration.
using SourceBindingScope=std::variant<OriginalBindingScope,ProjectedBindingScope,UnmodeledBindingScope,EnclosingBindingScope>;
// A canonical inner scope shadows this enclosing binding's source spelling.
// Missing region is an explicit precision gap; this fact never merges cells.
struct SourceBindingShadow {
  SymbolId binding;
  std::optional<SourceRegionId> region;
  // Canonical shadowing identity enables current retention projection. Absent
  // on legacy facts: preserve their conservative region, never guess identity.
  std::optional<SymbolId> shadowing;
};
enum class SourceNameResolution : std::uint8_t {kResolved,kShadowed,kUnavailable,kUnmodeled,kAmbiguous};
struct SourceNameRange {SourceSpellingId spelling;SourceRegion region;SymbolId binding;};
struct SourceNameIndex {
  std::vector<SourceNameRange> ranges;
  std::vector<SourceNameResolution> precision;
  // Nearest retained spelling at each binding entry, including elided entries.
  // Coincident local regions share a peer identity for declaration conflicts.
  std::vector<std::optional<SymbolId>> enclosing;
  std::vector<std::optional<SymbolId>> scope_peer;
};
struct SourceNameQuery {std::variant<SymbolId,NameId> name;std::optional<StmtId> owner;};
struct UnmodeledSourceAllocation {};
// Transitional native-loop contract: existing placement/confinement/capture
// proofs preserve completed scalar values, but do not certify dynamic units.
// Keep this contract explicit until copied iteration environments replace it.
struct LegacyLoopAllocation {};
// Native header entry allocation, distinct from the copied iteration units.
struct NativeLoopAllocation {StmtId loop,entry;};
using SourceAllocation=std::variant<UnmodeledSourceAllocation,ScopeId,LegacyLoopAllocation>;
// The syntax census owns these coordinates and spelling identities. A native
// loop projection can replace occurrence coordinates without replacing names.
struct SourceScopeLayout {
  std::vector<SourceRegion> regions;
  std::vector<std::optional<SourcePosition>> occurrences;
  std::vector<SourceSpellingId> spellings;
  std::vector<std::optional<SourceSpellingId>> names;
  // Optional inverse of a bijective spelling table. Only symbol identity
  // survives a projection. Presence and lexical ranges always come from it.
  std::vector<SymbolId> spelling_owners;
};
struct SourceScopeProjection {
  std::span<const SourceRegion> regions;
  std::span<const std::optional<SourcePosition>> occurrences;
  std::span<const SourceBindingScope> bindings;
  std::span<const SourceBindingShadow> shadows;
  std::span<const std::uint8_t> unique_spellings;
  std::span<const SourceSpellingId> spellings;
  std::span<const std::optional<SourceSpellingId>> names;
  // Region-indexed current allocation provenance, published by the shared
  // lexical census. Absence denotes an unmodeled projected environment;
  // region positions and original SymbolId scopes cannot infer its unit.
  std::span<const SourceAllocation> allocations;
  // Actual native BoundNames, indexed by binding, not lexical-region peers.
  std::span<const std::optional<NativeLoopAllocation>> loop_allocations;
  // Actual native header occurrences, including descendants of declarators.
  std::span<const std::optional<StmtId>> loop_owners;
  // Synchronous input. The graph takes a share of the immutable owner.
  const std::shared_ptr<const SourceScopeLayout>* fixed_layout = nullptr;
};
// A lexical scope activation allocates a new unit on every visit. ScopeId
// names the allocation site, never the dynamic cell. Completion-only inputs
// keep synthetic graph contracts; enclosing units have independent stability
// and exposure proofs. Projected lexical scopes remain a separate obligation.
struct CompletionOnlyLifetime {auto operator<=>(const CompletionOnlyLifetime&)const=default;};
struct EnclosingBindingLifetime {auto operator<=>(const EnclosingBindingLifetime&)const=default;};
struct UnmodeledBindingLifetime {auto operator<=>(const UnmodeledBindingLifetime&)const=default;};
struct ScopeBindingLifetime { ScopeId scope; FlowPoint enter,leave; auto operator<=>(const ScopeBindingLifetime&)const=default;};
struct LoopBindingLifetime {StmtId loop;auto operator<=>(const LoopBindingLifetime&)const=default;};
using FlowBindingLifetime=std::variant<CompletionOnlyLifetime,EnclosingBindingLifetime,ScopeBindingLifetime,UnmodeledBindingLifetime,LoopBindingLifetime>;
struct FlowOriginalUnit {
  std::optional<ScopeId> original; // Absence is the unchanged enclosing unit.
  FlowBindingLifetime current;
  std::optional<FlowPoint> allocation;
  std::optional<OriginalCellActivation> original_activation;
};
struct FlowBinding {
  BindingKind kind;
  FlowBindingExposure exposure = FlowBindingExposure::kObservable;
  std::optional<StmtId> declaration;
  std::optional<FlowDefinitionKind> initialization;
  SourceBindingScope scope=OriginalBindingScope{};
  bool unique_spelling=true;
  // Semantic adapter proof: body-entry identity cannot be changed by mapped
  // arguments, unknown captures or unmodeled signature evaluation. Immutable
  // values separately reject body writes; current-copy equality kills at each
  // successful write. Neither analysis grounds local activation identities.
  bool stable_entry=false;
  // Absence belongs to legacy graph clients. Current/trial source adapters
  // always publish this fact; it neither permits writes nor grants invariance.
  std::optional<CellVisibility> cell_access;
  [[nodiscard]] bool MayBeChangedByUserCode() const {
    if(cell_access)return *cell_access!=CellVisibility::kClosed;
    return exposure!=FlowBindingExposure::kPrivate&&!stable_entry;
  }
  FlowBindingLifetime lifetime=CompletionOnlyLifetime{};
  // First allocation must precede declaration completion. This is an order
  // certificate, never equality of cells across copied loop environments.
  std::optional<FlowPoint> allocation;
};
enum class FlowReferenceKind : std::uint8_t { kRead, kWrite };
using FlowReferenceSite=std::variant<ExprId,StmtId>;
// The route of a throw to its current destination, not ambient return/jump
// cleanup. A local catch is reached before an enclosing finally executes.
struct FlowExceptionContext {
  FlowPoint thrown;
  std::optional<FlowPoint> finalizer;
  auto operator<=>(const FlowExceptionContext&) const = default;
};
// Native action boundaries follow operand evaluation. Reference preparation
// precedes access; an update's conversion follows its captured read. Normal
// completion includes successful source writeback, never the throwing route.
struct FlowAction {FlowPoint before,normal;FlowExceptionContext exceptions;};
struct FlowDerivedConstruction {
  ExprId expression;
  FlowAction construction, binding;
};
struct FlowDerivedBinding {
  analysis::OpId guard;
  FlowAction action;
};
struct FlowClassInitialization {
  ExprId expression;
  FlowPoint allocation, inner, before, commit;
  FlowExceptionContext exceptions;
};
// Native signature evaluation belongs to the invocation, outside body handlers.
// Parameter ordinal identifies the source value; storage and later reads are
// separate. Creation succeeds before the initialization definition commits.
struct FlowInvocationValue {ParameterId parameter;FlowPoint creation;FlowDefinitionId definition;};
// Static data literals allocate before their ordered value evaluations. Each
// own definition follows its value's normal completion; no inherited setter,
// proxy trap or key conversion belongs to these fresh ordinary aggregates.
struct FlowAggregate {
  ExprId expression;
  FlowPoint allocation,allocated,normal;
  PropertyRange properties;
  FlowExceptionContext exceptions;
};
// A verified private array printed as positional arguments has no source
// allocation/result or property writes. Its ordered value evaluations remain.
struct FlowArgumentCarrier {ExprId expression;FlowPoint entry,normal;PropertyRange properties;};
// Native argument-snapshot lowering guards each slot by invocation arity.
// Both edges remain possible until the common model knows that arity.
struct FlowSnapshotSlot {ExprId snapshot;std::uint32_t ordinal;FlowPoint branch,value,normal;};
// One current correspondence for phases and exception routes. Before/context
// come from the action; normal denotes raw Commit, following the separately
// checked result projection when present or the physical write otherwise.
// A throwing endpoint has no normal completion; this is not a result domain.
struct FlowMemberUpdate { ExprId expression; MemberMutationExpr syntax; FlowAction get, calculation, set; std::optional<FlowAction> conversion; };
// ECMA-262 13.4: conversion can call/throw after GetValue, whereas arithmetic
// on its Number/BigInt result precedes successful lexical writeback. These
// native ports do not themselves certify any original bytecode correspondence.
struct FlowNumericUpdate {
  ExprId expression;
  UpdateExpr syntax;
  FlowPoint read;
  FlowAction conversion, calculation, set;
};
struct FlowOriginalAction {FlowPoint before;std::optional<FlowPoint> normal;FlowExceptionContext exceptions;};
// Only the exception of the enclosing native class action. The member's
// original Before/Commit and result must still have their own correspondence.
[[nodiscard]] std::optional<FlowOriginalAction> FindClassMemberExceptionAction(
    const RecoveryFlow&, analysis::OpId);
// Statement actions share the same Before/Commit/exception contract as
// expression actions. Payload evaluation precedes return/throw endpoints;
// a normal statement's next point is its own successful completion.
struct FlowStatementAction {OriginalStatementKind kind;FlowOriginalAction action;};
struct FlowOriginalException {
  FlowPoint before, thrown;
  // When present, the native action throws to this private handler first.
  std::optional<FlowPoint> yield_relay{};
};
struct FlowForwardedException {FlowPoint before,thrown; ForInExceptionExitId exit; analysis::WorkBlockId handler; analysis::ValueId payload;};
// A contract-excluded failure has no physical source throw point. Keeping it
// distinct from both a mapped route and missing evidence prevents borrowing
// a declaration/scope entry as the VM allocation action.
struct FlowExcludedResourceFailure {};
// The array proof established an own length on an unescaped allocation or
// an advance of its numeric cursor. Neither can execute user code.
struct FlowExcludedArrayCursorFailure {};
// The verified receiver remains initialized at the original check.
struct FlowExcludedReceiverCheckFailure {};
// Enumeration completion tests use the proved key-or-undefined value domain.
struct FlowExcludedEnumerationTestFailure {};
struct FlowExcludedYieldReturnTestFailure {};
// Verified close relation has no matching exceptional arrival for this edge.
struct FlowExcludedCloseFailure {};
// This exclusion is conditional on the current input's provenance. The joint
// solver carries both its value and completion dependencies into the handler;
// changing initialization, occurrence or cell identity withdraws raw catch caps.
struct FlowExcludedGuardFailure {ExprId value;FlowPoint input,target;};
// Conditional on the original Number input's value AND completion provenance,
// not an unconditional nonthrowing flag for a changed recovery projection.
struct FlowExcludedNumberFailure {ExprId value;std::optional<FlowPoint> input;FlowPoint target;};
enum class FlowIterationFailureKind : std::uint8_t { kStep, kCloseRead, kCloseCall, kCloseCheck, kPrivate, kCloseAwait };
struct FlowIterationException {IteratorProtocolId protocol;std::uint32_t original_exit;std::optional<FlowPoint> before;FlowPoint thrown;FlowIterationFailureKind kind=FlowIterationFailureKind::kStep;};
// Source Before of a checked close activation that reaches this original
// exceptional exit. Missing entries keep partial port coverage explicit.
struct FlowCloseFailureArrival {
  std::uint32_t exit;
  std::optional<FlowPoint> entry;
  auto operator<=>(const FlowCloseFailureArrival&) const = default;
};
struct FlowForwardedTryDispatch {std::uint32_t exit;analysis::TryId region;};
using FlowOriginalFailure=std::variant<FlowOriginalException,FlowForwardedException,FlowForwardedTryDispatch,FlowExcludedResourceFailure,FlowExcludedGuardFailure,FlowIterationException,FlowExcludedNumberFailure,FlowExcludedArrayCursorFailure,FlowExcludedEnumerationTestFailure,FlowExcludedReceiverCheckFailure,FlowExcludedYieldReturnTestFailure,FlowExcludedCloseFailure>;
enum class FlowOriginalRouteCoverage : std::uint8_t {kUnmodeled,kComplete};
struct FlowReference {
  FlowPoint point;
  SymbolId binding;
  FlowReferenceKind kind;
  // Statement sites denote lexical initialization or projected writes. Expression
  // sites retain source identity even when forwarded to a new flow position.
  FlowReferenceSite site;
  // Retain the handler/cleanup route even if the reference itself is proved
  // nonthrowing. Moving a producer here must preserve its exceptional route.
  std::optional<FlowExceptionContext> exceptions;
  // Current occurrence owner, transported through replacement/forwarding.
  // The source expression identity alone cannot locate a moved evaluation.
  std::optional<StmtId> owner;
  // Original operand occurrences, distinct from current projected binding.
  std::optional<OriginalInputRange> original;
};
struct FlowUnitCapture {FlowPoint point;SymbolId binding;};
struct FlowReferenceId {std::uint32_t value;};
struct FlowPropertyId {std::uint32_t value=0;auto operator<=>(const FlowPropertyId&)const=default;};
enum class FlowPropertyPhase : std::uint8_t {kAcquisition,kReceiver,kKey,kAccess};
struct FlowPropertySite {FlowPropertyId reference;FlowPropertyPhase phase;auto operator<=>(const FlowPropertySite&)const=default;};
// ECMA-262 2025 13.3.3/6.2.5: acquisition retains base/unconverted key.
// GetValue/PutValue check the receiver, convert the key, then Get/Set.
// Ordinary assignment evaluates RHS between acquisition and PutValue. For
// super, prototype lookup precedes the RHS while PutValue still converts the key.
struct FlowPropertyReference {
  FlowPoint acquisition,receiver,key_conversion,access,normal;
  FlowReferenceKind kind;
  ExprId site,base;
  MemberKey key;
  FlowExceptionContext exceptions;
  std::optional<StmtId> owner;
  // Checked original operands, not current binding/cell identity proofs.
  std::optional<OriginalInputRange> original_base,original_key;
  analysis::PropertyLookup lookup = analysis::PropertyLookup::kObject;
};
// Free lexical names are observations, not bindings with local definitions.
// Their original expression and current owner are distinct after forwarding.
struct FlowNameReference {
  FlowPoint point;
  NameId name;
  ExprId site;
  std::optional<StmtId> owner;
};
struct LoopSyntax;
struct BindingInitializer;
struct DeclarationValue;
struct DeclarationCompletion;
// A captured value belongs to this read occurrence, not the current binding
// at its eventual commit. Native environment copies produce this input once;
// demand/value consumers must preserve the old-value dependency across resets
// and intervening conversions. Definition kind owns any numeric transformation;
// merely having a captured input is not a copy/equality certificate.
struct FlowCapturedValue {FlowPoint point;SymbolId binding;auto operator<=>(const FlowCapturedValue&)const=default;};
// Implicit action operands use the value at their read, never the binding at
// conversion or commit. Current/trial builders publish the same dependency;
// the joint solve owns its kinds, independently of the action's result kinds.
struct FlowCapturedInput {
  FlowPoint action;
  FlowCapturedValue value;
  analysis::ValueKinds kinds=analysis::ValueKinds::Language();
};
struct FlowEnumerationDefinition { StmtId statement; std::optional<ForInKeyCommit> original; };
struct FlowDefinition {
  FlowPoint point;
  SymbolId binding;
  FlowDefinitionKind kind;
  std::optional<SymbolId> copy;
  std::optional<ExprId> value;
  std::optional<StmtId> declaration;
  std::optional<ExprId> write;
  FlowWriteEffect effect = FlowWriteEffect::kObservable;
  // Conditional provenance from the checked original write. The common value
  // dependency analysis decides whether its domain survived this projection.
  const OriginalSourceDefinition* original=nullptr;
  std::optional<FlowCapturedValue> input;
  // Catch activation is a source definition, distinct from its later staging
  // stores. Pending-value precision depends on current incoming completions.
  const OriginalCatchBinding* original_catch=nullptr;
  std::optional<FlowPoint> catch_entry;
  // Success-edge key commit, not the raw next result on exhaustion.
  std::optional<FlowEnumerationDefinition> enumeration;
  std::optional<StmtId> iteration;
  // The semantic adapter owns both expression and statement write positions.
  // Kind still distinguishes lexical completion from assignment/slot writes;
  // a site alone never authorizes deleting initialization or binding lifetime.
  [[nodiscard]] std::optional<FlowReferenceSite> WriteSite() const {
    if(write)return FlowReferenceSite{*write};
    if(declaration)return FlowReferenceSite{*declaration};
    return std::nullopt;
  }
};
// Language statement ownership is adapted once by the flow builder. These
// conservative completion/progress obligations are independent of layout and
// expression effects; an empty loop still may not terminate.
enum class FlowStatementCompletion : std::uint8_t {kNormal,kAbrupt,kCleanup,kJump};
enum class FlowStatementProgress : std::uint8_t {kFinite,kMayRepeat};
// Required grammar positions may have no observable computation. Keep the
// container itself without manufacturing effects that retain its ancestors.
enum class FlowStatementRetention : std::uint8_t {kOptional,kRequired};
struct FlowStatement {
  std::optional<StmtId> parent;
  FlowStatementCompletion completion=FlowStatementCompletion::kNormal;
  FlowStatementProgress progress=FlowStatementProgress::kFinite;
  // Actual continuation/repetition identities from the language adapter.
  // Missing evidence stays conservative; source layout is never a substitute.
  std::optional<FlowPoint> normal_exit,repeat_point;
  // Mandatory entry evaluation runs once at this statement, before its owned
  // control region. Its original scope/handler and expression identity remain.
  std::optional<ExprId> entry_value;
  FlowStatementRetention retention=FlowStatementRetention::kOptional;
  std::optional<FlowPoint> abrupt;
};
// Conditional raw proofs are valid only for an unchanged execution cone.
// This is adapter provenance, not a claim that projected code is inequivalent
// or that raw effects equal source effects. Legacy graph clients lack it.
enum class FlowProvenance : std::uint8_t {kUnmodeled,kPreserved,kChanged};
enum class FlowReadCompletion : std::uint8_t {kUnproved,kInitialized};
// One link in a bounded flow arena. Check the size_t conversion before
// reserving the terminal representation. No completion edges are discarded.
class FlowLink {
 public:
  FlowLink() = default;
  FlowLink(std::nullopt_t) {}
  FlowLink(std::size_t index) {
    if (index >= kEnd) throw TreeStructureError::kResourceLimit;
    index_ = static_cast<std::uint32_t>(index);
  }
  [[nodiscard]] bool has_value() const { return index_ != kEnd; }
  explicit operator bool() const { return has_value(); }
  [[nodiscard]] std::uint32_t operator*() const { return index_; }
  void reset() { index_ = kEnd; }
  bool operator==(const FlowLink&) const = default;
 private:
  static constexpr auto kEnd = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t index_ = kEnd;
};
// Flow events refer to bounded arenas. Keep the ID type while reserving the
// unreachable slot for absence. A malformed ID cannot become a missing fact.
template <class Id> class FlowOptionalId {
 public:
  FlowOptionalId() = default;
  FlowOptionalId(std::nullopt_t) {}
  FlowOptionalId(Id id) : id_(id) {
    if (id.value == kAbsent) throw TreeStructureError::kOwnership;
  }
  FlowOptionalId(std::optional<Id> id) {
    if (id) *this = FlowOptionalId(*id);
  }
  [[nodiscard]] bool has_value() const { return id_.value != kAbsent; }
  explicit operator bool() const { return has_value(); }
  operator std::optional<Id>() const {
    if (has_value()) return id_;
    return {};
  }
  [[nodiscard]] const Id& operator*() const { return id_; }
  [[nodiscard]] const Id* operator->() const { return &id_; }
  void reset() { id_ = Id{kAbsent}; }
  bool operator==(const FlowOptionalId&) const = default;
  bool operator==(Id id) const { return has_value() && id_ == id; }
  bool operator==(const std::optional<Id>& id) const {
    return id ? *this == *id : !has_value();
  }
 private:
  static_assert(std::is_same_v<decltype(Id::value), std::uint32_t>);
  static constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();
  Id id_{kAbsent};
};
struct FlowEvent {
  bool operator==(const FlowEvent&) const = default;
  FlowEvent() = default;
  FlowEvent(FlowEventKind type, FlowOptionalId<SymbolId> symbol = {},
            FlowOptionalId<FlowDefinitionId> write = {}, FlowOptionalId<ExprId> site = {},
            FlowOptionalId<ScopeId> environment = {})
      : kind(type), read(symbol), definition(write), expression(site), scope(environment) {}
  // Keep the four byte-sized tags together, followed by the full-width IDs.
  FlowEventKind kind = FlowEventKind::kControl;
  // Intrinsic effect at this event, refined with binding completion. State
  // reads and successful writes remain observations even when this is inert.
  ExpressionEvaluation effect = ExpressionEvaluation::kInert;
  FlowProvenance provenance=FlowProvenance::kUnmodeled;
  // Current-projection must-initialization at this lexical GetValue only.
  // It says nothing about a subsequent conversion, call or successful store.
  FlowReadCompletion read_completion=FlowReadCompletion::kUnproved;
  FlowOptionalId<SymbolId> read;
  FlowOptionalId<FlowDefinitionId> definition;
  FlowOptionalId<ExprId> expression;
  FlowOptionalId<ScopeId> scope;
  FlowOptionalId<DiscardedId> discarded;
  FlowOptionalId<StmtId> owner;
  FlowOptionalId<FlowPropertyId> property_id;
  void SetProperty(FlowPropertySite site) {
    property_id = site.reference;
    property_phase = site.phase;
  }
  [[nodiscard]] std::optional<FlowPropertySite> Property() const {
    if (!property_id) return {};
    return FlowPropertySite{*property_id, property_phase};
  }
  FlowOptionalId<FlowInputId> input;
  FlowLink incoming, outgoing;
  FlowOptionalId<StmtId> loop_environment;
  // Explicit throw evaluates this value before publishing the exception.
  // Implicit exceptions/resume failures have no known language payload.
  FlowOptionalId<ExprId> thrown_value;
  // Exact current intrinsic phases from the sole language semantic table.
  // Missing facts retain the conservative Required fallback for graph clients.
  std::optional<SourceEffects> effects;
  [[nodiscard]] bool NonThrowingIterationBinding() const {
    return kind == FlowEventKind::kEnumerationBind && effects &&
        effects->exceptional == analysis::ExceptionalCompletion::kImpossible;
  }
  FlowPropertyPhase property_phase = FlowPropertyPhase::kAcquisition;
  bool entry_evaluation : 1 = false;
  bool original_effect_valid : 1 = false;
  // Exact private carry intrinsic checked in this projection. Effects are
  // already split at the corresponding raw read, write and throw boundaries.
  bool carried_intrinsic : 1 = false;
  // A successful read of this invocation's receiver dominates this exact
  // native GetThisBinding. Projection edits must establish the fact anew.
  bool initialized_receiver_read : 1 = false;
  bool initialized_capture_read : 1 = false;
  [[nodiscard]] bool ResetsScopeUnit() const {
    return kind==FlowEventKind::kEnterScope||kind==FlowEventKind::kLeaveScope;
  }
  [[nodiscard]] bool ResetsLoopUnit() const {
    return kind==FlowEventKind::kEnterLoopEnvironment||kind==FlowEventKind::kEnterIterationEnvironment||
        kind==FlowEventKind::kLeaveLoopEnvironment;
  }
  [[nodiscard]] bool MayInvokeUserCode(FlowCompletion completion) const {
    return MayInvokeUserCode(completion, effect, effects);
  }
  [[nodiscard]] static bool MayInvokeUserCode(FlowCompletion completion,
      ExpressionEvaluation effect, const std::optional<SourceEffects>& effects) {
    if(completion==FlowCompletion::kConservativeCleanup)return true;
    if(!effects)return effect==ExpressionEvaluation::kRequired;
    switch(completion) {
      case FlowCompletion::kThrow:case FlowCompletion::kResumeThrow:
        return HasLanguageEffect(effects->before_throw,analysis::LanguageEffect::kUserCode);
      case FlowCompletion::kNormal:case FlowCompletion::kReturn:case FlowCompletion::kJump:
      case FlowCompletion::kTaken:case FlowCompletion::kNotTaken:case FlowCompletion::kResumeNext:
        return HasLanguageEffect(effects->normal,analysis::LanguageEffect::kUserCode);
      case FlowCompletion::kResumeReturn:
        return HasLanguageEffect(effects->normal|effects->before_throw,analysis::LanguageEffect::kUserCode);
      case FlowCompletion::kConservativeCleanup:return true;
    }
    throw TreeStructureError::kOwnership;
  }
};
struct FlowEdge {
  FlowPoint from, to;
  FlowCompletion completion = FlowCompletion::kNormal;
  bool active = true;
  // A completion proof can hide a physical path for one revision. A syntax
  // edit removes the path itself, which a later proof cannot bring back.
  bool present = true;
  FlowLink incoming, outgoing;

  FlowEdge() = default;
  FlowEdge(FlowPoint from, FlowPoint to, FlowCompletion completion = FlowCompletion::kNormal,
      FlowLink incoming = {}, FlowLink outgoing = {})
      : from(from), to(to), completion(completion), incoming(incoming), outgoing(outgoing) {}
};
struct FlowTopologyStamp {
  std::size_t events, edges, retired;
  std::uint64_t activity_revision;
  bool operator==(const FlowTopologyStamp&) const = default;
};
struct FlowEdgeActivity {
  std::uint32_t edge;
  bool active;
};
// Only fixed tree/original inputs are certified here. Each proposal still
// establishes its own event ownership, executable edges and binding lifetimes.
// Immutable original operation -> expression/binding incidences. Each candidate
// supplies its own projected reference IDs and checks its own unit relations.
struct OriginalCellIndex {
  struct Site { FlowOptionalId<SymbolId> read, write; };
  struct Access { analysis::OpId operation; ExprId expression; bool load; };
  std::vector<FlowOptionalId<analysis::EnvironmentId>> allocations;
  std::vector<Site> sites;
  std::vector<Access> accesses;
  OriginalCellIndex(const FunctionTree&, const OriginalFlow&);
};
class RecoveryFlowInputs {
 public:
  [[nodiscard]] static RecoveryFlowInputs Verify(const FunctionTree&,
      const OriginalFlow*);
  [[nodiscard]] bool Matches(const FunctionTree&, const OriginalFlow*) const;
  using GuardIndex = std::vector<FlowOptionalId<analysis::OpId>>;
  [[nodiscard]] const GuardIndex& ParameterGuards() const { return parameter_guards_; }
  [[nodiscard]] const OriginalCellIndex* CellIndex() const { return cells_.get(); }
  [[nodiscard]] const std::shared_ptr<const LexicalFlowIndex>& LexicalIndex() const { return lexical_; }
 private:
  RecoveryFlowInputs(const FunctionTree& tree, const OriginalFlow* original,
      std::shared_ptr<const LexicalFlowIndex> lexical)
      : tree_(&tree), original_(original), value_(tree.value_revision), cfg_(tree.cfg_revision),
        lexical_(std::move(lexical)) {}
  const FunctionTree* tree_;
  const OriginalFlow* original_;
  analysis::IrRevision value_;
  analysis::CfgRevision cfg_;
  std::shared_ptr<const LexicalFlowIndex> lexical_;
  std::shared_ptr<const OriginalCellIndex> cells_;
  GuardIndex parameter_guards_;
};
// Temporary migration adapter, explicitly not the canonical semantic input.
// Effect summaries bootstrap conservatively and refine from shared flow
// initialization and original normal-value facts. The full operation/completion
// projection is still a migration gap; this view must not duplicate ISA rules.
class CanonicalBindingProjection;
class CanonicalRecoveryOrder;
struct LegacyFlowProjection {
  std::span<const std::optional<SymbolId>> aliases;
  std::span<const std::optional<PrimitiveId>> literals;
  std::span<const std::optional<ExprId>> replacements;
  std::span<const std::uint8_t> omitted;
  std::span<const ExpressionEvaluation> evaluations;
  std::span<const std::uint8_t> normal_stores;
  std::span<const std::optional<BindingInitializer>> initializers;
  std::span<const std::uint8_t> private_bindings;
  // Applied storage plan, distinct from immutable value aliases. All reads,
  // successful definitions and update read/write halves use this identity.
  std::span<const std::optional<SymbolId>> storage;
  std::span<const std::optional<SymbolId>> undefined_stores;
  std::span<const std::optional<DeclarationValue>> declaration_values;
  std::span<const std::optional<DeclarationCompletion>> declaration_completions;
  SourceScopeProjection source_scopes;
  std::span<const std::optional<PrimitiveId>> read_literals;
  std::span<const std::optional<ExpressionTransport>> transports;
  // Trial proposal identity at replacement reads. Nested transported RHSs
  // inherit the outer proposal; independent occurrences keep distinct roots.
  std::span<const std::optional<SymbolId>> transported_reads;
  // ReadValues addresses canonical slots after alias/storage publication.
  std::span<const std::optional<SymbolId>> read_bindings;
  std::span<const std::uint8_t> stable_entries;
  // Exact-projection normal completion values: result equals the current
  // binding at commit, not an earlier snapshot. Empty for unproved trials.
  std::span<const std::optional<SymbolId>> normal_bindings;
  std::span<const std::optional<SymbolId>> read_sources;
  std::span<const std::optional<ExprId>> statement_values;
  std::span<const analysis::ValueKinds> normal_kinds;
  const OriginalFlow* original=nullptr;
  // Borrowed only during construction. Current/trial share the grammar
  // provider; returned flow owns phase points, never this syntax pointer.
  const LoopSyntax* loops=nullptr;
  // Borrow immutable canonical access/capture facts, not another proposal's
  // scalar, liveness or initialization product. Returned flow copies access.
  const SourceCells* cells=nullptr;
  // Syntax facets whose execution is carried by other projected occurrences.
  // Their old statement boundary must still revoke its raw completion proof.
  std::span<const std::optional<ExprId>> forwarded_values;
  std::span<const std::optional<std::uint32_t>> loop_declarations;
  // Synchronous borrow for an immutable tree and its original flow.
  const RecoveryFlowInputs* checked_inputs = nullptr;
  const CanonicalBindingProjection* canonical_bindings = nullptr;
  const CanonicalRecoveryOrder* canonical_order = nullptr;
  [[nodiscard]] std::optional<PrimitiveId> ReadLiteral(ExprId expression,SymbolId binding) const {
    if(!read_literals.empty()&&read_literals[expression.value])return read_literals[expression.value];
    return literals[binding.value];
  }
};
// Actual source loop completion phases. Entry/repetition are distinct even
// when they carry the same scalar values; iteration cell transport is separate.
struct FlowLoop {
  FlowPoint condition,body,increment,exit;
  // Completed scalar copying, not a certificate of captured-cell identity.
  std::optional<FlowPoint> entry_copy,repeat_copy;
  std::optional<FlowPoint> entry_allocation,repeat_allocation;
};
enum class FlowStageBoundaryKind : std::uint8_t { kStage, kExpression };
struct FlowResultStageBoundary { FlowPoint point, result; bool start = false, write = false; };
struct FlowStageBoundary { FlowPoint point; ExprId root; FlowStageBoundaryKind kind; };
struct RecoveryFlow {
  std::vector<FlowClassInitialization> class_initializations;
  std::vector<FlowDerivedConstruction> derived_constructions;
  std::vector<FlowDerivedBinding> derived_bindings;
  std::vector<std::optional<FlowIteration>> iterations; // StmtId indexed.
  std::vector<FlowIterationClose> iteration_closes;
  // The final source Return enters each original close selected for a frame marker.
  bool frame_returns_verified = false;
  std::vector<FlowParameterDefault> parameter_defaults;
  std::vector<FlowParameterExpressionEvent> parameter_expression_events;
  std::vector<FlowParameterGuard> parameter_guards;
  // The common lifetime/activation owner decides current-unit capability.
  // Consumers must not repeat a scope/loop shape test. Partial point contexts
  // remain unknown at TransferBinding; a known site alone never equates cells.
  [[nodiscard]] FlowUnitCapability BindingUnit(SymbolId binding) const {
    if(binding.value>=bindings.size())return scopes?FlowUnitCapability::kUnmodeled:FlowUnitCapability::kCompletionOnly;
    return std::visit([&](const auto& unit) {
      using T=std::decay_t<decltype(unit)>;
      if constexpr(std::is_same_v<T,EnclosingBindingLifetime>)return FlowUnitCapability::kCurrent;
      else if constexpr(std::is_same_v<T,CompletionOnlyLifetime>)return FlowUnitCapability::kCompletionOnly;
      else if constexpr(std::is_same_v<T,UnmodeledBindingLifetime>)return FlowUnitCapability::kUnmodeled;
      else if constexpr(std::is_same_v<T,ScopeBindingLifetime>) {
        const auto regions=scopes?scopes->Regions():std::span<const FlowScopeRegion>{};
        return scopes&&scopes->events.size()==events.size()&&unit.scope.value<regions.size()&&
            regions[unit.scope.value].first<regions[unit.scope.value].last?
            FlowUnitCapability::kCurrent:FlowUnitCapability::kUnmodeled;
      } else {
        static_assert(std::is_same_v<T,LoopBindingLifetime>);
        return scopes&&scopes->loop_events.size()==events.size()&&scopes->LoopRegion(unit.loop)?
            FlowUnitCapability::kCurrent:FlowUnitCapability::kUnmodeled;
      }
    },bindings[binding.value].lifetime);
  }
  // Initialization and transfer use the same unit facts. A successful store
  // alone does not prove that a lexical unit exists at a later occurrence.
  // Completion-only graphs retain their explicit non-lexical contract.
  [[nodiscard]] FlowUnitPresence BindingPresence(SymbolId binding,FlowPoint point,FlowScopePhase phase) const {
    switch(BindingUnit(binding)) {
      case FlowUnitCapability::kUnmodeled:return FlowUnitPresence::kUnmodeled;
      case FlowUnitCapability::kCompletionOnly:return FlowUnitPresence::kCompletionOnly;
      case FlowUnitCapability::kCurrent:break;
    }
    const auto& lifetime=bindings[binding.value].lifetime;
    if(const auto* unit=std::get_if<ScopeBindingLifetime>(&lifetime))return scopes->Presence(unit->scope,point,phase);
    if(const auto* unit=std::get_if<LoopBindingLifetime>(&lifetime))return scopes->LoopPresence(unit->loop,point,phase);
    return FlowUnitPresence::kActive;
  }
  // Shared unit transfer owns both scope events and abrupt edge exits.
  // Unmodeled transfer preserves possible demand but invalidates known values.
  // Borrow only while the graph is unchanged. The binding's capability is
  // invariant, but each predecessor can reset or leave its unit independently.
 private:
  [[nodiscard]] auto MakeTransfer(SymbolId binding, FlowUnitCapability capability) const & {
    return [this,binding,capability](const FlowEdge& edge) {
      if(capability==FlowUnitCapability::kUnmodeled)return FlowUnitTransfer::kUnmodeled;
      if(ResetsBinding(binding,edge.from))return FlowUnitTransfer::kEnded;
      if(capability==FlowUnitCapability::kCompletionOnly)return FlowUnitTransfer::kPreserved;
      const auto& lifetime=bindings[binding.value].lifetime;
      if(const auto* unit=std::get_if<ScopeBindingLifetime>(&lifetime))return scopes->Transfer(unit->scope,edge.from,edge.to);
      if(const auto* unit=std::get_if<LoopBindingLifetime>(&lifetime))return scopes->LoopTransfer(unit->loop,edge.from,edge.to);
      return FlowUnitTransfer::kPreserved; // Current enclosing invocation unit.
    };
  }
 public:
  [[nodiscard]] auto TransferForBinding(SymbolId binding) const & {
    return MakeTransfer(binding, BindingUnit(binding));
  }
  // One uninterrupted projection, from read forwarding through the joint solve.
  // Neither the graph address nor its topology stamp identifies a lifetime.
  class BindingTransfers {
   public:
    struct Row {
      FlowUnitCapability capability : 2 = FlowUnitCapability::kUnmodeled;
      bool resolved : 1 = false;
      bool original_entry : 1 = false;
    };
    BindingTransfers(const RecoveryFlow& flow, std::pmr::vector<Row>& storage) : flow_(flow) {
      storage.clear();
      storage.resize(flow.bindings.size());
      rows_ = storage;
    }
    bool Matches(const RecoveryFlow& flow) const {
      return &flow_ == &flow && rows_.size() == flow.bindings.size();
    }
    FlowUnitCapability Capability(SymbolId binding) const {
      if (binding.value >= rows_.size()) return flow_.BindingUnit(binding);
      auto& row = rows_[binding.value];
      if (!row.resolved) {
        row.capability = flow_.BindingUnit(binding);
        row.resolved = true;
      }
      return row.capability;
    }
    auto For(SymbolId binding) const {
      return flow_.MakeTransfer(binding, Capability(binding));
    }
    void MarkOriginalEntry(SymbolId binding) { rows_[binding.value].original_entry = true; }
    bool OriginalEntry(SymbolId binding) const { return rows_[binding.value].original_entry; }
   private:
    const RecoveryFlow& flow_;
    std::span<Row> rows_;
  };
  [[nodiscard]] FlowUnitTransfer TransferBinding(SymbolId binding,const FlowEdge& edge) const {
    return TransferForBinding(binding)(edge);
  }
  [[nodiscard]] bool ResetsBinding(SymbolId binding,FlowPoint point) const {
    if(binding.value>=bindings.size())return false;
    if(bindings[binding.value].allocation==point)return true;
    if(const auto* unit=std::get_if<LoopBindingLifetime>(&bindings[binding.value].lifetime)) {
      const auto& event=events[point.value];
      return event.loop_environment==unit->loop&&event.ResetsLoopUnit();
    }
    const auto* unit=std::get_if<ScopeBindingLifetime>(&bindings[binding.value].lifetime);
    if(!unit)return false;
    const auto& event=events[point.value];
    return event.scope==unit->scope&&event.ResetsScopeUnit();
  }
  // Borrowed from the prepared owner, which outlives all revision-owned facts.
  // The original graph is immutable; source projections never rewrite it.
  const OriginalFlow* original=nullptr;
  // Activation rows are owned by this graph. Only the immutable scope
  // forests may outlive it or be shared with a competing candidate.
  std::optional<FlowScopes> scopes;
  std::vector<analysis::ValueKinds> normal_kinds;
  // Exact-proposal control domains from the joint solve, never borrowed from
  // a committed/candidate predecessor. Graph construction clears old facts.
  std::vector<TruthDomains> normal_truths;
  std::vector<std::optional<FlowPoint>> normal_exits;
  // ExprId-indexed raw-phase bridge. Ordinary/source-only graphs consume their
  // existing native events, properties and completion edges without this copy.
  std::vector<FlowMemberUpdate> member_updates;
  std::vector<FlowNumericUpdate> numeric_updates;
  std::vector<std::optional<FlowAction>> actions;
  std::vector<FlowAggregate> aggregates;
  std::vector<FlowArgumentCarrier> argument_carriers;
  std::vector<FlowSnapshotSlot> snapshot_slots;
  std::vector<std::optional<FlowAction>> property_initializers; // PropertyId indexed.
  // Original installation indexed. All property ports exist in the current
  // flow and share this context; no merged raw action is implied.
  std::vector<std::optional<FlowExceptionContext>> object_installation_contexts;
  // Each normal property completion inevitably reaches the next property
  // action without an extra ordered event. Private identity and raw completion correspondence
  // remain separate obligations; this is not an original-action replacement.
  std::vector<std::uint8_t> object_installation_ordered;
  std::vector<std::optional<FlowEnumeration>> enumerations; // StmtId indexed.
  std::vector<std::optional<FlowOriginalAction>> original_actions; // OpId indexed.
  std::vector<FlowInvocationValue> invocation_values;
  std::vector<std::optional<ParameterId>> original_invocations; // OpId indexed.
  std::vector<std::optional<FlowAction>> original_regions; // OriginalActionRegionId indexed.
  // Verified raw phase identities projected once by the source adapter.
  // Absent entries are representation gaps; neither PCs nor edge order infer
  // an action, success-only result or pending-exception entry.
  std::vector<std::optional<FlowOriginalPhase>> original_phases; // WorkBlockId indexed.
  // Exit and handler facts are produced once from checked raw identities and
  // native completion contexts. Catch caps consume this closure in O(1), not
  // a per-definition walk through the original graph or a layout predicate.
  std::vector<std::optional<FlowOriginalFailure>> original_exceptions; // Exceptional exit indexed.
  // Physical occurrence obligations published by correspondence verifiers.
  // Conditional exclusion alone does not require a retained evaluation; only
  // a proof that explicitly consumes its actual action publishes a root here.
  std::vector<std::optional<FlowPoint>> original_exception_evaluations;
  // Source expressions that own those evaluation points or a read required
  // by a correspondence check. Shared by expression and statement cleanup.
  std::vector<std::uint8_t> original_evaluation_demand; // ExprId indexed.
  // Raw values whose syntax holds the private Hole-or-wrapper transport.
  // Their scalar bytecode domain cannot refine this source projection.
  std::vector<std::uint8_t> carried_opaque_values;
  std::vector<FlowOriginalRouteCoverage> original_handlers; // WorkBlockId indexed.
  std::vector<std::optional<FlowOriginalResult>> original_results; // OpId indexed.
  std::vector<std::optional<FlowOriginalControl>> original_controls; // OpId indexed.
  // Current physical references to verified cells, allocated only for owners
  // with raw cell correspondence. Value aliases do not grant unit identity.
  std::vector<std::optional<FlowReferenceId>> original_cell_references; // OpId indexed.
  std::vector<std::optional<FlowOriginalUnit>> original_cell_units; // CellId indexed.
  std::vector<std::optional<SourceEffects>> original_effects; // ExprId indexed, intrinsic only.
  RouteInputIdentity identity;
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  // Correspondence is checked on the conservative graph before type solving.
  // These execution-count obligations must then pass on the same graph's
  // solved completions before a RecoveryProjection can be published.
  std::vector<FlowStageBoundary> stage_boundaries;
  std::vector<FlowResultStageBoundary> result_stage_boundaries;
  // Sorted save expressions whose private slot has the same reaching value.
  std::vector<ExprId> repeated_pattern_saves;
  std::vector<FlowEvent> events;
  // Array indices are physical edge identities. Retiring a completion
  // removes it from both adjacency lists without renumbering other edges.
  std::vector<FlowEdge> edges;
  std::size_t retired_edges = 0;
  std::uint64_t edge_activity_revision = 0;
  bool linked_edges = false;
  [[nodiscard]] std::size_t ActiveEdgeCount() const { return edges.size() - retired_edges; }
  [[nodiscard]] FlowTopologyStamp TopologyStamp() const {
    return {events.size(), edges.size(), retired_edges, edge_activity_revision};
  }
  std::vector<FlowDefinition> definitions;
  std::vector<FlowCapturedInput> captured_inputs;
  std::vector<FlowReference> references;
  std::vector<FlowUnitCapture> unit_captures;
  bool unit_captures_complete=false;
  std::vector<FlowPropertyReference> properties;
  std::vector<FlowNameReference> names;
  std::vector<DiscardedEvaluation> discarded;
  std::vector<FlowPoint> statements, expressions;
  std::vector<std::optional<FlowLoop>> loops;
  // Retained ownership forest, in parent-before-child order. Omitted syntax
  // has no record. Consumers fold once, never walk a graph per statement.
  std::vector<std::optional<FlowStatement>> statement_semantics;
  std::vector<StmtId> statement_order;
  // Actual owners after all expression projections, including transported
  // RHSs. Unmodeled occurrences remain absent; old AST owners are not proof.
  [[nodiscard]] std::optional<StmtId> ExpressionOwner(ExprId expression) const {
    if (expression.value >= expressions.size()) return {};
    const auto point = expressions[expression.value];
    if (point.value >= events.size()) return {};
    return events[point.value].owner;
  }
  // Optional trial-only provenance. This records transformation dependence,
  // not binding equivalence or original SSA identity; empty outside a trial.
  std::vector<std::optional<SymbolId>> expression_transports;
  // Current expression occurrences, including replacements. Unmodeled signature
  // roots are not evidence of an ignored value. Effects remain independent.
  std::vector<FlowValueUse> value_uses;
  std::vector<FlowBinding> bindings;
  // The explicit-storage form is used by callers without a syntax census.
  // With a shared layout, only a projected occurrence overlay owns rows here.
  std::shared_ptr<const SourceScopeLayout> source_scope_layout;
  std::vector<SourceRegion> source_regions;
  std::vector<SourceBindingShadow> source_shadows;
  std::vector<SourceBindingPresence> binding_presence;
  std::vector<SourceSpellingId> source_spellings;
  std::vector<std::optional<SourceSpellingId>> source_name_spellings;
  std::optional<SourceNameIndex> source_names;
  std::vector<std::optional<SourcePosition>> source_occurrences;
  FlowPoint entry, terminal;
  [[nodiscard]] std::span<const SourceRegion> SourceRegions() const {
    return source_scope_layout ? source_scope_layout->regions : source_regions;
  }
  [[nodiscard]] std::span<const std::optional<SourcePosition>> SourceOccurrences() const {
    return source_scope_layout && source_occurrences.empty() ? source_scope_layout->occurrences : source_occurrences;
  }
  [[nodiscard]] std::span<const SourceSpellingId> SourceSpellings() const {
    return source_scope_layout ? source_scope_layout->spellings : source_spellings;
  }
  [[nodiscard]] std::span<const std::optional<SourceSpellingId>> SourceNameSpellings() const {
    return source_scope_layout ? source_scope_layout->names : source_name_spellings;
  }
  // The syntax adapter publishes original and projected lexical regions once.
  // Absence on an original binding preserves the legacy identity contract;
  // neither this query nor containment proves spelling, completion or cell identity.
  [[nodiscard]] std::optional<SourceRegionId> BindingRegion(SymbolId binding) const {
    return std::visit([](const auto& scope)->std::optional<SourceRegionId> {
      using T=std::decay_t<decltype(scope)>;
      if constexpr(std::is_same_v<T,OriginalBindingScope>||std::is_same_v<T,ProjectedBindingScope>)return scope.region;
      else {static_assert(std::is_same_v<T,UnmodeledBindingScope>||std::is_same_v<T,EnclosingBindingScope>);return {};}
    },bindings[binding.value].scope);
  }
  [[nodiscard]] bool BindingInScope(SymbolId binding,std::optional<StmtId> occurrence) const {
    if(const auto region_id=BindingRegion(binding)) {
      const auto positions = SourceOccurrences();
      if(!occurrence || !positions[occurrence->value])return false;
      const auto position=*positions[occurrence->value];const auto region=SourceRegions()[region_id->value];
      return position>=region.first&&position<region.last;
    }
    return std::holds_alternative<OriginalBindingScope>(bindings[binding.value].scope)||
        std::holds_alternative<EnclosingBindingScope>(bindings[binding.value].scope);
  }
};
class FlowDominanceCache;
// Recomputed for every recovery proposal, including retained forwarded routes.
void VerifyForOfRecovery(const FunctionTree&,RecoveryFlow&,FlowDominanceCache&,
    std::span<const std::optional<FlowStatementAction>> = {},
    std::span<std::optional<FlowPoint>> relay_targets = {},
    std::vector<FlowCloseFailureArrival>* close_arrivals = nullptr,
    std::span<const FlowPoint> repeat_targets = {},
    std::span<std::optional<FlowPoint>> enumeration_continuations = {},
    std::span<std::optional<FlowPoint>> forwarding_targets = {});
void VerifyForInRecovery(const FunctionTree&, RecoveryFlow&, std::span<const std::optional<FlowPoint>> enumeration_continuations = {});
[[nodiscard]] std::variant<TreeStorage,TreeStructureError> VerifyInitialForOfRecovery(const FunctionTree&,const OriginalFlow&);
[[nodiscard]] std::variant<TreeStorage,TreeStructureError> VerifyInitialForInRecovery(
    const FunctionTree&,const OriginalFlow&);
[[nodiscard]] std::optional<FlowPoint> FindOriginalPhase(const RecoveryFlow&,
    analysis::WorkBlockId,analysis::ExceptionPhase,std::optional<analysis::OpId> = {});
[[nodiscard]] std::optional<FlowOriginalControl> FindOriginalControlPhase(const RecoveryFlow&,
    analysis::WorkBlockId,analysis::ExceptionPhase,analysis::OpId);
[[nodiscard]] std::optional<OriginalResult> FindFlowOriginalResult(const RecoveryFlow&,analysis::OpId);
[[nodiscard]] std::optional<FlowOriginalControl> FindFlowOriginalControl(const RecoveryFlow&,analysis::OpId);
[[nodiscard]] bool HasOriginalCellAt(const RecoveryFlow&, CellId, FlowPoint);
[[nodiscard]] const FlowReference* FindFlowOriginalCellReference(const RecoveryFlow&,analysis::OpId);
[[nodiscard]] std::optional<FlowOriginalResult> FindFlowOriginalGuard(const RecoveryFlow&,analysis::OpId);
struct FlowNumberIdentity { ExprId expression; std::optional<FlowPoint> input; };
[[nodiscard]] std::optional<FlowNumberIdentity> FindFlowOriginalNumberIdentity(const RecoveryFlow&,analysis::OpId);
// Qualified virtual facts for pure raw components. Input completion belongs
// to the captured source occurrence; domains carry each component's path.
// Boolean results remain distinct from the native selection result/action.
[[nodiscard]] std::optional<FlowControlDomains> OriginalControlDomains(
    const RecoveryFlow&,analysis::OpId,std::span<const TruthDomains> = {});
[[nodiscard]] NormalValueDomain OriginalControlResultDomains(
    const RecoveryFlow&,analysis::OpId,std::span<const TruthDomains> = {});
[[nodiscard]] std::optional<analysis::OpId> OriginalDefinitionControl(
    const RecoveryFlow&,const OriginalSourceDefinition&);
enum class FlowOriginalProofState : std::uint8_t {kUnavailable,kPending,kUnreachable,kAvailable};
struct FlowOriginalDefinitionProof {
  FlowOriginalProofState state=FlowOriginalProofState::kUnavailable;
  analysis::ValueKinds kinds;
};
// Bottom in an existing control input is a pending equation, not absent
// correspondence. Consumers must wait/replay instead of widening too early.
[[nodiscard]] FlowOriginalDefinitionProof OriginalDefinitionProof(const RecoveryFlow&,
    const OriginalSourceDefinition&,std::span<const TruthDomains> = {});
[[nodiscard]] analysis::ValueKinds OriginalDefinitionKinds(const RecoveryFlow&,const OriginalSourceDefinition&,
    std::span<const TruthDomains> = {});
[[nodiscard]] analysis::ValueKinds OriginalCatchKinds(const RecoveryFlow&,const OriginalCatchBinding&);
struct FlowBindingNames {
  std::vector<SourceBindingPresence> presence;
  std::vector<SourceBindingShadow> shadows;
  std::optional<SourceNameIndex> index;
  std::size_t allocated_bytes=0;
  std::uint64_t work=0;
};
// Analyze one current graph. Definitions/references and observable cells retain
// lexical names; canonical same-spelling parents skip already-elided bindings.
// This never chooses storage or authorizes removing a declaration/TDZ effect.
[[nodiscard]] std::variant<FlowBindingNames,TreeStructureError> AnalyzeFlowBindingNames(
    const RecoveryFlow&,std::span<const SourceBindingShadow>, FlowBindingNames storage = {});
// Source-side migration entry: checked tree plus explicit legacy projection. Parameter definitions
// denote body entry after the existing signature program. Scope leave events currently describe normal
// exits only; abrupt unwind and capture-cell events must be added before using this graph to move
// lifetimes. Defines control/completion and successful definition events once. Consumers may analyze
// these facts; this routine neither selects storage nor elides code. Original IR correspondence
// retention and canonical binding lifetime analysis remain separate required steps of
// unified-variables.md, not implied here.  No facts survive; only capacity does.
[[nodiscard]] std::variant<RecoveryFlow, TreeStructureError> BuildRecoveryFlow(
    const FunctionTree&, LegacyFlowProjection,RecoveryFlow storage = {});
void IndexOriginalEvaluationDemand(RecoveryFlow&);
void RetainOriginalEvaluation(RecoveryFlow&, ExprId);
// Edit structural presence in stable slots. Edits are unique and in slot order.
// The operation changes only touched adjacency rows and commits after all
// validation/admission. A failure leaves the graph and its revision intact.
void ApplyFlowEdgeActivity(RecoveryFlow&, std::span<const FlowEdgeActivity>);
// Read-only facts for one projection. A worklist may query one changed event
// without mutating graph links, discarded groups, or another analysis product.
class IntrinsicEffectsIndex;
// Borrowed only while joint propagation owns the fixed-size value table.
struct FlowCapturedDomains {
  std::span<const FlowLink> sources;
  std::span<const analysis::ValueKinds> values;

  [[nodiscard]] analysis::ValueKinds Resolve(std::size_t i) const {
    if (i >= sources.size()) throw TreeStructureError::kOwnership;
    const auto source = sources[i];
    if (!source) return analysis::ValueKinds::Language();
    if (*source >= values.size()) throw TreeStructureError::kOwnership;
    return values[*source];
  }
};
// A live joint solve owns one byte per expression only after the first
// store. Evaluation and successful PutValue are independent facts.
struct FlowStoreState {
  enum class Policy : std::uint8_t { kObservable, kPrivateAssignment, kInitialization };
  Policy policy : 2 = Policy::kObservable;
  ExpressionEvaluation evaluation : 1 = ExpressionEvaluation::kRequired;
  std::uint8_t normal : 1 = false;
  std::uint8_t published : 1 = false;
  // Written only after the joint solve has retired. Never use its
  // provisional evaluation as the final assignment decision.
  ExpressionEvaluation refined : 1 = ExpressionEvaluation::kRequired;

  void Publish(bool success) {
    normal = success;
    published = true;
    const bool inert = policy == Policy::kInitialization ||
                       (policy == Policy::kPrivateAssignment && success);
    evaluation = inert ? ExpressionEvaluation::kInert : ExpressionEvaluation::kRequired;
  }
};
static_assert(sizeof(FlowStoreState) == 1);

struct FlowEffectInput {
  std::span<const ExpressionEvaluation> evaluations;
  std::span<const std::uint8_t> normal_stores;
  std::span<const ExpressionEvaluation> assignments;
  std::span<const analysis::ValueKinds> normal_kinds;
  // Outside propagation read this graph's published captures.
  const FlowCapturedDomains* captures = nullptr;
  IntrinsicEffectsIndex* intrinsics = nullptr;
  // Borrow the container, not its data. A guarded write may materialize
  // the column after the first event. Never retain it in published facts.
  const std::pmr::vector<FlowStoreState>* joint_stores = nullptr;
  std::span<const FlowStoreState> refined_stores{};

  FlowStoreState Store(ExprId id) const {
    FlowStoreState state;
    if (joint_stores) {
      if (!joint_stores->empty()) state = (*joint_stores)[id.value];
      // A caller-supplied evaluation seeds the solve until a write
      // publishes. Its normal-store flag is not a current proof.
      if (!state.published && !assignments.empty()) state.evaluation = assignments[id.value];
    } else {
      if (!refined_stores.empty()) state.evaluation = refined_stores[id.value].refined;
      else if (!assignments.empty()) state.evaluation = assignments[id.value];
      state.normal = normal_stores[id.value] != 0;
    }
    return state;
  }
};
struct FlowEventEffects {
  ExpressionEvaluation retention=ExpressionEvaluation::kInert;
  std::optional<SourceEffects> intrinsic;
};
struct FlowEventProof {
  FlowReadCompletion read_completion;
  bool original_effect_valid;
};
[[nodiscard]] FlowEventEffects EvaluateFlowEventEffects(const RecoveryFlow&,
    const FunctionTree&,const FlowEvent&,const FlowEffectInput&,FlowEventProof);
[[nodiscard]] inline FlowEventEffects EvaluateFlowEventEffects(const RecoveryFlow& flow,
    const FunctionTree& tree,const FlowEvent& event,const FlowEffectInput& input) {
  return EvaluateFlowEventEffects(flow,tree,event,input,{event.read_completion,event.original_effect_valid});
}
struct SolvedEventProofs;
struct FlowDominance;
struct FlowRefinement { std::size_t allocated_bytes=0; std::uint64_t work=0; };
// Refine a conservative graph's binding effects after initialization proof.
// Event/definition/reference identities are preserved. An exact-projection
// executable mask selects from all structurally present completions, including
// slots suppressed by an earlier proof. Without a mask this only narrows.
// The supplied summaries must describe this unchanged projection, not a plan
// mutation. Demand/liveness must be computed after this refinement.
// Optional scratch must be the current solve's fresh store column. Its
// final-decision bit is independent of the provisional store proof.
// A verified placement order advances only when the deletion pass proves
// its entire tree unchanged. Otherwise its old stamp remains invalid.
[[nodiscard]] std::variant<FlowRefinement,TreeStructureError> RefineRecoveryFlowEffects(
    RecoveryFlow&,const FunctionTree&,std::span<const ExpressionEvaluation>,
    std::span<const std::uint8_t> normal_stores,
    std::span<const std::uint8_t> executable = {}, IntrinsicEffectsIndex* intrinsics = nullptr,
    std::span<FlowStoreState> candidate_stores = {}, SolvedEventProofs* proofs = nullptr,
    FlowDominance* placement = nullptr);
void VerifyProtocolForwardingRecovery(const FunctionTree&, RecoveryFlow&,
    std::span<const std::optional<FlowPoint>> relay_targets = {},
    std::span<const std::optional<FlowPoint>> forwarding_targets = {});
}
#endif

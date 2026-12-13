// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SEMANTIC_IR_H_
#define ABCD_ANALYSIS_SEMANTIC_IR_H_
#include "abcd/memory_limit.h"
#include "abcd/analysis/regexp_flags.h"

#include "abcd/analysis/non_executable.h"
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <variant>
#include <vector>

#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/argument_window.h"
#include "abcd/analysis/array_creation.h"
#include "abcd/analysis/await_region.h"
#include "abcd/analysis/yield_region.h"
#include "abcd/analysis/constructor_call.h"
#include "abcd/analysis/class_creation.h"
#include "abcd/analysis/define_instruction.h"
#include "abcd/analysis/derived_constructor.h"
#include "abcd/analysis/function_creation.h"
#include "abcd/analysis/global_access.h"
#include "abcd/analysis/hole_guard.h"
#include "abcd/analysis/indexed_write.h"
#include "abcd/analysis/iter_result.h"
#include "abcd/analysis/iterator.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/module_load.h"
#include "abcd/analysis/module_store.h"
#include "abcd/analysis/named_read.h"
#include "abcd/analysis/property_delete.h"
#include "abcd/analysis/private_property.h"
#include "abcd/analysis/named_invocation.h"
#include "abcd/analysis/named_write.h"
#include "abcd/analysis/normal_flow.h"
#include "abcd/analysis/own_write.h"
#include "abcd/analysis/object_creation.h"
#include "abcd/analysis/register_effect.h"
#include "abcd/analysis/register_ssa.h"
#include "abcd/analysis/rest_arguments.h"
#include "abcd/analysis/array_spread.h"
#include "abcd/analysis/scalar.h"
#include "abcd/analysis/this_property.h"
#include "abcd/analysis/object_spread.h"
#include "abcd/analysis/object_rest.h"
#include "abcd/analysis/value_write.h"

namespace abcd::analysis {
enum class LanguageEffect : std::uint16_t {
  kNone = 0,
  kHeapRead = 1 << 0,
  kHeapWrite = 1 << 1,
  kUserCode = 1 << 2,
  kModuleRead = 1 << 3,
  kGlobalAccess = 1 << 4,
  kGuard = 1 << 5,
  kAllocation = 1 << 6,
  kModuleWrite = 1 << 7,
  kLexicalRead = 1 << 8,
  kLexicalWrite = 1 << 9,
  kEnvironmentRead = 1 << 10,
  kEnvironmentWrite = 1 << 11,
  kArgumentsRead = 1 << 12,
  kSuspension = 1 << 13,
  kDebugger = 1 << 14,
  kConcurrentNotification = 1 << 15,
};
constexpr LanguageEffect operator|(LanguageEffect left, LanguageEffect right) {
  return static_cast<LanguageEffect>(static_cast<std::uint16_t>(left) |
                                     static_cast<std::uint16_t>(right));
}
constexpr bool ObservesCurrentEnvironment(LanguageEffect effects) {
  constexpr auto kObservers = LanguageEffect::kEnvironmentRead |
      LanguageEffect::kEnvironmentWrite | LanguageEffect::kSuspension |
      LanguageEffect::kDebugger;
  return (static_cast<std::uint16_t>(effects) & static_cast<std::uint16_t>(kObservers)) != 0;
}
// A lazy binding read may run dependency code before returning or throwing.
// This is a semantic effect contract, not permission to erase a Hole guard.
constexpr LanguageEffect ModuleReadEffects(ModuleLoading loading) {
  switch (loading) {
    case ModuleLoading::kOrdinary: return LanguageEffect::kModuleRead;
    case ModuleLoading::kLazy:
      return LanguageEffect::kModuleRead | LanguageEffect::kHeapRead |
          LanguageEffect::kHeapWrite | LanguageEffect::kUserCode | LanguageEffect::kAllocation;
  }
  std::terminate();
}
enum class ExceptionalCompletion : std::uint8_t {
  kImpossible, kMayThrow, kAlwaysThrow
};
// The pinned adapter owns the cause, independently of whether an operation
// throws. Unclassified includes language exceptions and must never be treated
// as resource-only merely because the operation also allocates.
enum class ExceptionCause : std::uint8_t { kUnclassified, kResourceExhaustion };
// Exceptional completion may be narrowed by the owner of the phase graph.
// The raw replay still uses the original instruction identity and dispatch.
enum class ExceptionRefinement : std::uint8_t {
  kNone, kInertNumeric, kNamedTdz, kLexicalAllocationResource
};
struct SemanticEffects {
  RegisterEffect normal_registers;
  LanguageEffect normal = LanguageEffect::kNone;
  LanguageEffect before_throw = LanguageEffect::kNone;
  ExceptionalCompletion exceptional = ExceptionalCompletion::kImpossible;
  ExceptionCause exception_cause = ExceptionCause::kUnclassified;
  ExceptionRefinement exception_refinement = ExceptionRefinement::kNone;
};
struct BranchOperation {
  UnaryExpression predicate;
  abc::CodeOffset target;
};
struct JumpOperation {
  abc::CodeOffset target;
};
struct ReturnOperation {
  ScalarValue value;
};
// kIntrinsicTypeError: pinned THROW_CONSTASSIGNMENT / THROW_NOTEXISTS create a
// fresh realm TypeError (runtime_stubs-inl.h RuntimeThrowConstAssignment,
// ThrowThrowNotExists); no user code runs and the message is not preserved.
enum class ThrowKind : std::uint8_t { kValue, kPatternNonCoercible, kIntrinsicTypeError, kNamedTdz };
constexpr bool ThrowsIntrinsicTypeError(ThrowKind kind) {
  return kind == ThrowKind::kPatternNonCoercible || kind == ThrowKind::kIntrinsicTypeError;
}
struct ThrowOperation {
  ScalarValue value;
  ThrowKind kind = ThrowKind::kValue;
  std::optional<abc::PoolIndex> tdz_name = {};
};
struct NoOperation {};
// Pinned DEBUGGER notifies the debugger without assigning accumulator state.
// Keep an ordered observation point; never canonicalize this to NoOperation.
struct DebuggerOperation {};
// CALLRUNTIME_NOTIFYCONCURRENTRESULT reads frame.function, not its writable
// ABI register copy. It calls TriggerConcurrentCallback(acc, frame.function),
// has no abrupt-completion dispatch and leaves acc unchanged (OH7 interpreter).
enum class NotificationOwner : std::uint8_t { kInvocationFunction };
struct ConcurrentNotification {
  NotificationOwner owner = NotificationOwner::kInvocationFunction;
};
enum class PoolTextKind : std::uint8_t { kString, kBigInt, kRegExp };
struct StringLoad {
  abc::PoolIndex value;
  PoolTextKind kind = PoolTextKind::kString;
  RegExpFlags flags;
};
// Realm-owned object identity, not a mutable globalThis identifier lookup.
struct GlobalObjectLoad {};
// Pinned LDSYMBOL reads GlobalEnv::SymbolFunction, not the mutable global
// object's Symbol property. Source publication requires an intrinsic binding.
struct SymbolConstructorLoad {};
// AOT value candidate; the C++/asm interpreter disagreement is retained in
// this typed operation. Native source requires the independent V7 predicate.
struct NewTargetLoad {};
// Retains the specifier and creates one import promise; coercion runs in the
// pinned runtime job. Source timing requires the independent V10 predicate.
// DYNAMICIMPORT reads the specifier from acc, DEPRECATED_DYNAMICIMPORT from a
// register; both call RuntimeDynamicImport (interpreter-inl.cpp:7570,7580).
struct DynamicImport { ScalarSlot specifier = Accumulator{}; };
// Reads VM frame.thisObj, not the writable optional ABI register copy. Derived
// construction can expose Hole here; source use needs callable-owner evidence.
struct FrameThisLoad {};
// Pinned LDFUNCTION/GetFunction reads InterpretedFrame::function, not its
// writable optional ABI register copy. Source use needs a self-binding proof.
struct FrameFunctionLoad {};
// Each execution copies current slots plus invocation-owned extra arguments
// into a fresh object. Window slots are conditional may-reads; the runtime
// actual count and tail are implicit frame inputs, not fabricated registers.
struct ArgumentSnapshot {
  ArgumentWindow window;
};
// RuntimeAsyncFunctionEnter returns a fresh JSAsyncFuncObject retaining a
// distinct promise and generator context, not the promise itself. Neither
// this operation nor a matching register number proves a source async owner.
struct AsyncEnter {};
enum class AsyncSettlement : std::uint8_t { kResolve, kReject };
struct AsyncSettle {
  AsyncSettlement kind;
  ScalarSlot state;
  ScalarSlot value;
};
// Keep full protocol evidence out of the storage for ordinary instructions.
// The semantic and value graphs can outlive one another, so neither borrows
// a region from the other or from the temporary normalization input.
template <class Region>
class SuspensionOrigin {
 public:
  SuspensionOrigin(const Region& region = {}) : region_(std::make_shared<const Region>(region)) {}
  // Copies, including transfers from a semantic instruction to its value
  // operation, share one immutable region. Keep moved-from handles readable.
  SuspensionOrigin(const SuspensionOrigin&) noexcept = default;
  SuspensionOrigin& operator=(const SuspensionOrigin&) noexcept = default;
  const Region& Get() const { return *region_; }
  bool operator==(const SuspensionOrigin& other) const {
    return region_ == other.region_ || Get() == other.Get();
  }

 private:
  std::shared_ptr<const Region> region_;
};
struct AwaitValue {
  ScalarValue input;
  SuspensionOrigin<AwaitRegion> origin;
};
// Array-pattern protocol certified by the source-layer NormalizeArrayPatterns
// (es2panda DestructuringIterator, docs/design/source-recovery/array-patterns.md):
// kAcquire = GetIterator of acc plus its cached `next` (record in acc);
// kStep = one IteratorStep on the record register with done tracking, the
// element (value or undefined) in acc, an abrupt step marking done; kClose =
// IteratorClose(normal) unless done. The record is internal, never a JS value.
enum class PatternAction : std::uint8_t { kAcquire, kStep, kClose, kCollectRest };
// A primitive obtained only when the step produces undefined. Pool indices
// name strings in this method's region, as for a normal StringLoad.
using PatternDefault = std::variant<SpecialValue, IntegerLiteral, Float64Bits, abc::PoolIndex>;
struct ArrayPatternOperation {
  PatternAction action;
  ScalarSlot record;
  std::optional<PatternDefault> fallback = {};
};
// Lifter certificate: at this normalized PC, emit the action on this record.
struct PatternSite {
  abc::CodeOffset pc;
  PatternAction action;
  abc::RegisterId record;
  abc::Opcode anchor;
  std::optional<PatternDefault> fallback = {};
};
struct YieldValue {
  ScalarValue input;
  SuspensionOrigin<YieldRegion> origin;
};
using SemanticOperation = std::variant<NoOperation, ScalarAssignment,
                                       NamedRead, NamedWrite, OwnWrite,
                                       ValueWrite, ModuleLoad, HoleGuard,
                                       GlobalAccess, BranchOperation,
                                       JumpOperation, ReturnOperation,
                                       StringLoad, OrdinaryCall, ReceiverCall,
                                       EmptyObjectCreation, BufferedObjectCreation, IterResult,
                                       ConstructorCall, ApplyConstructorCall, ModuleStore,
                                       LexicalLoad, LexicalStore,
                                       PushEnvironment, PopEnvironment,
                                       CurrentEnvironment, FunctionCreation,
                                       LoadHole, SuperCheck, RestCopy,
                                       BufferedArrayCreation, AwaitValue, YieldValue, ArrayPatternOperation,
                                       ThrowOperation, SuperForward, SuperRange, SuperSpread, ClassCreation,
                                       DefineAccessor, IndexedWrite, GlobalObjectLoad, DebuggerOperation,
                                       FrameThisLoad, FrameFunctionLoad, SymbolConstructorLoad,
                                       ArgumentSnapshot, AsyncEnter, AsyncSettle, ArraySpread, ComputedOwnWrite, PropertyDelete, PropertyIterator, NextPropertyName, AcquireIterator, ObjectCheck, ConcurrentNotification, NewTargetLoad, ThisProperty, CopyProperties, ObjectRest, DynamicImport,
                                       PushSendableEnvironment, SendableLoad,
                                       SendableStore, SendableClassLoad, PrivateNameOperation, BoundPrivateField,
                                       CreatePrivateNames>;
// The standalone alternative is available after an installation premise has
// matched. Original frame and slot analyses inspect both representations.
[[nodiscard]] inline const CreatePrivateNames* PrivateInstallation(const SemanticOperation& operation) {
  if (const auto* observed = std::get_if<PrivateNameOperation>(&operation))
    return std::get_if<CreatePrivateNames>(observed);
  return std::get_if<CreatePrivateNames>(&operation);
}
// Exact VM-enumerator transport only. Does not prove acquisition identity,
// closed use, loop advancement or source admission.
[[nodiscard]] bool AcceptsPropertyEnumerator(const SemanticOperation& operation);
// The internal array-pattern record is consumed only by its step/close, and
// may be transported by plain register/accumulator copies.
[[nodiscard]] bool AcceptsPatternRecordCopy(const SemanticOperation& operation);
[[nodiscard]] inline bool AcceptsPatternRecord(const SemanticOperation& operation) {
  const auto* pattern = std::get_if<ArrayPatternOperation>(&operation);
  return (pattern && pattern->action != PatternAction::kAcquire) || AcceptsPatternRecordCopy(operation);
}
struct SemanticInstruction {
  abc::CodeOffset pc;
  SemanticOperation operation;
  SemanticEffects effects;
  // Normalized control-flow PC stays above; generated positions use this
  // original bytecode provenance when an owning transformation supplied it.
  std::optional<abc::CodeOffset> origin;
};
// The pinned lifter proves that this allocation has no language exception.
// A source owner may exclude its resource failure while keeping the success path.
[[nodiscard]] inline bool HasLexicalAllocationResourceFailure(const SemanticInstruction& instruction) {
  return std::holds_alternative<PushEnvironment>(instruction.operation) &&
      instruction.effects.exceptional == ExceptionalCompletion::kMayThrow &&
      instruction.effects.exception_cause == ExceptionCause::kResourceExhaustion;
}
inline void ExcludeLexicalAllocationResourceFailure(SemanticEffects& effects) {
  effects.exceptional = ExceptionalCompletion::kImpossible;
  effects.before_throw = LanguageEffect::kNone;
  effects.exception_refinement = ExceptionRefinement::kLexicalAllocationResource;
}
// A scope exit changes the current frame without touching its cells, the
// pending value or user code. Consumers still prove the frame transition
// and its position in the original control flow.
[[nodiscard]] inline bool IsLexicalScopeExit(const SemanticInstruction& instruction) {
  const auto& effects = instruction.effects;
  return std::holds_alternative<PopEnvironment>(instruction.operation) &&
      effects.normal == (LanguageEffect::kEnvironmentRead | LanguageEffect::kEnvironmentWrite) &&
      effects.before_throw == LanguageEffect::kNone &&
      effects.exceptional == ExceptionalCompletion::kImpossible &&
      effects.normal_registers.read_count == 0 && !effects.normal_registers.range &&
      !effects.normal_registers.write;
}
struct SemanticMethod {
  std::vector<SemanticInstruction> instructions;
  NormalFlow flow;
  RegisterSsa ssa;
  std::size_t allocated_bytes = 0;
};
enum class SemanticError : std::uint8_t {
  kUnsupportedProfile,
  kUnsupportedInstruction,
  kMalformedInstruction,
  kExceptionRegions,
  kFlow,
  kSsa,
  kResourceLimit,
  kNonExecutableInstruction,
  kUnnormalizedGeneratorEntry,
  kUnprovedPrivateName,
  kUnprovedPrivateNameLifetime,
  kUnprovedPrivateNameObservers,
  kUnprovedPrivateNameMemberEffects,
  kUnprovedPrivateNameMemberLifetimes,
  kPrivateFieldPremise,
  kPrivateInstallationPremise,
};
struct SemanticFailure {
  SemanticError kind;
  abc::CodeOffset pc;
  std::variant<std::monostate, RegisterUseFailure, IdfError,
               DominatorError, SsaError> ssa_cause;
  std::optional<NonExecutableEvidence> non_executable;
  // Input refusals that can be retained as source gaps account for lifting.
  std::size_t allocated_bytes = 0;
  std::uint64_t work_units = 0;
};
using SemanticResult = std::variant<SemanticMethod, SemanticFailure>;
using InstructionLift = std::variant<SemanticInstruction, SemanticFailure>;
// Only an observation graph may retain unbound private events. A source
// graph requires the owning class, slot lifetime and operation proof first.
enum class PrivateNameUse : std::uint8_t { kRejectUnproved, kObserve };

// Same raw-instruction lifting used by BuildSemanticMethod, without normal
// CFG/SSA admission. Does not remove handlers or infer async ownership.
// frame is borrowed for this call and enables implicit argument-slot reads;
// it must describe frame_size exactly. It is not a callable-owner certificate.
[[nodiscard]] InstructionLift LiftSemanticInstruction(
    const abc::BodyInstruction& site, abc::ProfileId profile,
    std::uint64_t frame_size, const abc::FrameLayout* frame = nullptr,
    PrivateNameUse private_names = PrivateNameUse::kRejectUnproved);

// One shared admission boundary for typed lifting, normal CFG and register
// SSA. It does not claim source equivalence, exception-flow SSA, or that a
// register entry value is JS undefined. Unsupported instructions are fatal to
// this path and may be handled by a separately verified legacy writer.
// AwaitSite entries are sorted, owner-proven async normalization certificates,
// not permissions inferred from raw await opcodes. They change only the source
// operation and its normal register effects, preserving original region PCs.
// Optional frame is borrowed only during construction. Argument snapshots own
// a validated compact window, not a pointer to caller state or captured values.
// Private field sites use the same unchanged body's working coordinates. The
// lifter checks physical operands and action, not the caller's class proof.
[[nodiscard]] SemanticResult BuildSemanticMethod(
    const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size,
    std::span<const AwaitSite> awaits = {},
    const abc::FrameLayout* frame = nullptr,
    std::span<const PrivateFieldSite> private_fields = {},
    std::span<const PrivateInstallationSite> private_installations = {});
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_SEMANTIC_IR_H_

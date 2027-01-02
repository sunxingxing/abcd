// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>

#include "abcd/artifact/frontend.h"
#include "abcd/ir/call_contract.h"
#include "abcd/ir/control_flow.h"
#include "abcd/ir/effects.h"
#include "abcd/ir/integer_constraint.h"
#include "abcd/native/predicate_logic.h"
#include "abcd/native/predicate_memory.h"
#include "abcd/native/vector_layout.h"

namespace abcd::native {
enum class Rounding : std::uint8_t {
  kNearestEven,
  kPositive,
  kNegative,
  kZero,
  kNearestAway,
  kCurrent,
  kOdd
};
enum class LinkModifier : std::uint8_t {
  kNone, kStack, kDynamic, kProgramCounter, kNonLandingProgramCounter, kRegister, kZero
};
enum class PointerAction : std::uint8_t {
  kSignCodeA, kSignCodeB, kSignDataA, kSignDataB,
  kAuthenticateCodeA, kAuthenticateCodeB, kAuthenticateDataA, kAuthenticateDataB,
  kStripCode, kStripData, kGenericCode
};
enum class Op {
  kNop,
  kLoad,
  kStore,
  kAtomic,
  kBulkTransfer,
  kClearExclusive,
  kPrefetch,
  kRangePrefetch,
  kDataMemoryBarrier,
  kDataSyncBarrier,
  kInstructionSyncBarrier,
  kSpeculationBarrier,
  kConsumptionOfSpeculativeDataBarrier,
  kDataGatheringHint,
  kYieldHint,
  kSendEvent,
  kSendLocalEvent,
  kWaitEvent,
  kWaitInterrupt,
  kWaitEventTimed,
  kWaitInterruptTimed,
  kBranchTargetIdentification,
  kClearBranchHistory,
  kSharedUpdateHint,
  kStorePriorityHint,
  kStoreSharedHint,
  kErrorSyncBarrier,
  kGuardedStackBarrier,
  kProfileSyncBarrier,
  kTraceSyncBarrier,
  kDataSyncBarrierNonXS,
  kDebugRestore,
  kDebugChangeState,
  kDebugHalt,
  kSupervisorCall,
  kHypervisorCall,
  kMonitorCall,
  kFeatureCheck,
  // Checked target-vector-length read with an architecture-owned selector.
  kScalableElementCount,
  kScalableLengthAdd,
  kScalablePredicateInit,
  kScalableWhileLess,
  kScalableWhileLessEqual,
  kScalablePredicateTest,
  kScalablePredicateCount,
  kScalablePredicateLogic,
  kScalableBreakBefore,
  kScalableBreakAfter,
  kScalablePredicateFirst,
  kScalablePredicateNext,
  kScalablePredicateReverse,
  kScalablePredicateUnpack,
  kLoadScalablePredicate,
  kStoreScalablePredicate,
  kScalableBroadcast,
  kLoadScalableVector,
  kStoreScalableVector,
  kSetPointerModifierMode,
  kSystemRead,
  kSystemWrite,
  kSystemReadPair,
  kSystemWritePair,
  kSystemInstruction,
  kSystemInstructionPair,
  kSystemInstructionResult,
  kWriteProcessorState,
  kAdjustStack,
  kSetStack,
  kStackAddress,
  // Apply signed displacement, then replace the address tag using the
  // original source, tag increment (value) and current target controls.
  kTaggedOffset,
  kRandomTag,
  kCheckedPointerOffset,
  kCheckedPointerProduct,
  kLoadTag,
  kLoadTagBlock,
  kStoreTag,
  kStoreTagBlock,
  kStoreZeroTag,
  kStoreZeroTagBlock,
  kStoreTaggedPair,
  kGuardedStore,
  kAtomicBlockLoad,
  kAtomicBlockStore,
  kAtomicBlockStoreStatus,
  kAtomicBlockStoreAccessData,
  kPointerTransform,
  kReturn,
  // Align PC by clearing distance low bits before adding the displacement.
  // An unfixed address remains symbolic and cannot establish a constant.
  kRelativeAddress,
  kRelativeLoad,
  kConstant,
  kAdd,
  kSub,
  kAddCarry,
  kSubCarry,
  kReadFlags,
  kWriteFlags,
  kInvertCarry,
  kRotateFlags,
  kEvaluateFlags,
  kToExternalFlags,
  kFromExternalFlags,
  kCompareAdd,
  kCompareSub,
  kAnd,
  kOr,
  kXor,
  kAndNot,
  kOrNot,
  kXorNot,
  kTableLookup,
  kTableExtend,
  kSaturatingShift,
  kSaturatingShiftToUnsigned,
  kBroadcast,
  kInsertLane,
  kExtractLane,
  kShiftLanes,
  kZip,
  kUnzip,
  kTranspose,
  kExtractBytes,
  kNarrow,
  kNarrowSigned,
  kNarrowUnsigned,
  kNarrowSignedToUnsigned,
  kHalvingAdd,
  kRoundedHalvingAdd,
  kHalvingSubtract,
  kAbsoluteDifference,
  kAccumulateAbsoluteDifference,
  kAccumulateSum,
  kSaturatingAdd,
  kSaturatingSubtract,
  kDotProduct,
  kMatrixProduct,
  kMultiply,
  kVectorIntrinsic,
  kPolynomialMultiply,
  kXorThree,
  kXorAndNot,
  kXorRotatedRightOperand,
  kRotateXorResult,
  kBitSelect,  // extra is the mask, selecting left when set, right otherwise.
  kEqualMask,
  kTestMask,
  kGreaterSignedMask,
  kGreaterUnsignedMask,
  kGreaterEqualSignedMask,
  kGreaterEqualUnsignedMask,
  kMultiplyAdd,
  kMultiplySub,
  kSignedMultiplyHigh,
  kUnsignedMultiplyHigh,
  kUDiv,
  kSDiv,
  kLsl,
  kLsr,
  kAsr,
  kRor,
  kSetIndexedBit,  // Set the bit in right indexed by the field of left.
  kCall,
  kTailCall,
  kRegionExit,  // Synthetic boundary before an unexecuted transfer.
  // Verified non-returning unwind transfer. value holds its physical link.
  kResume,
  kExceptionReturn,
  kUndefinedInstruction,
  kSoftwareBreakpoint,
  // Region-entry predicate over the runtime landing address. No instruction
  // is consumed and no machine register or condition flag is read.
  kLandingIs,
  kBranch,
  kZero,
  kNonzero,
  kBitClear,
  kBitSet,
  kCompareBranch,
  kConditional,
  kSelect,
  kSelectIncrement,
  kSelectInvert,
  kSelectNegate,
  kUnsignedField,
  kSignedField,
  kMergeField,
  kExtractPair,
  kInsert,
  kClz,
  kCtz,
  kCrc32,
  kCrc32Castagnoli,
  kRbit,
  kRev,
  kReverse16,
  kReverse32,
  kCountLeadingSign,
  kAbs,
  kNegate,
  kComplement,
  kReverseGroups,
  kSaturatingAbs,
  kSaturatingNegate,
  kMixedSaturatingAdd,
  kSaturatingDoubleMultiplyHigh,
  kRoundedDoubleMultiplyAddHigh,
  kRoundedDoubleMultiplySubHigh,
  kSaturatingDoubleMultiply,
  kSaturatingDoubleMultiplyAdd,
  kSaturatingDoubleMultiplySub,
  kLessSignedMask,
  kLessEqualSignedMask,
  kPopcount,
  kMaxSigned,
  kMaxUnsigned,
  kMinSigned,
  kMinUnsigned,
  kBitMove,
  kFloatCompare,
  kFloatEqualMask,
  kFloatGreaterMask,
  kFloatGreaterEqualMask,
  kFloatLessMask,
  kFloatLessEqualMask,
  kFloatMagnitudeGreaterMask,
  kFloatMagnitudeGreaterEqualMask,
  kFloatConditionalCompare,
  kFloatSelect,
  kFloatAbs,
  kFloatNegate,
  kFloatMax,
  kFloatMin,
  kFloatMaxNumber,
  kFloatMinNumber,
  kFloatRound,
  kFloatConvert,
  kFloatScale,
  kFloat8MultiplyAdd,
  kFloat8DotProduct,
  kFloat8MatrixProduct,
  kFloat8ToHalf,
  kFloat8ToBFloat,
  kFloatToFloat8,
  kBFloatConvert,
  kBFloatMultiplyAdd,
  kHalfDotProduct,
  kHalfMatrixProduct,
  kBFloatDotProduct,
  kBFloatMatrixProduct,
  kIntegerToFloat,
  kFloatToInteger,
  kFloatToInt32Modulo,
  kFloatSquareRoot,
  kFloatMultiply,
  kFloatMultiplyExtended,
  kFloatAbsoluteDifference,
  kFloatAbsoluteMin,
  kFloatAbsoluteMax,
  kComplexAdd,
  kComplexMultiplyAdd,
  kFloatReciprocalEstimate,
  kFloatReciprocalSquareRootEstimate,
  kFloatReciprocalExponent,
  kUnsignedReciprocalEstimate,
  kUnsignedReciprocalSquareRootEstimate,
  kFloatReciprocalStep,
  kFloatReciprocalSquareRootStep,
  kFloatDivide,
  kFloatAdd,
  kFloatSubtract,
  kFloatNegatedMultiply,
  // Three vector inputs. extra holds the addend register.
  kFloatMultiplyAdd,
  kFloatMultiplySubtract,
  kFloatNegatedMultiplyAdd,
  kFloatNegatedMultiplySubtract
};
enum class LanePattern : std::uint8_t {
  kIndependent,
  kPairs,
  kReduction,
  kTreeReduction,
  kWiden,
  kWidenRight,
  kWidenInterleaved,  // upper_half selects odd lanes, otherwise even.
  kWidenPairs,
  kNarrowHigh
};
// Masks use architectural register numbers in independent banks. Only
// the ABI policy translates its private save-slot IDs into these numbers.
struct ReturnChecks {
  std::uint32_t general = 0;
  std::uint32_t vector_low64 = 0;
  explicit operator bool() const { return general || vector_low64; }
};
enum class RegisterView : std::uint8_t {
  kGeneral,
  kVectorLow,
  kVectorHigh,
  kVectorFull,
  kScalablePredicate,
  kScalableVector
};
using ir::IntegerRelation;
using artifact::Shift;
// Width is nonzero for field operations. Both ranges fit the operand width.
struct BitField {
  std::uint8_t source, destination, width;
};
struct Extension {
  std::uint8_t width = 0;
  bool sign = false;
};
enum class AddressMode : std::uint8_t {
  kOffset,
  kPreIndex,
  kPostIndex,
  kRegisterOffset,
  kLiteral,  // PC-relative load, possibly resolved to an absolute address.
  kRuntimeScaled  // Displacement is a multiplier, not a byte offset.
};
using MemoryOrder = ir::Ordering;
enum class AtomicAction : std::uint8_t {
  kAdd,
  kClear,
  kXor,
  kSet,
  kSignedMax,
  kSignedMin,
  kUnsignedMax,
  kUnsignedMin,
  kExchange,
  kCompareExchange,
  kFloatAdd,
  kFloatMax,
  kFloatMin,
  kFloatMaxNumber,
  kFloatMinNumber,
  kBFloatAdd,
  kBFloatMax,
  kBFloatMin,
  kBFloatMaxNumber,
  kBFloatMinNumber
};
enum class AddressAuthentication : std::uint8_t { kNone, kDataA, kDataB };
struct MemoryAccess {
  StructureLayout layout = StructureLayout::kNone;
  bool register_post_index : 1 = false;
  bool two_granules : 1 = false;
  AddressAuthentication authentication : 2 = AddressAuthentication::kNone;
  bool Authenticated() const { return authentication != AddressAuthentication::kNone; }
  bool DirectStack() const { return stack && !Authenticated(); }
  ir::WriteCheck write_check : 2 = ir::WriteCheck::kNone;
  // For kAtomic, left is the address, right the new input, and dst receives
  // the old value unless discarded. Compare-exchange also reads dst.
  AtomicAction action = AtomicAction::kAdd;
  std::uint8_t bits = 0;  // Per element, independent of the destination width.
  AddressMode mode = AddressMode::kOffset;
  bool stack = false;
  bool pair = false;
  // A pair can be a single wide request or two independently faulting
  // transfers. Ordering alone never determines the number of requests.
  bool combined_pair = false;
  bool non_temporal = false;
  bool exclusive = false;
  // The target execution context determines the effective access privilege.
  bool unprivileged_request = false;
  // A result-less atomic still reads and writes memory. It does not define
  // a register, even on targets where every vector register is writable.
  bool discard_result = false;
  std::uint8_t prefetch_code = 0;
  std::uint8_t status =
      0;  // Conditional store result, independent of the data width.
  std::uint8_t second = 0;  // Second transfer register in address order.
  bool sign = false;
  MemoryOrder order = MemoryOrder::kPlain;
  bool Indexed() const {
    return register_post_index || mode == AddressMode::kRegisterOffset;
  }
  bool Writeback() const {
    return mode == AddressMode::kPreIndex || mode == AddressMode::kPostIndex;
  }
};
constexpr bool SynchronousTrap(Op op) {
  // This execution view models fetched ELF code, never instructions
  // injected by a debugger while the processing element is halted.
  return op == Op::kUndefinedInstruction || op == Op::kSoftwareBreakpoint ||
         op == Op::kDebugRestore || op == Op::kDebugChangeState;
}

struct Operation {
  Op op;
  constexpr bool PermutesScalablePredicates() const {
    return data_view == RegisterView::kScalablePredicate &&
           (op == Op::kZip || op == Op::kUnzip || op == Op::kTranspose ||
            op == Op::kScalablePredicateReverse);
  }
  // Reverse and unpack use Pn. Binary permutations use Pn and Pm. Other readers use Pg and Pn,
  // and logic adds Pm as extra. Neither fixed-width bank owns them.
  constexpr bool ReadsScalablePredicates() const {
    return op == Op::kScalablePredicateTest || op == Op::kScalablePredicateCount ||
           op == Op::kScalableBreakBefore || op == Op::kScalableBreakAfter ||
           op == Op::kScalablePredicateFirst || op == Op::kScalablePredicateNext ||
           op == Op::kScalablePredicateLogic || op == Op::kScalablePredicateUnpack ||
           PermutesScalablePredicates();
  }
  constexpr bool ScalablePredicateMemory() const {
    return op == Op::kLoadScalablePredicate || op == Op::kStoreScalablePredicate;
  }
  constexpr bool ScalableVectorMemory() const {
    return op == Op::kLoadScalableVector || op == Op::kStoreScalableVector;
  }
  constexpr bool ScalableWhile() const {
    return op == Op::kScalableWhileLess || op == Op::kScalableWhileLessEqual;
  }
  constexpr bool ScalarScalableCount() const {
    return op == Op::kScalableElementCount || op == Op::kScalableLengthAdd;
  }
  constexpr bool ReadsScalableLength() const {
    return ScalarScalableCount() || op == Op::kScalablePredicateInit ||
           ScalableWhile() || ReadsScalablePredicates() ||
           ScalablePredicateMemory() || ScalableVectorMemory() || op == Op::kScalableBroadcast;
  }
  constexpr bool Prefetch() const {
    return op == Op::kPrefetch || op == Op::kRangePrefetch;
  }
  constexpr bool ExecutionHint() const {
    return op == Op::kYieldHint || op == Op::kSendEvent ||
           op == Op::kSendLocalEvent;
  }
  // An environment handler may resume at the following instruction.
  // It is not a direct call and does not establish a new link register.
  constexpr bool EnvironmentTransfer() const {
    return op == Op::kSupervisorCall || op == Op::kHypervisorCall ||
           op == Op::kMonitorCall || op == Op::kDebugHalt;
  }
  constexpr bool SingleSystemInstruction() const {
    return op == Op::kSystemInstruction || op == Op::kSystemInstructionResult;
  }
  constexpr bool SystemAccess() const {
    return op == Op::kSystemRead || op == Op::kSystemWrite ||
           op == Op::kSystemReadPair || op == Op::kSystemWritePair ||
           SingleSystemInstruction() || op == Op::kSystemInstructionPair || op == Op::kWriteProcessorState;
  }
  // Target-defined system operations may affect storage without an
  // ordinary load/store address, e.g. cache maintenance by address.
  bool UnknownStorageEffect() const {
    return EnvironmentTransfer() || SingleSystemInstruction() || op == Op::kSystemInstructionPair ||
           op == Op::kSystemWritePair;
  }
  constexpr bool Waits() const {
    return op == Op::kWaitEvent || op == Op::kWaitInterrupt ||
           op == Op::kWaitEventTimed || op == Op::kWaitInterruptTimed;
  }
  constexpr bool SystemHint() const {
    return op == Op::kBranchTargetIdentification || op == Op::kClearBranchHistory ||
           op == Op::kSharedUpdateHint || op == Op::kStorePriorityHint ||
           op == Op::kStoreSharedHint;
  }
  constexpr bool OrderedHint() const {
    return op == Op::kConsumptionOfSpeculativeDataBarrier ||
           op == Op::kDataGatheringHint;
  }
  bool Barrier() const {
    return op == Op::kDataMemoryBarrier || op == Op::kDataSyncBarrier ||
           op == Op::kDataSyncBarrierNonXS || op == Op::kErrorSyncBarrier ||
           op == Op::kGuardedStackBarrier || op == Op::kProfileSyncBarrier ||
           op == Op::kTraceSyncBarrier ||
           op == Op::kInstructionSyncBarrier || op == Op::kSpeculationBarrier ||
           OrderedHint();
  }
  // These operations preserve data registers and flags. Their ordering,
  // exclusive monitor and hint effects are still observable.
  bool PreservesRegisterFile() const {
    return op == Op::kNop || Prefetch() || Barrier() || ExecutionHint() ||
           Waits() || SystemHint() || op == Op::kSetPointerModifierMode ||
           op == Op::kClearExclusive || SynchronousTrap(op);
  }
  // Direct operands only. A call may touch memory but has no transfer
  // width, base or stack slot of its own.
  constexpr bool TagLoad() const { return op == Op::kLoadTag || op == Op::kLoadTagBlock; }
  constexpr bool TagStore() const {
    return op == Op::kStoreTag || op == Op::kStoreTagBlock ||
           op == Op::kStoreZeroTag || op == Op::kStoreZeroTagBlock ||
           op == Op::kStoreTaggedPair;
  }
  bool DynamicTagBlock() const {
    return op == Op::kLoadTagBlock || op == Op::kStoreTagBlock ||
           op == Op::kStoreZeroTagBlock;
  }
  ir::MemoryEffect DirectMemory() const {
    ir::MemoryEffect effect{};
    const auto storage = memory.DirectStack() && !DynamicTagBlock()
                             ? ir::Storage::kStack : ir::Storage::kAny;
    if (ReadsMemory()) effect.reads = storage;
    if (WritesMemory()) effect.writes = storage;
    if (!effect.Accesses()) return effect;
    if (Bulk()) {
      effect.bulk = bulk;
      if (bulk.action == ir::BulkTransfer::Action::kTaggedFill)
        effect.tags = ir::AllocationTags::kWithData;
      effect.conditional = true;
      effect.unprivileged_request = bulk.read_unprivileged || bulk.write_unprivileged;
      return effect;
    }
    if (TagLoad() || op == Op::kStoreTag || op == Op::kStoreTagBlock)
      effect.tags = ir::AllocationTags::kOnly;
    else if (TagStore())
      effect.tags = ir::AllocationTags::kWithData;
    effect.sequence = TransferSequence();
    effect.order = memory.order;
    effect.highest_address_first =
        memory.combined_pair && op == Op::kStore && displacement < 0;
    effect.exclusive = memory.exclusive;
    effect.unprivileged_request = memory.unprivileged_request;
    effect.authenticated_address = memory.Authenticated();
    effect.write_check = memory.write_check;
    effect.guarded_stack = op == Op::kGuardedStore;
    effect.atomic_transfer = AtomicBlock();
    effect.atomic_update = op == Op::kAtomic;
    effect.conditional =
        ConditionalStore() || ScalableVectorMemory() || effect.write_check != ir::WriteCheck::kNone ||
        (effect.atomic_update && memory.action == AtomicAction::kCompareExchange);
    return effect;
  }
  // dst is the destination pointer, left the count and right the source
  // pointer or fill data. Only a copy advances the third operand.
  constexpr bool Bulk() const { return op == Op::kBulkTransfer; }
  template <class Visit>
  void ProgressRegisters(Visit visit) const {
    visit(dst);
    visit(left);
    if (bulk.Copies()) visit(right);
  }
  constexpr bool BlockStoreStatus() const {
    return op == Op::kAtomicBlockStoreStatus || op == Op::kAtomicBlockStoreAccessData;
  }
  constexpr bool BlockStore() const { return op == Op::kAtomicBlockStore || BlockStoreStatus(); }
  bool AtomicBlock() const { return op == Op::kAtomicBlockLoad || BlockStore(); }
  // A block load publishes all destinations together. A store only defines
  // its optional status. Both address discovery and SSA must kill the same facts.
  template <class Visit>
  void BlockResults(unsigned zero, Visit visit) const {
    if (op == Op::kAtomicBlockLoad) {
      for (unsigned i = 0; i < register_count; ++i) visit(dst + i);
    } else if (BlockStoreStatus() && memory.status != zero) {
      visit(memory.status);
    }
  }
  constexpr bool ReadsMemory() const {
    if (Bulk()) return bulk.Copies();
    return op == Op::kLoad || op == Op::kAtomic || op == Op::kRelativeLoad ||
           TagLoad() || op == Op::kAtomicBlockLoad || op == Op::kLoadScalablePredicate ||
           op == Op::kLoadScalableVector;
  }
  // Consecutive system-register pairs and encoded memory pairs share
  // destination invalidation, but only the latter have memory footprints.
  bool HasPairedResult() const {
    return op == Op::kSystemReadPair || (memory.pair && !NoDataResult());
  }
  unsigned SecondResult() const {
    return op == Op::kSystemReadPair ? dst + 1 : memory.second;
  }
  // Z writes include the fixed V alias. Predicate writes have no such alias.
  bool HasFixedDataResult() const {
    return data_view != RegisterView::kScalablePredicate && !NoDataResult();
  }
  bool NoDataResult() const {
    return op == Op::kScalablePredicateTest || op == Op::kStoreScalablePredicate ||
           op == Op::kStoreScalableVector ||
           op == Op::kSystemWrite || op == Op::kSystemWritePair || op == Op::kSystemInstruction ||
           op == Op::kSystemInstructionPair || op == Op::kWriteProcessorState ||
           op == Op::kStore || op == Op::kGuardedStore || TagStore() || BlockStore() ||
           (op == Op::kAtomic && memory.discard_result);
  }
  bool ConditionalStore() const {
    return (op == Op::kStore && memory.exclusive) || BlockStoreStatus();
  }
  constexpr bool WritesMemory() const {
    return op == Op::kStore || op == Op::kGuardedStore || op == Op::kAtomic ||
           Bulk() || TagStore() || BlockStore() || op == Op::kStoreScalablePredicate ||
           op == Op::kStoreScalableVector;
  }
  constexpr bool AccessesMemory() const { return ReadsMemory() || WritesMemory(); }
  bool SimpleAccessExceptOrder() const {
    return memory.write_check == ir::WriteCheck::kNone &&
           !memory.combined_pair && !memory.exclusive && !memory.Authenticated() &&
           !memory.non_temporal && !memory.unprivileged_request;
  }
  bool OrdinaryAccessAttributes() const {
    return memory.order == MemoryOrder::kPlain && SimpleAccessExceptOrder();
  }
  bool PlainTransferAttributes() const {
    return memory.layout == StructureLayout::kNone && OrdinaryAccessAttributes();
  }
  bool PlainDataTransfer() const {
    return (op == Op::kLoad || op == Op::kStore) &&
           memory.mode != AddressMode::kLiteral && memory.mode != AddressMode::kRuntimeScaled &&
           PlainTransferAttributes();
  }
  // Lifted PC-relative loads have no register base, even after address resolution.
  bool PlainLiteralLoad() const {
    return op == Op::kLoad && memory.mode == AddressMode::kLiteral && !memory.stack &&
           !memory.pair && !memory.register_post_index && !memory.discard_result &&
           PlainTransferAttributes();
  }
  bool IntegerTransferWidth() const {
    return GeneralData() &&
           (memory.bits == 8 || memory.bits == 16 || memory.bits == 32 || memory.bits == 64);
  }
  bool PlainIntegerTransfer() const { return IntegerTransferWidth() && PlainDataTransfer(); }
  bool PlainScalarTransfer() const { return !memory.pair && PlainIntegerTransfer(); }
  // A physical result can be observed independently of any field or
  // array layout. The address is evaluated before base writeback.
  bool PlainScalarRead() const {
    return op == Op::kLoad && !memory.discard_result && !memory.register_post_index &&
           PlainScalarTransfer();
  }
  bool ScalarOffsetRead() const {
    return memory.mode == AddressMode::kOffset && PlainScalarRead();
  }
  // Relative to the SP at this read, not necessarily the entry frame.
  bool StackOffsetRead() const { return memory.stack && ScalarOffsetRead(); }
  bool PlainVectorDataTransfer() const {
    return (data_view == RegisterView::kVectorFull || data_view == RegisterView::kVectorLow) &&
           PlainDataTransfer() && !memory.register_post_index;
  }
  // Only the address base can be written in the general register bank.
  bool PlainVectorTransfer() const {
    return PlainVectorDataTransfer() && (memory.mode == AddressMode::kOffset || memory.Writeback());
  }
  // Two field observations, still one pair operation in the effect graph.
  bool PlainFieldPair() const {
    return memory.pair && !memory.stack &&
           (memory.mode == AddressMode::kOffset || memory.mode == AddressMode::kPreIndex ||
            memory.mode == AddressMode::kPostIndex) &&
           (memory.bits == 32 || memory.bits == 64) && PlainIntegerTransfer();
  }
  // Guest fields do not own stack alignment or frame lifetime checks.
  bool PlainFieldTransfer() const { return !memory.stack && PlainScalarTransfer(); }
  // Only the address is shared across register banks. The original
  // operation still owns the data registers and pair transfer order.
  bool ReadingFieldAccess() const {
    if (memory.stack || memory.discard_result ||
        (memory.mode != AddressMode::kOffset &&
         (memory.pair || memory.mode != AddressMode::kRegisterOffset))) return false;
    if (GeneralData()) return memory.pair ? PlainFieldPair() : PlainScalarTransfer();
    return PlainVectorDataTransfer() &&
           (memory.bits == 8 || memory.bits == 16 || memory.bits == 32 ||
            memory.bits == 64 || memory.bits == 128);
  }
  // One physical write site may cover two sequential transfers. Its full
  // byte footprint is relevant to aliasing, not a claim of atomicity.
  // A dynamic return check observes the actual reloads even when the
  // address advances. This does not authorize a static caller footprint.
  bool OrdinaryFieldWrite() const {
    return op == Op::kStore &&
           (PlainFieldTransfer() || PlainFieldPair() || (!memory.stack && PlainVectorTransfer()));
  }
  // The sequence starts at the old base. A register increment affects
  // only later addresses and commits after the last successful element.
  bool PlainStructureTransfer() const {
    return (op == Op::kStore || op == Op::kLoad) && !memory.stack && !memory.pair &&
           !memory.discard_result && OrdinaryAccessAttributes() &&
           (memory.layout == StructureLayout::kContiguous ||
            memory.layout == StructureLayout::kInterleaved || memory.layout == StructureLayout::kLane ||
            (op == Op::kLoad && memory.layout == StructureLayout::kReplicate)) &&
           (memory.mode == AddressMode::kPostIndex ||
            (memory.mode == AddressMode::kOffset && !memory.register_post_index)) &&
           TransferBytes() != 0;
  }
  bool CheckableFieldStore() const {
    if (memory.layout != StructureLayout::kNone)
      return op == Op::kStore && PlainStructureTransfer();
    // The memory callback retains release ordering. Only the effect on
    // saved registers can be deferred to the actual reloads at return.
    if (memory.order == MemoryOrder::kRelease || memory.order == MemoryOrder::kLimitedRelease)
      return op == Op::kStore && IntegerTransferWidth() && SimpleAccessExceptOrder() &&
             memory.mode == AddressMode::kOffset && !memory.stack && !memory.pair &&
             !memory.register_post_index && !memory.discard_result;
    // A checked exit compares actual reloads, even for a dynamic vector
    // address. Keep that address out of fixed field and footprint proofs.
    if (op == Op::kStore && !memory.stack && !memory.pair &&
        memory.mode == AddressMode::kRegisterOffset && PlainVectorDataTransfer()) return true;
    return !memory.register_post_index && OrdinaryFieldWrite();
  }
  bool PlainFieldStore() const { return !memory.Writeback() && OrdinaryFieldWrite(); }
  unsigned bits;
  unsigned dst = 0, left = 0, right = 0, extra = 0;
  bool immediate = false, flags = false;
  // When set, value identifies the containing function whose loaded entry
  // supplies PC. Never use this ID as a literal address or register fact.
  bool symbolic_pc : 1 = false;
  LinkModifier link_modifier : 3 = LinkModifier::kNone;
  bool TransformsLink() const { return link_modifier != LinkModifier::kNone; }
  bool ReadsLinkSite() const { return link_modifier == LinkModifier::kRegister; }
  bool UsesLinkPC() const {
    return link_modifier == LinkModifier::kProgramCounter ||
           link_modifier == LinkModifier::kNonLandingProgramCounter;
  }
  bool PlainJump() const { return op == Op::kBranch && !AuthenticatesTarget(); }
  bool PlainDirectCall() const {
    return (op == Op::kCall || op == Op::kTailCall) &&
           !register_target && !relocated_call && !TransformsLink();
  }
  bool PlainReturn() const { return op == Op::kReturn && !TransformsLink(); }
  bool relocated_call = false;
  // Read left before any link write. Both jumps and calls require target proof.
  bool register_target = false;
  bool AuthenticatesTarget() const {
    return register_target && (pointer_action == PointerAction::kAuthenticateCodeA ||
                               pointer_action == PointerAction::kAuthenticateCodeB);
  }
  // Packed operations use bits for the active vector width (input width
  // for reductions). Widening names the narrower inputs explicitly.
  std::uint8_t element_bits = 0;
  std::uint8_t input_element_bits = 0;
  // Target-local selector, meaningful only for kVectorIntrinsic.
  std::uint8_t vector_intrinsic = 0;
  std::uint8_t destination_level = 0;  // Debug change-state exception level.
  LanePattern lane_pattern = LanePattern::kIndependent;
  bool upper_half = false;
  bool second_float8_format = false;
  std::uint8_t product_byte = 0;  // Byte within each widening product group.
  // A selected right operand reads source_lane from the full register,
  // independently of the active width or the left operand's source half.
  bool indexed_right = false;
  // Dot and matrix products specify each input's signedness separately.
  bool unsigned_right = false;
  std::uint8_t source_lane = 0, destination_lane = 0;
  // Complex arithmetic selects pairs, not individual real components.
  std::uint8_t quarter_turns = 0;
  std::uint8_t register_count = 1;
  bool round_shift = false, accumulate_shift = false, insert_shift = false;
  bool signal_all_nans = false;
  std::uint8_t source_bits =
      0;  // Input width for conversions, checksums and packed lookup indices.
  std::uint8_t fractional_bits = 0;  // Zero denotes an unscaled integer.
  bool unsigned_integer = false;
  Rounding rounding = Rounding::kCurrent;
  bool signal_inexact = false;
  std::uint8_t signed_range_bits = 0;  // Optional signed range after rounding.
  // The data view also applies to a store source and the second pair member.
  // Memory bases and indices remain in the general register file.
  RegisterView data_view = RegisterView::kGeneral;
  RegisterView left_view = RegisterView::kGeneral;
  PredicateLogic predicate_logic = PredicateLogic::kAnd;
  bool merge_inactive = false;
  ir::BulkTransfer bulk{};
  LanePermutation Permutation() const {
    using Order = LanePermutation::Order;
    switch (op) {
      case Op::kZip:
        return {Order::kZip, upper_half};
      case Op::kUnzip:
        return {Order::kUnzip, upper_half};
      case Op::kTranspose:
        return {Order::kTranspose, upper_half};
      case Op::kExtractBytes:
        return {Order::kExtract, distance};
      case Op::kScalablePredicateReverse:
        return {Order::kReverse, 0};
      default:
        return {};
    }
  }
  bool DerivesFrameAddress() const {
    return op == Op::kStackAddress && bits == 64;
  }
  bool AdjustsStack() const {
    return destination_stack || op == Op::kAdjustStack || op == Op::kSetStack;
  }
  // A narrow stack write zero-extends even when the displacement is zero.
  bool TruncatesStack() const {
    return bits == 32 && AdjustsStack();
  }
  bool LogicalStackWrite() const {
    return destination_stack && immediate &&
           (op == Op::kAnd || op == Op::kOr || op == Op::kXor);
  }
  bool ReplacesStackBase() const {
    return op == Op::kSetStack || LogicalStackWrite();
  }
  bool StackRegisterOffset() const {
    return (AdjustsStack() || op == Op::kStackAddress) && right_extension.width;
  }
  // ABI needs an exact index for writes to SP. An address computed into
  // a general register only needs the index if a later proof reads it.
  bool NeedsStackIndex(bool indirect) const {
    return (!Prefetch() && (memory.stack || indirect) && memory.Indexed()) ||
           (AdjustsStack() && StackRegisterOffset());
  }
  // Only a direct base can establish frame and input-relative addresses.
  // An authenticated load reads left, but the access uses a transformed value.
  bool ReadsAddressBase() const {
    return ReplacesStackBase() ||
           (AccessesMemory() && !Bulk() && !memory.stack &&
            !memory.Authenticated() && memory.mode != AddressMode::kLiteral);
  }
  // The CRC seed and result are 32-bit even when the data operand
  // consumes a full 64-bit register. Subword data uses a 32-bit container.
  unsigned RightRegisterBits() const {
    return (op == Op::kCrc32 || op == Op::kCrc32Castagnoli) && source_bits == 64
               ? 64u
               : bits;
  }
  bool GeneralData() const { return data_view == RegisterView::kGeneral; }
  // A zero prefix of the right operand leaves the same prefix of the
  // left operand intact. This says nothing about flag side effects.
  bool PreservesLeftPrefix() const {
    return op == Op::kAdd || op == Op::kSub || op == Op::kOr ||
           op == Op::kXor || op == Op::kAndNot;
  }
  // A zero-register OR moves one register at the encoded operand width.
  // Only the full-width form is also a pointer identity.
  bool RegisterMove(unsigned zero) const {
    return op == Op::kOr && !immediate && left == zero && !distance &&
           !right_extension.width;
  }
  // A complete machine word is copied without conversion. Vector lane
  // selection is resolved separately by the register location index.
  bool CopiesAddressWord() const {
    if (immediate) return false;
    if (op == Op::kBitMove) return bits == 64;
    if (element_bits != 64) return false;
    return op == Op::kInsertLane || op == Op::kBroadcast ||
           (op == Op::kExtractLane && unsigned_integer && bits == 64);
  }
  std::uint64_t value = 0;
  Shift shift = Shift::kLeft;
  unsigned distance = 0;
  std::int64_t displacement = 0;
  unsigned condition = 0;
  IntegerRelation relation = IntegerRelation::kEqual;
  std::uint8_t fallback_flags =
      0;  // Conditional compare, N Z C V in bits 3..0.
  // Memory operands: left is the base, dst and memory.second are transfer
  // registers in address order (sources for stores). Displacement is in bytes.
  // Atomic replacement inputs are right and (for pairs) extra.
  // For register offsets, right is instead the index. Extend it to 64 bits
  // using right_extension before scaling by 2^distance.
  MemoryAccess memory{};
  // The encoded offset register can be architectural zero. Extension
  // and scaling preserve zero. A post-index register only updates the
  // base after the access, so it never contributes to this offset.
  bool DynamicMemoryOffset(unsigned zero) const {
    return memory.mode == AddressMode::kRegisterOffset && right != zero;
  }
  // Constant part of the effective address in machine arithmetic.
  // A post-index displacement updates the base only after the transfer.
  std::int64_t AccessDisplacement(std::uint64_t origin = 0) const {
    if (memory.mode != AddressMode::kPostIndex) origin += displacement;
    return std::bit_cast<std::int64_t>(origin);
  }
  // A possible access is usable for exclusion only, never initialization.
  std::optional<ir::MemoryRange> RuntimeAccessEnvelope() const {
    if ((!ScalablePredicateMemory() && !ScalableVectorMemory()) || memory.stack ||
        memory.mode != AddressMode::kRuntimeScaled || !PlainTransferAttributes()) return {};
    return std::bit_cast<ScaledByteLimits>(value).Envelope(displacement);
  }
  ir::MemorySequence TransferSequence() const {
    if (ScalableVectorMemory()) return PredicatedVectorSequence(memory.bits);
    if (ScalablePredicateMemory()) return kScalablePredicateMemorySequence;
    if (!AccessesMemory() || Bulk() || DynamicTagBlock()) return {};
    if (AtomicBlock()) return {1, register_count * (memory.bits / 8u)};
    // One runtime request, including any partial data and tag effects.
    if (TagStore() || TagLoad())
      return {1, memory.two_granules ? 32u : 16u};
    if (memory.layout != StructureLayout::kNone)
      return StructureSequence(memory.layout, bits, memory.bits,
                               register_count);
    // Combined pairs request the full width once. This describes the
    // callback boundary, not a guarantee of hardware atomicity.
    const unsigned bytes = memory.bits / 8;
    if (memory.pair && (op == Op::kAtomic || ConditionalStore() ||
                        memory.combined_pair))
      return {1, 2 * bytes};
    return {memory.pair ? 2u : 1u, bytes};
  }
  unsigned TransferBytes() const { return TransferSequence().Bytes(); }
  BitField field{};
  // A signed extraction ending at the original sign bit needs no mask.
  bool ArithmeticRightImmediate() const {
    return op == Op::kSignedField && !field.destination && field.source &&
           field.source < bits && field.width == bits - field.source;
  }
  Extension left_extension{}, right_extension{};
  bool subtract_offset = false;
  // Source roles are independent, even when both encode the same slot.
  // The destination retains its ordinary discard semantics.
  bool left_stack : 1 = false;
  bool right_stack : 1 = false;
  bool destination_stack : 1 = false;
  // A normalized no-op may still witness an explicit result definition.
  bool identity_write : 1 = false;
  // Pointer transforms read left and use right (or SP) as modifier.
  // A second modifier is an explicit input, never an implicit read of dst.
  bool conditional_second_modifier : 1 = false;
  PointerAction pointer_action : 4 = PointerAction::kSignCodeA;
  bool UsesPointerKey() const {
    return op == Op::kPointerTransform && pointer_action != PointerAction::kStripCode &&
           pointer_action != PointerAction::kStripData;
  }
};
namespace detail {
constexpr ir::NormalPath ClassifyPath(Op op) {
  if (SynchronousTrap(op)) return ir::NormalPath::kTerminal;
  switch (op) {
    case Op::kReturn:
    case Op::kTailCall:
    case Op::kRegionExit:
    case Op::kExceptionReturn:
    case Op::kResume:
      return ir::NormalPath::kTerminal;
    case Op::kBranch:
      return ir::NormalPath::kJump;
    case Op::kZero:
    case Op::kNonzero:
    case Op::kBitClear:
    case Op::kBitSet:
    case Op::kCompareBranch:
    case Op::kConditional:
    case Op::kLandingIs:
      return ir::NormalPath::kBranch;
    default:
      return ir::NormalPath::kFallthrough;
  }
}
// Only opcode-invariant facts belong here. Width, register banks, flags,
// SP updates and authentication remain properties of each operation.
constexpr bool IntegerOpcode(Op op) {
  switch (op) {
    case Op::kConstant:
    case Op::kRelativeAddress:
    case Op::kStackAddress:
    case Op::kAdjustStack:
    case Op::kSetStack:
    case Op::kCheckedPointerOffset:
    case Op::kCheckedPointerProduct:
    case Op::kRandomTag:
    case Op::kTaggedOffset:
    case Op::kAdd:
    case Op::kSub:
    case Op::kReadFlags:
    case Op::kWriteFlags:
    // Feature checks happen at decode. These instructions only update NZCV.
    case Op::kInvertCarry:
    case Op::kRotateFlags:
    case Op::kEvaluateFlags:
    case Op::kFromExternalFlags:
    case Op::kToExternalFlags:
    case Op::kAddCarry:
    case Op::kSubCarry:
    case Op::kCompareAdd:
    case Op::kCompareSub:
    case Op::kAnd:
    case Op::kOr:
    case Op::kXor:
    case Op::kAndNot:
    case Op::kOrNot:
    case Op::kXorNot:
    case Op::kSignedMultiplyHigh:
    case Op::kUnsignedMultiplyHigh:
    // Native integer division here has defined zero and overflow results.
    case Op::kSDiv:
    case Op::kUDiv:
    case Op::kCrc32:
    case Op::kCrc32Castagnoli:
    case Op::kClz:
    case Op::kCtz:
    case Op::kCountLeadingSign:
    case Op::kPopcount:
    case Op::kAbs:
    case Op::kRev:
    case Op::kReverse16:
    case Op::kReverse32:
    case Op::kRbit:
    case Op::kMaxSigned:
    case Op::kMaxUnsigned:
    case Op::kMinSigned:
    case Op::kMinUnsigned:
    case Op::kMultiply:
    case Op::kMultiplyAdd:
    case Op::kMultiplySub:
    case Op::kLsl:
    case Op::kLsr:
    case Op::kAsr:
    case Op::kRor:
    case Op::kSetIndexedBit:
    case Op::kSelect:
    case Op::kSelectIncrement:
    case Op::kSelectInvert:
    case Op::kSelectNegate:
    case Op::kUnsignedField:
    case Op::kSignedField:
    case Op::kMergeField:
    case Op::kExtractPair:
    case Op::kInsert:
      return true;
    default:
      return false;
  }
}

struct OpcodeTraits {
  ir::NormalPath path;
  bool integer;
  ir::Completion completion;
  bool fixed_completion;
};

// Classify the opcode once. All bulk variants write, but the direction
// of reads and the concrete memory protocol remain instruction facts.
constexpr OpcodeTraits ClassifyOpcode(Op code) {
  using C = ir::Completion;
  const auto path = ClassifyPath(code);
  if (IntegerOpcode(code)) return {path, true, C::kUnknown, false};
  const Operation op{code};
  if (op.SystemAccess() || op.EnvironmentTransfer() || code == Op::kExceptionReturn ||
      op.ReadsScalableLength() || op.Waits() || code == Op::kErrorSyncBarrier ||
      code == Op::kProfileSyncBarrier || code == Op::kTraceSyncBarrier ||
      code == Op::kBranchTargetIdentification || op.AccessesMemory())
    return {path, false, C::kMayFault, true};
  if (op.SystemHint() || code == Op::kSetPointerModifierMode ||
      code == Op::kFeatureCheck || code == Op::kGuardedStackBarrier)
    return {path, false, C::kImpossible, true};
  if (SynchronousTrap(code)) return {path, false, C::kAlwaysFault, true};
  const bool simple = code == Op::kPointerTransform || code == Op::kNop ||
                      code == Op::kReturn || ir::HasTaken(path) ||
                      op.OrderedHint() || op.ExecutionHint() || op.Prefetch();
  return {path, false, simple ? C::kImpossible : C::kUnknown, false};
}
inline constexpr auto opcode_traits = [] {
  std::array<OpcodeTraits, static_cast<unsigned>(Op::kFloatNegatedMultiplySubtract) + 1> table{};
  for (unsigned i = 0; i < table.size(); ++i) {
    const auto op = static_cast<Op>(i);
    table[i] = ClassifyOpcode(op);
  }
  return table;
}();

constexpr OpcodeTraits Traits(Op op) {
  const auto index = static_cast<unsigned>(op);
  if (index < opcode_traits.size()) return opcode_traits[index];
  return ClassifyOpcode(op);
}
}  // namespace detail

constexpr ir::NormalPath LocalPath(Op op) { return detail::Traits(op).path; }
constexpr bool Branch(Op op) { return ir::HasTaken(LocalPath(op)); }

// Borrow the operation for this query. A fault may expose a partial
// transfer but never proves a completed register or slot write.
struct NativePhase {
  const Operation& op;
  bool abrupt;
  bool Calls() const { return op.op == Op::kCall || op.op == Op::kTailCall; }
  // Under a validated control graph and return convention. A transfer
  // remains observable even when it cannot itself produce an exception.
  // Tail calls and resume are terminal transfers with non-local effects.
  bool LocalControl() const { return op.op == Op::kReturn || Branch(op.op); }
  ir::Completion Completion() const {
    const auto traits = detail::Traits(op.op);
    if (traits.fixed_completion) return traits.completion;
    if (op.TransformsLink() || op.AuthenticatesTarget()) return ir::Completion::kMayFault;
    if (traits.integer)
      return op.GeneralData() && op.left_view == RegisterView::kGeneral &&
                     !op.element_bits && !op.input_element_bits
                 ? ir::Completion::kImpossible : ir::Completion::kUnknown;
    if (op.PermutesScalablePredicates() || op.UsesPointerKey()) return ir::Completion::kMayFault;
    return traits.completion;
  }
  bool IntegerEffect() const {
    return !abrupt && (op.AdjustsStack() || op.op == Op::kRandomTag ||
                       op.op == Op::kTaggedOffset || op.flags || op.op == Op::kReadFlags);
  }
  ir::AccessDirections MemoryDirections() const {
    if (detail::Traits(op.op).integer) return {};
    if (op.UnknownStorageEffect() || Calls()) return {true, true};
    return {op.ReadsMemory(), op.WritesMemory()};
  }
  ir::EffectPhase Describe() const { return DescribeInto(nullptr); }
  // Only a single operation can share a request across phases. An arbitrary
  // EffectView can have different operations and must project both.
  static ir::Effects ProjectBoth(const Operation& operation) {
    const NativePhase normal{operation, false};
    ir::Effects effects;
    effects.abrupt = normal.Completion();
    effects.normal = normal.DescribeInto(&effects.before_abrupt);
    return effects;
  }
  bool Observable() const {
    if (detail::Traits(op.op).integer) return IntegerEffect();
    return ReadsExecutionState() || op.UnknownStorageEffect() || Calls() || op.AccessesMemory() ||
           (!abrupt && (OtherNormalEffect() || op.Prefetch() || IsBarrier()));
  }

 private:
  bool ReadsExecutionState() const { return op.ReadsScalableLength() || op.op == Op::kSystemRead; }
  bool IsBarrier() const { return op.Barrier() || op.op == Op::kClearExclusive; }
  bool OtherNormalEffect() const {
    return IntegerEffect() || LocalControl() || op.ExecutionHint() || op.SystemAccess() ||
           op.Waits() || op.SystemHint() || op.op == Op::kFeatureCheck ||
           op.op == Op::kSetPointerModifierMode || op.op == Op::kExceptionReturn ||
           op.op == Op::kRegionExit || op.op == Op::kPointerTransform;
  }
  ir::EffectPhase DescribeInto(ir::EffectPhase* interrupted) const {
    ir::EffectPhase phase{};
    if (detail::Traits(op.op).integer) {
      if (interrupted) *interrupted = phase;
      phase.other = IntegerEffect();
      return phase;
    }
    phase.reads_execution_state = ReadsExecutionState();
    if (op.UnknownStorageEffect() || Calls()) {
      phase.calls = Calls();
      phase.other = !phase.calls;
      phase.memory.reads = phase.memory.writes = ir::Storage::kAny;
      if (interrupted) *interrupted = phase;
      return phase;
    }
    phase.other = op.Bulk();
    phase.memory = op.DirectMemory();
    if (interrupted) *interrupted = phase;
    if (!abrupt) {
      phase.other |= OtherNormalEffect();
      phase.prefetch = op.Prefetch();
      phase.barrier = IsBarrier();
    }
    return phase;
  }
};

// Machine faults do not imply language-level catch routing. Keep unknown
// completion for calls and unclassified operations, including FP traps.
inline ir::EffectView<NativePhase> ProjectEffects(const Operation& op) {
  const NativePhase normal{op, false};
  return {normal, {op, true}, normal.Completion()};
}
ir::EffectView<NativePhase> ProjectEffects(const Operation&&) = delete;

using artifact::Failure;
using artifact::Result;
using artifact::Source;
using Decoded = std::variant<Operation, Failure>;
// Bind the immutable target profile once. Instruction and graph walkers
// borrow the callable, so they never rebuild or copy its captured state.
using Decoder = std::function<Decoded(std::uint32_t, std::size_t)>;
struct ScalarConvention {
  std::uint32_t inputs;
  unsigned result;
};
enum class PlatformRegisterUse : unsigned char { kReserved, kCallerSaved };
struct RegisterRoles {
  unsigned link, platform, first_preserved, last_preserved, zero, size, frame;
  unsigned entry_stack_alignment = 1;  // No alignment assumed without an ABI.
  PlatformRegisterUse platform_use = PlatformRegisterUse::kReserved;
  constexpr bool ReservesPlatform() const {
    return platform_use != PlatformRegisterUse::kCallerSaved;
  }
  constexpr std::uint32_t PreservedMask() const {
    return first_preserved <= last_preserved && last_preserved < 32
               ? (UINT32_MAX >> (31 - last_preserved)) & (UINT32_MAX << first_preserved)
               : 0;
  }
  constexpr bool Valid() const {
    auto special = [&](unsigned id) {
      return id < size && (id < first_preserved || id > last_preserved);
    };
    return frame >= first_preserved && frame <= last_preserved &&
           first_preserved <= last_preserved && last_preserved < size &&
           special(link) && special(platform) && special(zero) &&
           link != platform && link != zero && zero != platform;
  }
};
struct JoinResult {
  bool changed = false;
  std::string_view failure{};
};
struct Point {
  std::optional<Operation> operation;
  std::size_t target = 0;
  enum class Fixup : unsigned char { kNone, kCall, kTail };
  Fixup fixup = Fixup::kNone;
  // During discovery operation.value holds the first observed register target.
  bool target_observed = false;
  // Local shape on a sealed projection only. Binding alone supplies no
  // effect guarantee, and observation before entry resolution is insufficient.
  bool HasBoundRegisterEntry() const {
    if (!target_observed || target == SIZE_MAX || !operation) return false;
    const auto& op = *operation;
    return op.op == Op::kCall && op.register_target &&
           !op.relocated_call && !op.AuthenticatesTarget() && !op.TransformsLink();
  }
  bool HasFrameRegisterEntry() const {
    return HasBoundRegisterEntry() && (!operation->symbolic_pc || independent_target);
  }
  // The closed projection prunes an ordinary call's continuation. It
  // supplies no completion facts for a replacement tail or a non-call.
  ir::CallContract InvocationCompletion() const {
    ir::CallContract facts;
    if (ordinary_call_no_return && operation && operation->op == Op::kCall)
      facts.Establish(ir::CallGuarantee::kNoNormalReturn);
    return facts;
  }
  ir::NormalPath NormalControl() const {
    if (!InvocationCompletion().MayReturnNormally()) return ir::NormalPath::kTerminal;
    return LocalPath(operation->op);
  }
  // Use dense projection indices. Keep edge occurrences distinct even
  // when both arms meet immediately. Consumers validate their own domain.
  template<class Visit>
  void VisitNormalSuccessors(std::size_t site, Visit&& visit) const {
    if (!operation) return;
    ir::VisitNormalEdges(NormalControl(), [&](unsigned ordinal, ir::FlowEdgeKind kind) {
      visit(ordinal, kind, kind == ir::FlowEdgeKind::kTaken ? target : site + 1);
    });
  }
  bool overlaps_data = false;
  // The sealed SSA target does not assume register preservation across
  // any normal resumption. Entry binding is a separate obligation.
  bool independent_target = false;
  bool ordinary_call_no_return = false;
  std::size_t leader = 0;
  // Physical word index for compacted runs. Dense graphs use their index.
  std::size_t original_word = 0;
  std::size_t Word(std::size_t index) const {
    return original_word ? original_word : index;
  }
};
struct StructuredFunction;
struct RegisterFacts;
struct EnvironmentConvention {
  std::uint32_t registers = 0;
  void (*publish)(std::span<const Point>, const RegisterFacts&, artifact::Source&) = nullptr;
  std::optional<unsigned> service_register{};
  // Full-width mapping response register. Unmap reports zero on success.
  std::optional<unsigned> mapping_result_register{};
};
struct Target {
  Decoder decode;
  RegisterRoles roles;
  Result (*render)(const StructuredFunction&);
  artifact::ByteOrder data_order = artifact::ByteOrder::kLittle;
  EnvironmentConvention environment{};
};
Decoded DecodeWord(artifact::Bytes code, std::size_t offset, const Decoder& decode);
}  // namespace abcd::native

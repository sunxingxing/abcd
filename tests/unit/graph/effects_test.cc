// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/operation_effects.h"
#include "abcd/ir/defined_bytes.h"
#include "abcd/ir/memory_range.h"
#include "abcd/ir/ordered_faults.h"
#include "abcd/native/operation.h"
#include "abcd/native/stack_definitions.h"

namespace {
using namespace abcd;
using Range = ir::MemoryRange;
static_assert(!Range::Shift(INT64_MIN, -1));
static_assert(!Range::Shift(INT64_MAX, 1));
static_assert(Range::Shift(0, INT64_MIN) == INT64_MIN);
static_assert(!Range::Project(-16, {}));
static_assert(!Range::Project(INT64_MAX - 15, {2, 8}));
static_assert(Range::Project(INT64_MAX - 16, {2, 8})->end == INT64_MAX);
static_assert(Range{-32, 0}.Contains(*Range::Project(-32, {4, 8})));
static_assert(!Range{-32, 0}.Contains(*Range::Project(-33, {4, 8})));
static_assert(!Range{-32, 0}.Contains(*Range::Project(-31, {4, 8})));
static_assert(!Range{-32, 0}.Contains({-16, -16}));
static_assert(!Range{1, 1}.Translated(0));
static_assert(!Range{2, 1}.Translated(3));
static_assert(!Range{-1, 0}.Translated(INT64_MIN));
static_assert(!Range{0, 1}.Translated(INT64_MAX));
static_assert(Range{0, 1}.Translated(INT64_MIN)->begin == INT64_MIN);
static_assert(Range{-1, 0}.Translated(INT64_MAX)->end == INT64_MAX);
static_assert(Range{-2, 2}.Translated(7)->Translated(-8)->begin == -3);
static_assert(Range{-2, 2}.Translated(-8, -3)->begin == -10);
static_assert(Range{-2, 2}.Translated(-8, -3)->end == -1);
static_assert(!Range{0, 4}.Translated(1, 0));
static_assert(!Range{-1, 0}.Translated(INT64_MIN, 0));
static_assert(!Range{0, 1}.Translated(0, INT64_MAX));

bool CheckDefinedBytes() {
  // An independent byte mask checks holes, adjacent fragments, idempotent
  // joins and releases without assuming how the intervals are stored.
  auto from_mask = [](unsigned mask) {
    ir::DefinedBytes bytes;
    for (int bit : {3, 0, 4, 2, 1, 5})
      if (mask & (1u << bit)) bytes.Define({bit - 6, bit - 5});
    return bytes;
  };
  for (unsigned a = 0; a < 64; ++a) {
    for (unsigned b = 0; b < 64; ++b) {
      auto bytes = from_mask(a);
      const auto other = from_mask(b);
      auto narrowed = bytes.NarrowedBy(other);
      if (narrowed.has_value() != ((a & b) != a)) return false;
      if (narrowed) bytes = std::move(*narrowed);
      if (bytes.NarrowedBy(other)) return false;
      for (int cut = 0; cut <= 6; ++cut) {
        bytes.DropBefore(cut - 6);
        for (int i = 0; i < 6; ++i) {
          for (int j = i + 1; j <= 6; ++j) {
            const auto mask = (1u << j) - (1u << i);
            if (bytes.Covers({i - 6, j - 6}) !=
                (i >= cut && (a & b & mask) == mask))
              return false;
          }
        }
      }
    }
  }
  ir::DefinedBytes sparse;
  sparse.Define({INT64_MIN, -16});
  sparse.Define({-8, INT64_MAX});
  if (sparse.Covers({-17, -7})) return false;
  sparse.Define({-16, -8});
  return sparse.Covers({INT64_MIN, INT64_MAX}) && !sparse.Covers({0, 0});
}

bool CheckLanguage() {
  using E = analysis::LanguageEffect;
  using C = analysis::ExceptionalCompletion;
  using S = ir::Storage;
  analysis::SemanticEffects op{};
  if (analysis::ProjectEffects(op).Observable()) return false;
  for (unsigned bits = 0; bits <= UINT16_MAX; ++bits) {
    const auto mask = static_cast<E>(bits);
    for (bool early : {false, true}) {
      op.normal = early ? E::kNone : mask;
      op.before_throw = early ? mask : E::kNone;
      const auto effects = analysis::ProjectEffects(op);
      if (effects.Observable() != (bits != 0) ||
          effects.Normal().Observable() != (!early && bits) ||
          effects.BeforeAbrupt().Observable() != (early && bits) ||
          effects.normal.Observable() != (!early && bits) ||
          effects.before_abrupt.Observable() != (early && bits))
        return false;
    }
  }
  op.normal = E::kModuleRead | E::kLexicalWrite;
  op.before_throw = E::kUserCode;
  op.exceptional = C::kMayThrow;
  const auto effects = analysis::ProjectEffects(op);
  if (effects.Normal().memory.reads != S::kModule ||
      effects.Normal().memory.writes != S::kLexical ||
      !effects.BeforeAbrupt().calls || effects.Normal().calls ||
      effects.BeforeAbrupt().memory.writes != S::kAny || effects.FaultAt(0) ||
      effects.abrupt != ir::Completion::kMayThrow)
    return false;
  op.normal = op.before_throw = E::kNone;
  op.exceptional = C::kAlwaysThrow;
  return analysis::ProjectEffects(op).Observable() &&
         analysis::ProjectEffects(op).abrupt == ir::Completion::kAlwaysThrow;
}

bool CheckStructures() {
  using Layout = native::StructureLayout;
  if (ir::MemorySequence{UINT32_MAX, 2}.At(0)) return false;
  for (const auto layout : {Layout::kContiguous, Layout::kInterleaved,
                            Layout::kReplicate, Layout::kLane}) {
    for (unsigned bytes : {1u, 2u, 4u, 8u}) {
      for (unsigned count = 1; count <= 4; ++count) {
        native::Operation op{};
        op.op = native::Op::kLoad;
        op.bits = 128;
        op.memory.layout = layout;
        op.memory.bits = bytes * 8;
        op.register_count = count;
        const auto effects = native::ProjectEffects(op);
        const auto steps =
            count * ((layout == Layout::kLane || layout == Layout::kReplicate)
                         ? 1
                         : 16 / bytes);
        if (effects.Normal().memory.sequence.Bytes() != steps * bytes ||
            effects.FaultAt(steps))
          return false;
        for (unsigned i = 0; i < steps; ++i) {
          const auto step = effects.FaultAt(i);
          if (!step || step->offset != i * bytes || step->bytes != bytes)
            return false;
        }
      }
    }
  }
  return true;
}

// Compare the cheap summary against the separately materialized phases.
// A normal read and an interrupted write may refer to different requests.
bool CheckFootprint(const ir::EffectView<native::NativePhase>& view) {
  ir::EffectFootprint actual, detailed;
  actual.Include(view);
  detailed.Include(ir::Effects{view.Normal(), view.BeforeAbrupt(), view.abrupt});
  return actual.reads == detailed.reads && actual.writes == detailed.writes &&
         actual.language_throw == detailed.language_throw && actual.machine_fault == detailed.machine_fault &&
         actual.interrupted_read == detailed.interrupted_read &&
         actual.interrupted_write == detailed.interrupted_write;
}

bool CheckCompletion() {
  using native::Op;
  const native::Operation load{Op::kLoad}, store{Op::kStore};
  for (auto completion : {ir::Completion::kImpossible, ir::Completion::kMayThrow,
                          ir::Completion::kAlwaysThrow, ir::Completion::kMayFault,
                          ir::Completion::kAlwaysFault, ir::Completion::kUnknown}) {
    if (!CheckFootprint({{load, false}, {store, true}, completion}) ||
        !CheckFootprint({{store, false}, {load, true}, completion})) return false;
  }
  // Same opcode, different register bank, key use or link modifier.
  // None of these changes may reuse the previous completion.
  using C = ir::Completion;
  native::Operation dynamic{Op::kZip};
  const auto completes = [&](C expected) {
    return native::ProjectEffects(dynamic).abrupt == expected &&
           native::NativePhase::ProjectBoth(dynamic).abrupt == expected;
  };
  if (!completes(C::kUnknown)) return false;
  dynamic.data_view = native::RegisterView::kScalablePredicate;
  if (!completes(C::kMayFault)) return false;
  dynamic = native::Operation{Op::kPointerTransform};
  dynamic.pointer_action = native::PointerAction::kStripCode;
  if (!completes(C::kImpossible)) return false;
  dynamic.pointer_action = native::PointerAction::kSignCodeA;
  if (!completes(C::kMayFault)) return false;
  dynamic = native::Operation{Op::kReturn};
  if (!completes(C::kImpossible)) return false;
  dynamic.register_target = true;
  dynamic.pointer_action = native::PointerAction::kAuthenticateCodeA;
  if (!completes(C::kMayFault)) return false;
  dynamic = native::Operation{Op::kAdd};
  if (!completes(C::kImpossible)) return false;
  dynamic.link_modifier = native::LinkModifier::kStack;
  if (!completes(C::kMayFault)) return false;
  dynamic.link_modifier = native::LinkModifier::kNone;
  dynamic.element_bits = 8;
  if (!completes(C::kUnknown)) return false;
  // The native call-summary fast path relies on this implication. A
  // new non-faulting memory operation must update the proof walk too.
  for (int code = 0; code <= static_cast<int>(Op::kFloatNegatedMultiplySubtract); ++code) {
    const native::Operation candidate{static_cast<Op>(code)};
    const auto view = native::ProjectEffects(candidate);
    if (!CheckFootprint(view)) return false;
    const auto both = native::NativePhase::ProjectBoth(candidate);
    if (both.abrupt != view.abrupt) return false;
    for (bool early : {false, true}) {
      const auto expected = early ? view.BeforeAbrupt() : view.Normal();
      const auto& actual = early ? both.before_abrupt : both.normal;
      const auto& phase = early ? view.before_abrupt : view.normal;
      if (phase.Observable() != expected.Observable() ||
          actual.memory.reads != expected.memory.reads ||
          actual.memory.writes != expected.memory.writes || actual.other != expected.other ||
          actual.barrier != expected.barrier || actual.calls != expected.calls ||
          actual.prefetch != expected.prefetch ||
          actual.reads_execution_state != expected.reads_execution_state) return false;
    }
    if (view.abrupt == ir::Completion::kImpossible &&
        (view.Normal().memory.Accesses() || view.BeforeAbrupt().memory.Accesses()))
      return false;
  }
  native::Operation op{};
  for (auto hint : {Op::kPrefetch, Op::kRangePrefetch}) {
    op.op = hint;
    const auto effects = native::ProjectEffects(op);
    if (!effects.Observable() || !effects.Normal().prefetch ||
        effects.Normal().memory.Accesses() || effects.Normal().barrier ||
        effects.BeforeAbrupt().Observable() || effects.FaultAt(0) ||
        effects.abrupt != ir::Completion::kImpossible)
      return false;
  }
  for (auto access : {Op::kSystemReadPair, Op::kSystemWritePair, Op::kSystemInstruction,
                      Op::kSystemInstructionResult, Op::kSystemInstructionPair,
                      Op::kWriteProcessorState}) {
    op.op = access;
    const auto effects = native::ProjectEffects(op);
    const bool opaque = access != Op::kSystemReadPair && access != Op::kWriteProcessorState;
    if (effects.abrupt != ir::Completion::kMayFault || effects.normal.Calls() ||
        !effects.Normal().other || op.AccessesMemory() ||
        effects.BeforeAbrupt().other != opaque ||
        (effects.Normal().memory.reads == ir::Storage::kAny) != opaque ||
        (effects.BeforeAbrupt().memory.writes == ir::Storage::kAny) != opaque) return false;
  }
  for (auto service : {Op::kSupervisorCall, Op::kHypervisorCall, Op::kMonitorCall,
                       Op::kDebugHalt}) {
    op.op = service;
    const auto effects = native::ProjectEffects(op);
    if (effects.abrupt != ir::Completion::kMayFault || effects.normal.Calls() ||
        !effects.Normal().other || !effects.BeforeAbrupt().other ||
        effects.Normal().memory.reads != ir::Storage::kAny ||
        effects.BeforeAbrupt().memory.writes != ir::Storage::kAny) return false;
  }
  op.op = Op::kDebugChangeState;
  if (native::ProjectEffects(op).abrupt != ir::Completion::kAlwaysFault) return false;
  op.op = Op::kFeatureCheck;
  if (!native::ProjectEffects(op).Normal().other || op.PreservesRegisterFile()) return false;
  for (auto control : {Op::kWaitEvent, Op::kWaitInterrupt, Op::kWaitEventTimed,
                       Op::kWaitInterruptTimed, Op::kBranchTargetIdentification,
                       Op::kExceptionReturn, Op::kDebugRestore}) {
    op.op = control;
    const auto effects = native::ProjectEffects(op);
    const bool trap = control == Op::kDebugRestore;
    const bool terminal = trap || control == Op::kExceptionReturn;
    if ((native::LocalPath(control) == ir::NormalPath::kTerminal) != terminal ||
        effects.abrupt != (trap ? ir::Completion::kAlwaysFault : ir::Completion::kMayFault) ||
        !effects.Observable() || (!trap && !effects.Normal().other) ||
        effects.BeforeAbrupt().other || op.AccessesMemory())
      return false;
  }
  for (auto hint : {Op::kClearBranchHistory, Op::kSharedUpdateHint,
                    Op::kStorePriorityHint, Op::kStoreSharedHint}) {
    op.op = hint;
    const auto effects = native::ProjectEffects(op);
    if (!effects.Normal().other || effects.abrupt != ir::Completion::kImpossible ||
        !op.PreservesRegisterFile()) return false;
  }
  for (auto barrier : {Op::kDataSyncBarrierNonXS, Op::kGuardedStackBarrier,
                       Op::kProfileSyncBarrier, Op::kTraceSyncBarrier, Op::kErrorSyncBarrier}) {
    op.op = barrier;
    const auto effects = native::ProjectEffects(op);
    if (!effects.Normal().barrier || effects.BeforeAbrupt().barrier ||
        !op.PreservesRegisterFile() || op.AccessesMemory()) return false;
  }
  for (auto hint : {Op::kYieldHint, Op::kSendEvent, Op::kSendLocalEvent}) {
    op.op = hint;
    const auto effects = native::ProjectEffects(op);
    if (!effects.Observable() || !effects.Normal().other ||
        effects.BeforeAbrupt().other || effects.Normal().barrier ||
        op.AccessesMemory() || effects.abrupt != ir::Completion::kImpossible)
      return false;
  }
  for (auto hint : {Op::kConsumptionOfSpeculativeDataBarrier,
                    Op::kDataGatheringHint}) {
    op.op = hint;
    const auto effects = native::ProjectEffects(op);
    if (!effects.Observable() || !effects.Normal().barrier ||
        effects.BeforeAbrupt().barrier || op.AccessesMemory() ||
        effects.abrupt != ir::Completion::kImpossible)
      return false;
  }
  op.op = Op::kAdd;
  op.bits = 64;
  if (native::ProjectEffects(op).abrupt != ir::Completion::kImpossible)
    return false;
  op.flags = true;
  if (!native::ProjectEffects(op).Observable()) return false;
  for (auto flag : {Op::kInvertCarry, Op::kRotateFlags, Op::kEvaluateFlags,
                    Op::kFromExternalFlags, Op::kToExternalFlags}) {
    op.op = flag;
    const auto effects = native::ProjectEffects(op);
    if (effects.abrupt != ir::Completion::kImpossible || !effects.Normal().other ||
        effects.BeforeAbrupt().other || effects.Normal().memory.Accesses())
      return false;
  }
  op.op = Op::kAdd;
  op.flags = false;
  op.element_bits = 32;
  if (native::ProjectEffects(op).abrupt != ir::Completion::kUnknown)
    return false;
  op.element_bits = 0;
  for (auto control : {Op::kBranch, Op::kConditional, Op::kReturn}) {
    op.op = control;
    auto projection = native::ProjectEffects(op);
    if (projection.abrupt != ir::Completion::kImpossible ||
        !projection.Observable())
      return false;
  }
  for (auto unknown : {Op::kFloatAdd, Op::kCall, Op::kTailCall}) {
    op.op = unknown;
    if (native::ProjectEffects(op).abrupt != ir::Completion::kUnknown)
      return false;
  }
  return true;
}

bool CheckStackSnapshots() {
  ir::MemoryEffect write{};
  write.writes = ir::Storage::kStack;
  write.sequence = {1, 8};
  native::StackDefinitions entry;
  entry.Enable();
  entry.Commit(0, -16, true, -16, -8, write);
  auto arm = entry;
  arm.Commit(-16, -16, true, -8, 0, write);
  if (entry.CanRead(-16, -16, 0) || !arm.CanRead(-16, -16, 0)) return false;
  auto saved = arm;
  const auto delta = arm.Join(entry);
  if (!delta.changed || !delta.failure.empty() || arm.CanRead(-16, -16, 0) ||
      !saved.CanRead(-16, -16, 0) || arm.Join(entry).changed)
    return false;
  write.conditional = true;
  arm.Commit(-16, -16, true, -8, 0, write);
  write.conditional = false;
  write.atomic_update = true;
  arm.Commit(-16, -16, true, -8, 0, write);
  if (arm.CanRead(-16, -8, 0)) return false;
  saved.Commit(-16, 0, false, 0, 0, {});
  saved.Commit(0, -16, false, 0, 0, {});
  native::StackDefinitions disabled;
  return !saved.CanRead(-16, -16, -8) && arm.CanRead(-16, -16, -8) &&
         !disabled.CanRead(-16, -16, -8) && !disabled.Join(entry).failure.empty();
}

bool CheckNative() {
  using native::Op;
  for (const auto kind : {Op::kReturn, Op::kBranch, Op::kLandingIs,
                          Op::kZero, Op::kNonzero, Op::kBitClear, Op::kBitSet,
                          Op::kConditional, Op::kCompareBranch}) {
    native::Operation control{};
    control.op = kind;
    const auto effect = native::ProjectEffects(control);
    if (effect.abrupt != ir::Completion::kImpossible ||
        !effect.Normal().other || effect.BeforeAbrupt().other)
      return false;
  }
  for (const auto kind : {Op::kResume, Op::kTailCall}) {
    native::Operation escape{};
    escape.op = kind;
    if (native::LocalPath(kind) != ir::NormalPath::kTerminal ||
        native::ProjectEffects(escape).abrupt == ir::Completion::kImpossible)
      return false;
  }
  native::Operation op{};
  op.op = Op::kStore;
  op.memory.bits = 64;
  op.memory.stack = true;
  op.memory.pair = true;
  op.memory.order = native::MemoryOrder::kRelease;
  op.memory.exclusive = true;
  const auto effects = native::ProjectEffects(op);
  const auto snapshot = native::NativePhase::ProjectBoth(op);
  if (!CheckFootprint(effects)) return false;
  for (const auto& phase : {snapshot.normal, snapshot.before_abrupt}) {
    const auto& m = phase.memory;
    if (m.Reads() || m.writes != ir::Storage::kStack || !m.exclusive || !m.conditional ||
        m.order != ir::Ordering::kRelease || m.sequence.Bytes() != 16) return false;
  }
  const auto& store = effects.Normal().memory;
  if (store.Reads() || store.writes != ir::Storage::kStack ||
      !store.exclusive || !store.conditional || store.sequence.Bytes() != 16 ||
      store.order != ir::Ordering::kRelease ||
      effects.abrupt != ir::Completion::kMayFault ||
      !effects.BeforeAbrupt().memory.Writes())
    return false;
  const auto single = effects.FaultAt(0);
  if (!single || single->offset || single->bytes != 16 || effects.FaultAt(1))
    return false;
  op.memory.exclusive = false;
  const auto pair = native::ProjectEffects(op);
  // The borrowed view follows the operation, the paired projection is a snapshot.
  if (effects.Normal().memory.exclusive || !snapshot.normal.memory.exclusive ||
      !snapshot.before_abrupt.memory.exclusive) return false;
  for (unsigned i = 0; i < 2; ++i) {
    const auto step = pair.FaultAt(i);
    if (!step || step->offset != i * 8 || step->bytes != 8) return false;
  }
  if (pair.FaultAt(2)) return false;
  if (ir::ProjectOrderedFaults(pair)) return false;  // Release is not plain.
  {
    auto scalar = op;
    scalar.memory.pair = false;
    scalar.memory.exclusive = true;
    const auto access = native::ProjectEffects(scalar);
    const ir::TransferProtocol release{ir::Ordering::kRelease, true};
    if (ir::ProjectOrderedFaults(access) || ir::ProjectOrderedFaults(pair, release) ||
        !ir::ProjectOrderedFaults(access, release)) return false;
    ir::Effects changed{access.Normal(), access.BeforeAbrupt(), access.abrupt};
    changed.before_abrupt.memory.conditional = false;
    if (ir::ProjectOrderedFaults(changed, release)) return false;
    changed.before_abrupt = access.BeforeAbrupt();
    changed.normal.memory.exclusive = false;
    if (ir::ProjectOrderedFaults(changed, release)) return false;
    changed.normal = access.Normal();
    changed.before_abrupt.memory.order = ir::Ordering::kPlain;
    if (ir::ProjectOrderedFaults(changed, release)) return false;
    scalar.op = Op::kLoad;
    if (ir::ProjectOrderedFaults(access, release)) return false;
    scalar.memory.order = ir::Ordering::kAcquire;
    if (!ir::ProjectOrderedFaults(access, {ir::Ordering::kAcquire, true}) ||
        ir::ProjectOrderedFaults(access, {ir::Ordering::kAcquire, false})) return false;
  }
  {
    auto plain = op;
    plain.memory.order = native::MemoryOrder::kPlain;
    const auto writes = ir::ProjectOrderedFaults(native::ProjectEffects(plain));
    if (!writes || writes->CommittedBytes(0) != 0 || writes->CommittedBytes(1) != 8 ||
        writes->CommittedBytes(2)) return false;
    plain.op = native::Op::kLoad;
    const auto load = native::ProjectEffects(plain);
    const auto reads = ir::ProjectOrderedFaults(load);
    if (!reads || reads->CommittedBytes(1) != 0 || reads->store) return false;
    ir::Effects mismatch{load.Normal(), load.BeforeAbrupt(), load.abrupt};
    mismatch.before_abrupt.memory.sequence = {1, 16};
    if (ir::ProjectOrderedFaults(mismatch)) return false;
    mismatch.before_abrupt = load.BeforeAbrupt();
    mismatch.normal.memory.conditional = true;
    if (ir::ProjectOrderedFaults(mismatch)) return false;
    mismatch.normal = load.Normal();
    mismatch.abrupt = ir::Completion::kMayThrow;
    if (ir::ProjectOrderedFaults(mismatch)) return false;
  }
  op.memory.combined_pair = true;
  op.displacement = -16;
  const auto combined = native::ProjectEffects(op);
  if (!combined.FaultAt(0) || combined.FaultAt(0)->bytes != 16 ||
      combined.FaultAt(1) || !combined.Normal().memory.highest_address_first ||
      !combined.BeforeAbrupt().memory.highest_address_first ||
      combined.Normal().memory.atomic_update)
    return false;
  op.displacement = 0;
  if (op.DirectMemory().highest_address_first) return false;
  op.memory.combined_pair = false;
  op.op = Op::kAtomic;
  op.memory.exclusive = false;
  op.memory.action = native::AtomicAction::kCompareExchange;
  const auto update = op.DirectMemory();
  const auto atomic = native::ProjectEffects(op).FaultAt(0);
  if (!atomic || atomic->bytes != 16 || native::ProjectEffects(op).FaultAt(1))
    return false;
  if (!update.Reads() || !update.Writes() || !update.atomic_update ||
      !update.conditional || op.ConditionalStore())
    return false;
  const ir::TransferProtocol modify{ir::Ordering::kAcquireRelease, false, true};
  auto scalar_update = op;
  scalar_update.memory.pair = false;
  scalar_update.memory.order = modify.order;
  if (ir::ProjectOrderedFaults(native::ProjectEffects(scalar_update), modify)) return false;
  const ir::TransferProtocol compare{modify.order, false, true, false, true};
  const auto conditional = native::NativePhase::ProjectBoth(scalar_update);
  const auto compare_faults = ir::ProjectOrderedFaults(conditional, compare);
  if (!compare_faults || compare_faults->CommittedBytes(0) != 0 || compare_faults->CommittedBytes(1) ||
      ir::ProjectOrderedFaults(conditional, {modify.order, true, true, false, true}) ||
      ir::ProjectOrderedFaults(conditional, {modify.order, false, false, false, true})) return false;
  for (bool normal : {false, true}) {
    ir::Effects changed{conditional.Normal(), conditional.BeforeAbrupt(), conditional.abrupt};
    (normal ? changed.normal : changed.before_abrupt).memory.conditional = false;
    if (ir::ProjectOrderedFaults(changed, compare) || ir::ProjectOrderedFaults(changed, modify)) return false;
  }
  scalar_update.memory.action = native::AtomicAction::kExchange;
  const auto view = native::ProjectEffects(scalar_update);
  if (ir::ProjectOrderedFaults(view, compare)) return false;
  if (!CheckFootprint(view) ||
      !ir::ProjectOrderedFaults(native::NativePhase::ProjectBoth(scalar_update), modify)) return false;
  const auto ordered = ir::ProjectOrderedFaults(view, modify);
  if (!ordered || ordered->CommittedBytes(0) != 0 || ordered->CommittedBytes(1) ||
      ir::ProjectOrderedFaults(view) || ir::ProjectOrderedFaults(view, {modify.order, false}) ||
      ir::ProjectOrderedFaults(view, {modify.order, true, true}) ||
      ir::ProjectOrderedFaults(view, {ir::Ordering::kRelease, false, true})) return false;
  for (bool normal : {false, true}) {
    ir::Effects changed{view.Normal(), view.BeforeAbrupt(), view.abrupt};
    auto& m = normal ? changed.normal.memory : changed.before_abrupt.memory;
    const auto original = m;
    m.reads = ir::Storage::kNone;
    if (ir::ProjectOrderedFaults(changed, modify)) return false;
    m = original;
    m.conditional = true;
    if (ir::ProjectOrderedFaults(changed, modify)) return false;
    m = original;
    m.sequence.count = 2;
    if (ir::ProjectOrderedFaults(changed, modify)) return false;
    m = original;
    m.atomic_update = false;
    if (ir::ProjectOrderedFaults(changed, modify)) return false;
  }
  op.memory.action = native::AtomicAction::kAdd;
  if (op.DirectMemory().conditional) return false;
  op.op = Op::kCall;
  const auto call = native::ProjectEffects(op);
  if (op.AccessesMemory() || call.FaultAt(0) || !call.Normal().calls ||
      call.Normal().memory.writes != ir::Storage::kAny ||
      !call.BeforeAbrupt().calls || call.Normal().memory.sequence.Bytes())
    return false;
  for (auto barrier : {Op::kDataMemoryBarrier, Op::kDataSyncBarrier,
                       Op::kInstructionSyncBarrier, Op::kSpeculationBarrier,
                       Op::kClearExclusive}) {
    op.op = barrier;
    const auto effects = native::ProjectEffects(op);
    if (!effects.Normal().barrier || effects.BeforeAbrupt().barrier ||
        op.AccessesMemory() || !op.PreservesRegisterFile())
      return false;
  }
  op.op = Op::kNop;
  return !native::ProjectEffects(op).Observable() && ir::Effects{}.Observable();
}
constexpr bool CheckRuntimeMemorySequence() {
  const auto masked = ir::MemorySequence::Predicated(2);
  const auto last = masked.ActiveLane(7, 8, true);
  if (!last || last->offset != 14 || last->bytes != 2 || masked.ActiveLane(0, 8, false) ||
      masked.ActiveLane(8, 8, true) || masked.ActiveLane(1, UINT32_MAX, true) ||
      masked.BindCount(8) || masked.At(0) || masked.Bytes() ||
      ir::MemorySequence::Runtime(2).ActiveLane(0, 8, true)) return false;
  // A step width alone is not a byte extent or a valid fault ordinal.
  const auto variable = ir::MemorySequence::Runtime(4);
  if (variable.Bytes() || variable.At(0) || variable.BindCount(0) ||
      variable.BindCount(std::numeric_limits<unsigned>::max()) ||
      ir::MemorySequence{3, 4}.BindCount(3))
    return false;
  const auto bound = variable.BindCount(3);
  if (!bound || bound->Bytes() != 12 || bound->At(3) || variable.Bytes()) return false;
  for (unsigned ordinal = 0; ordinal < 3; ++ordinal) {
    const auto step = bound->At(ordinal);
    if (!step || step->offset != ordinal * 4 || step->bytes != 4) return false;
  }
  return true;
}
static_assert(CheckRuntimeMemorySequence());

}  // namespace
int main() {
  if (!CheckLanguage()) return 1;
  if (!CheckNative()) return 2;
  if (!CheckStructures()) return 3;
  if (!CheckCompletion()) return 4;
  if (!CheckDefinedBytes()) return 5;
  if (!CheckStackSnapshots()) return 6;
  return 0;
}

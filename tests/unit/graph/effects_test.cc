// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/operation_effects.h"
#include "abcd/ir/memory_range.h"
#include "abcd/native/operation.h"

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

bool CheckCompletion() {
  using native::Op;
  native::Operation op{};
  op.op = Op::kAdd;
  op.bits = 64;
  if (native::ProjectEffects(op).abrupt != ir::Completion::kImpossible)
    return false;
  op.flags = true;
  if (!native::ProjectEffects(op).Observable()) return false;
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

bool CheckNative() {
  using native::Op;
  native::Operation op{};
  op.op = Op::kStore;
  op.memory.bits = 64;
  op.memory.stack = true;
  op.memory.pair = true;
  op.memory.order = native::MemoryOrder::kRelease;
  op.memory.exclusive = true;
  const auto effects = native::ProjectEffects(op);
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
  for (unsigned i = 0; i < 2; ++i) {
    const auto step = pair.FaultAt(i);
    if (!step || step->offset != i * 8 || step->bytes != 8) return false;
  }
  if (pair.FaultAt(2)) return false;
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
  op.memory.action = native::AtomicAction::kAdd;
  if (op.DirectMemory().conditional) return false;
  op.op = Op::kCall;
  const auto call = native::ProjectEffects(op);
  if (op.AccessesMemory() || call.FaultAt(0) || !call.Normal().calls ||
      call.Normal().memory.writes != ir::Storage::kAny ||
      !call.BeforeAbrupt().calls || call.Normal().memory.sequence.Bytes())
    return false;
  op.op = Op::kDataMemoryBarrier;
  if (!native::ProjectEffects(op).Normal().barrier || op.AccessesMemory())
    return false;
  op.op = Op::kNop;
  return !native::ProjectEffects(op).Observable() && ir::Effects{}.Observable();
}
}  // namespace
int main() {
  if (!CheckLanguage()) return 1;
  if (!CheckNative()) return 2;
  if (!CheckStructures()) return 3;
  if (!CheckCompletion()) return 4;
  return 0;
}

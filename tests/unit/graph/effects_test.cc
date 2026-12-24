// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/operation_effects.h"
#include "abcd/native/operation.h"

namespace {
using namespace abcd;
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
      effects.BeforeAbrupt().memory.writes != S::kAny ||
      effects.abrupt != ir::Completion::kMayThrow)
    return false;
  op.normal = op.before_throw = E::kNone;
  op.exceptional = C::kAlwaysThrow;
  return analysis::ProjectEffects(op).Observable() &&
         analysis::ProjectEffects(op).abrupt == ir::Completion::kAlwaysThrow;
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
      !store.exclusive || !store.conditional || store.bytes != 16 ||
      store.order != ir::Ordering::kRelease ||
      effects.abrupt != ir::Completion::kMayFault ||
      !effects.BeforeAbrupt().memory.Writes())
    return false;
  op.op = Op::kAtomic;
  op.memory.exclusive = false;
  op.memory.action = native::AtomicAction::kCompareExchange;
  const auto update = op.DirectMemory();
  if (!update.Reads() || !update.Writes() || !update.atomic_update ||
      !update.conditional || op.ConditionalStore())
    return false;
  op.memory.action = native::AtomicAction::kAdd;
  if (op.DirectMemory().conditional) return false;
  op.op = Op::kCall;
  const auto call = native::ProjectEffects(op);
  if (op.AccessesMemory() || !call.Normal().calls ||
      call.Normal().memory.writes != ir::Storage::kAny ||
      !call.BeforeAbrupt().calls || call.Normal().memory.bytes)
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
  return 0;
}

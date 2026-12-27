// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/analysis/semantic_ir.h"
#include "abcd/ir/completion_paths.h"

namespace abcd::analysis {
constexpr ir::EffectPhase ProjectPhase(LanguageEffect flags) {
  using E = LanguageEffect;
  using S = ir::Storage;
  ir::EffectPhase phase{};
  if (flags == E::kNone) return phase;
  const auto has = [&](E mask) {
    return (static_cast<unsigned>(flags) & static_cast<unsigned>(mask)) != 0;
  };
  auto& memory = phase.memory;
  const auto add = [&](E read, E write, S storage) {
    if (has(read)) memory.reads = memory.reads | storage;
    if (has(write)) memory.writes = memory.writes | storage;
  };
  add(E::kHeapRead, E::kHeapWrite | E::kAllocation, S::kHeap);
  add(E::kModuleRead, E::kModuleWrite, S::kModule);
  add(E::kGlobalAccess, E::kGlobalAccess, S::kGlobal);
  add(E::kLexicalRead, E::kLexicalWrite, S::kLexical);
  add(E::kEnvironmentRead, E::kEnvironmentWrite, S::kEnvironment);
  add(E::kArgumentsRead, E::kNone, S::kArguments);
  phase.calls = has(E::kUserCode);
  phase.barrier =
      has(E::kSuspension | E::kDebugger | E::kConcurrentNotification);
  if (phase.calls || phase.barrier) memory.reads = memory.writes = S::kAny;
  phase.other = has(E::kGuard | E::kAllocation) || !memory.Accesses();
  return phase;
}

// Most passes only ask if a statement is observable. Keep that query
// on the original bits and expand memory spaces only for a detailed read.
struct LanguagePhase {
  LanguageEffect flags;
  constexpr bool Observable() const { return flags != LanguageEffect::kNone; }
  constexpr ir::EffectPhase Describe() const { return ProjectPhase(flags); }
};

constexpr ir::Completion ProjectCompletion(ExceptionalCompletion exceptional) {
  switch (exceptional) {
    case ExceptionalCompletion::kImpossible:
      return ir::Completion::kImpossible;
    case ExceptionalCompletion::kMayThrow:
      return ir::Completion::kMayThrow;
    case ExceptionalCompletion::kAlwaysThrow:
      return ir::Completion::kAlwaysThrow;
  }
  return ir::Completion::kUnknown;
}

// Both lifted instructions and rewritten value operations own the same
// three fields. Never infer the abrupt path from the normal one.
constexpr ir::EffectView<LanguagePhase> ProjectEffects(const auto& op) {
  return {{op.normal}, {op.before_throw}, ProjectCompletion(op.exceptional)};
}
}  // namespace abcd::analysis

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_LEXICAL_H_
#define ABCD_ANALYSIS_LEXICAL_H_

#include "abcd/abc/pool_reference.h"
#include "abcd/analysis/scalar.h"

namespace abcd::analysis {
struct LexicalDepth {
  std::uint16_t value = 0;
  bool operator==(const LexicalDepth&) const = default;
};
struct LexicalSlot {
  std::uint16_t value = 0;
  bool operator==(const LexicalSlot&) const = default;
};
struct LexicalAddress {
  LexicalDepth depth;
  LexicalSlot slot;
};
struct LexicalLoad {
  LexicalAddress address;
};
struct LexicalStore {
  LexicalAddress address;
  ScalarSlot value;
};
struct PushEnvironment {
  std::uint16_t slots = 0;
  std::optional<abc::PoolIndex> scope;
};
struct PopEnvironment {};
struct CurrentEnvironment {};
// Sendable slots belong to SourceTextModule::SendableEnv. The frame's
// ordinary lexical environment can have a different depth and the same slot.
struct SendableAddress {
  LexicalDepth depth;
  LexicalSlot slot;
  bool operator==(const SendableAddress&) const = default;
};
struct PushSendableEnvironment {
  std::uint16_t slots;
  bool operator==(const PushSendableEnvironment&) const = default;
};
struct SendableLoad {
  SendableAddress address;
  bool operator==(const SendableLoad&) const = default;
};
struct SendableStore {
  SendableAddress address;
  bool operator==(const SendableStore&) const = default;
};
// Traverses ordinary frame parents to an SFunctionEnv and reads its
// constructor. This does not look up a module slot or read frame.function.
struct SendableClassLoad {
  LexicalDepth depth;
  bool operator==(const SendableClassLoad&) const = default;
};
enum class LexicalError {
  kUnsupportedOpcode,
  kMalformedInstruction,
  kRegisterRange
};
using LexicalResult =
    std::variant<LexicalLoad, LexicalStore, PushEnvironment, PopEnvironment,
                 CurrentEnvironment, PushSendableEnvironment, SendableLoad,
                 SendableStore, SendableClassLoad, LexicalError>;

// Requires DecodeInstruction output. Load writes acc; store preserves acc;
// push installs a new child env AND writes its internal identity to acc; pop
// installs the parent without changing acc; CurrentEnvironment writes env to
// acc. New slots contain Hole, not undefined. Loading a slot does not itself
// imply a JS TDZ check. Depth zero selects current env, not its parent.
// No allocation/traversal. Scope is a regional literal-array slot. Environment
// bounds, captures, sentinel flow and source variable binding remain separate.
// Sendable allocation installs a module environment only on success, and
// writes its internal identity to acc in both pinned interpreters.
[[nodiscard]] LexicalResult LiftLexicalInstruction(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_LEXICAL_H_

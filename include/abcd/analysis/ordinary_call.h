// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ORDINARY_CALL_H_
#define ABCD_ANALYSIS_ORDINARY_CALL_H_

#include <array>
#include <optional>

#include "abcd/abc/register_access.h"
#include "abcd/analysis/scalar.h"

namespace abcd::analysis {
inline constexpr std::size_t kFixedCallArguments = 3;
enum class CallArgumentForm : std::uint8_t { kRegisters, kApplyArray };
struct CallRegisters {
  std::array<abc::RegisterId, kFixedCallArguments> values{};
  std::uint8_t count = 0;
};
struct CallRange {
  abc::RegisterId first;
  std::uint16_t count = 0;
};
enum class RangeCallSemantics : std::uint8_t { kCommon, kIsaLayout };
struct OrdinaryCall {
  std::variant<CallRegisters, CallRange> arguments;
  RangeCallSemantics range_semantics = RangeCallSemantics::kCommon;
  // Current forms read the callee from acc; DEPRECATED_CALL* from a register.
  ScalarSlot callee = Accumulator{};
  [[nodiscard]] std::uint32_t Count() const;
  [[nodiscard]] std::optional<abc::RegisterId> At(std::uint32_t position) const;
};
enum class CallError {
  kUnsupportedOpcode,
  kMalformedInstruction,
  kRegisterRange
};

// CALLARG0/1/2/3 and narrow CALLRANGE: acc callee, undefined
// receiver/new.target, register arguments, result replaces acc on success only.
// No .call property access or iterator is implied. DEPRECATED_CALLARG0..3 and
// DEPRECATED_CALLRANGE read the callee from their first register and the
// arguments after it (interpreter-inl.cpp DEPRECATED_CALL_INITIALIZE/PUSH_ARGS). Wide range retains the
// ISA/C++/AOT layout as a separate semantic predicate because the pinned asm
// stub reads the wrong start byte. O(1) lift/access, fixed storage; zero count
// reads no register.
[[nodiscard]] std::variant<OrdinaryCall, CallError> LiftOrdinaryCall(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_ORDINARY_CALL_H_

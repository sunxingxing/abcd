// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_YIELD_REGION_H_
#define ABCD_ANALYSIS_YIELD_REGION_H_

#include <array>
#include <optional>
#include <variant>

#include "abcd/abc/method_body.h"
#include "abcd/abc/register_access.h"

namespace abcd::analysis {
// An inline RETURN-only corridor remains in the common value/control graph.
// Its preserving payload is private; cleanup reads cannot use VM resume writes.
struct YieldReturnRoute {
  abc::CodeOffset branch, cleanup, payload;
  // Absent when every reachable cleanup exit overrides pending RETURN.
  std::optional<abc::CodeOffset> completion;
  bool operator==(const YieldReturnRoute&) const = default;
};
struct YieldPrivateRegisterRange {
  abc::RegisterId first;
  std::uint32_t count;
  bool operator==(const YieldPrivateRegisterRange&) const = default;
};
// Roles may share a physical register across phases. A range would also
// claim unrelated live slots. The array contains the exact observed role
// locations in the checked entry, resume and return-settlement paths.
enum class AsyncYieldRole : std::size_t {
  kValueResult, kValueMode, kValue, kValueDone, kResumeResult, kResumeMode,
  kReturnResult, kReturnMode, kReturnValue, kReturnDone, kCount
};
using AsyncYieldRegisters = std::array<abc::RegisterId, static_cast<std::size_t>(AsyncYieldRole::kCount)>;
// These delegates use original SSA to verify that removed definitions
// cannot be observed in normal continuations or user handlers.
struct DelegateErasedDefinitions {
  bool operator==(const DelegateErasedDefinitions&) const = default;
};
using YieldPrivateRegisters = std::variant<YieldPrivateRegisterRange, AsyncYieldRegisters, DelegateErasedDefinitions>;
enum class YieldForm : std::uint8_t { kDirect, kDelegate };
enum class YieldExecution : std::uint8_t { kSynchronous, kAsynchronous };
struct YieldAwaitRejections {
  abc::CodeOffset value, returned;
  bool operator==(const YieldAwaitRejections&) const = default;
};
// Original OH7 direct/delegated synchronous or direct async yield protocol.
// Delegate create names GetIterator, value its private iterator register; the
// native delegation operand is the incoming accumulator at that instruction.
// NEXT commits the resumed value; THROW and RETURN leave the native yield.
// Async direct create names its outbound await anchor and reads the incoming
// accumulator. Both implicit waits belong to native yield, not AwaitExpr.
struct YieldRegion {
  abc::CodeOffset create, suspend, resume, result_store, mode, mode_store, continuation;
  abc::RegisterId state, value, result, resume_mode;
  abc::CodeOffset branch, reject;
  std::optional<YieldReturnRoute> return_route;
  YieldForm form = YieldForm::kDirect;
  std::optional<YieldPrivateRegisters> private_registers;
  YieldExecution execution = YieldExecution::kSynchronous;
  // Native async yield owns both implicit waits, in addition to THROW.
  std::optional<YieldAwaitRejections> awaited_rejections;
  // Original acquisition of the surrounding iterator whose closed RETURN
  // paths were absorbed. Source must prove this exact activation owns yield*.
  std::optional<abc::CodeOffset> return_iterator;
  bool operator==(const YieldRegion&) const = default;
};
struct YieldSite {
  abc::CodeOffset pc;
  std::optional<abc::CodeOffset> mode_pc;
  YieldRegion origin;
  // Working coordinate of a copy of the successful RETURN test at cleanup entry.
  std::optional<abc::CodeOffset> return_test_capture;
};
}  // namespace abcd::analysis
#endif

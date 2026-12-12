// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_ASYNC_YIELD_H_
#define ABCD_SOURCE_GENERATOR_ASYNC_YIELD_H_
#include "abcd/abc/frame_layout.h"
#include "abcd/analysis/await_region.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/yield_region.h"
#include "abcd/source/function_emit_error.h"

namespace abcd::source {
struct ResumeModeTest {
  std::size_t begin, compare, branch;
  std::optional<std::size_t> value_proof;
};
// Follow the existing scalar comparison and require its predicate to consume
// the saved resume mode. A transported integer still requires an SSA proof.
[[nodiscard]] ResumeModeTest ReadResumeModeTest(const abc::MethodBody&, std::size_t begin,
    abc::RegisterId result, abc::RegisterId mode, const abc::FrameLayout&,
    analysis::CoroutineResumeMode, std::span<const abc::CodeOffset> redundant = {},
    std::optional<abc::RegisterId> preserved_state = {});

// Exact OH7 AsyncGeneratorFunctionBuilder::Yield.
// Fold both intrinsic awaits into one native yield; emitting a source await
// here changes scheduling. Ordinary source awaits remain separate certificates.
struct AsyncYieldChecks {
  std::array<ResumeModeTest, 2> modes;
  std::array<std::size_t, 2> preparation;
  bool retains_return_test = false;
};
struct AsyncYieldReturnCorridor {
  std::size_t test, branch, first, settlement, completion;
  abc::RegisterId awaited_payload;
  abc::CodeOffset awaited_mode_store;
  abc::DecodedInstruction load_pending;
};
struct AsyncGeneratorYield {
  analysis::YieldRegion origin;
  std::size_t begin, end;
  std::optional<AsyncYieldChecks> checks;
  std::optional<std::size_t> next_transfer;
  std::optional<AsyncYieldReturnCorridor> cleanup;
};
// An await continuation capable of settling a native yield. A marked
// settlement must be proved as part of the yield and never emitted as await.
[[nodiscard]] std::variant<std::monostate, AsyncGeneratorYield, FunctionEmitError>
ReadAsyncGeneratorYield(const abc::MethodBody&, std::size_t begin, abc::RegisterId state,
    const abc::FrameLayout&, const analysis::AwaitRegion& value,
    const analysis::AwaitRegion& returned, std::span<const abc::CodeOffset> redundant);
}
#endif

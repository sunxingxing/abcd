// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_AWAIT_REGION_H_
#define ABCD_ANALYSIS_AWAIT_REGION_H_

#include <cstddef>
#include <array>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "abcd/abc/method_body.h"
#include "abcd/abc/register_access.h"

namespace abcd::analysis {
// Exact instruction sequence admitted by await_region.cc's AwaitStep schema,
// including the retained continuation load. Not a byte width or opcode value.
inline constexpr std::size_t kAwaitProtocolInstructions = 14;
struct AwaitRegion {
  bool operator==(const AwaitRegion&) const = default;
  abc::CodeOffset await;
  abc::CodeOffset suspend;
  abc::CodeOffset resume;
  abc::CodeOffset result_store;
  abc::CodeOffset mode;
  abc::CodeOffset mode_store;
  abc::CodeOffset branch;
  abc::CodeOffset reject;
  abc::CodeOffset continuation;
  abc::RegisterId state;
  abc::RegisterId result;
  abc::RegisterId resume_mode;
  std::optional<std::array<abc::CodeOffset, kAwaitProtocolInstructions>> instructions;
};
// A callable owner supplies this only after proving its async completion
// wrapper and private state, then maps await and mode PCs to the normalized
// body. Normal native-await continuation has exact NEXT mode; rejection exits
// before that mode definition. Neither site consumes the private VM state.
struct AwaitSite {
  abc::CodeOffset pc;
  AwaitRegion origin;
  abc::CodeOffset mode_pc;
};
enum class AwaitRegionError {
  kUnsupportedProfile,
  kUnsupportedShape,
  kInteriorEntry,
  kExceptionBoundary,
  kResourceLimit
};
struct AwaitRegionFailure {
  AwaitRegionError kind;
  std::optional<abc::CodeOffset> pc;
};
using AwaitRegions = std::variant<std::vector<AwaitRegion>, AwaitRegionFailure>;

// A resume dispatch and its original normal destination. An edit may keep
// an adjacent rethrow in place. Out-of-line rejections are copied from the
// proved load and throw before the normal continuation bridge.
struct AwaitBranchEdit {
  std::size_t branch;
  std::optional<std::size_t> insert_after;
  std::size_t reject;
  std::optional<std::size_t> rejection_load;
  abc::CodeOffset continuation;
  std::optional<std::size_t> equality_compare;
  // Exact result of the original comparison on the fulfilled edge when
  // normal execution can read it before overwriting the accumulator.
  std::optional<bool> fulfilled_comparison;
};
struct AwaitBranchLayout {
  std::vector<AwaitBranchEdit> edits;
  std::vector<std::uint8_t> removed;
};
[[nodiscard]] AwaitBranchLayout FindAwaitBranchLayout(
    const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size);

// Requires DecodeMethodBody output. Establishes local await/resume pairing,
// rejection rethrow and single entry, not ownership of the private async
// state, catch wrapper or temporary-register liveness. Those must be proved
// before replacing any instruction. Retain all PCs for eventual source spans.
// O(I + (B + T + H) log(A + 1)), O(A) storage within bytes.
[[nodiscard]] AwaitRegions FindAwaitRegions(const abc::MethodBody& body,
                                            abc::ProfileId profile,
                                            std::uint64_t frame_size);
// Generators can separately prove one terminal settlement and exclude
// instructions inside verified native delegation before finding source awaits.
[[nodiscard]] AwaitRegions FindAwaitRegions(const abc::MethodBody& body,
                                            abc::ProfileId profile,
                                            std::uint64_t frame_size,
                                            std::optional<abc::CodeOffset> terminal_settlement,
                                            std::span<const std::uint8_t> delegated = {});
// Validates a single-entry resume prefix followed by a retained dynamic
// equality test and rethrow. This does not prove that the comparator is
// THROW. The caller must retain the entire dispatch after mode_store and
// explicitly route both outcomes to it. Never use for native await folding.
[[nodiscard]] AwaitRegions FindExplicitResumes(const abc::MethodBody&, abc::ProfileId, std::uint64_t frame_size);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_AWAIT_REGION_H_

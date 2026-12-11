// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_NORMALIZE_H_
#define ABCD_SOURCE_ARRAY_PATTERN_NORMALIZE_H_

#include <variant>
#include <vector>

#include "abcd/abc/frame_layout.h"
#include "abcd/abc/method_body.h"
#include "abcd/analysis/semantic_ir.h"
#include "array_pattern_replay.h"
#include "generator_delegate.h"
#include "protocol_rebase.h"

namespace abcd::source {
struct NoArrayPatternFold {};
struct ArrayPatternBody {
  abc::MethodBody body;
  // Original PC of every kept instruction (parallel to body.instructions).
  std::vector<abc::CodeOffset> source_pcs;
  // Lifter certificates of the changed body, sorted by PC.
  std::vector<analysis::PatternSite> sites;
  // Ranges whose instruction meanings/removal are owned by pattern folding.
  // A surviving protocol certificate must not intersect these input ranges.
  std::vector<FoldRange> folds;
};
// Fold pinned es2panda array-pattern protocols with verified acquisition and
// the supported O0 step/close sequence (docs/design/source-recovery/array-patterns.md).
// Elements are holes or single register / STLEXVAR targets. The
// acquisition, each Step and the context end each keep one placeholder
// instruction certified as an ArrayPatternOperation; all other protocol
// instructions and their four kinds of try region are removed. A pattern is
// folded only if no branch or handler outside it enters its interior and no
// removed register write is live at the pattern's normal or exceptional
// exits. Step replay can certify a primitive default on the undefined route.
// Unmatched acquisitions, including defaults that run user code, stay intact.
// `pcs` maps the input body to original PCs (empty: identity).
// Checked replay shares one raw edge index for all candidates. Per candidate,
// liveness propagates at most one change per tracked register per edge.
// A demanded copy equality visits each reachable (instruction, slot pair)
// once and shares repeated requests at that entry. Both use bounded scratch.
[[nodiscard]] std::variant<NoArrayPatternFold, ArrayPatternBody, abc::MetadataError> NormalizeArrayPatterns(
    const abc::MethodBody& body, std::span<const abc::CodeOffset> pcs,
    const abc::FrameLayout& frame, const GeneratorNames& names, std::size_t bytes,
    std::optional<ArrayRestStoreGap>* store_gap = nullptr);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_ARRAY_PATTERN_NORMALIZE_H_

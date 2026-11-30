#ifndef ABCD_SOURCE_CLOSE_FRAME_SELECTION_H_
#define ABCD_SOURCE_CLOSE_FRAME_SELECTION_H_
#include "abcd/source/source_tree.h"

namespace abcd::source {
class FilePhasedFunction;
struct ExternalFamilyCapture;
class TreeCheckBudget;
struct TreeFlow;

struct CloseFrameRead {
  ExprId expression;
  CapturedSymbol storage;
  analysis::SpecialValue value;
};
// The method proof is conditional on no descendant writing these creator
// cells. Only the closed record may authorize the corresponding source reads.
struct CloseFrameSelection {
  std::vector<CloseFrameRead> reads;
  std::vector<StmtId> returns;
  std::size_t control_block_bytes = 0;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return sizeof(*this) + control_block_bytes + reads.capacity() * sizeof(CloseFrameRead) +
        returns.capacity() * sizeof(StmtId);
  }
};
[[nodiscard]] std::shared_ptr<const CloseFrameSelection> ProveCloseFrameSelection(
    const FilePhasedFunction&, const FunctionTree&, const TreeFlow&,
    const ExternalFamilyCapture&, std::optional<abc::CodeOffset>& entry_access, TreeCheckBudget&);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_CLOSE_FRAME_SELECTION_H_

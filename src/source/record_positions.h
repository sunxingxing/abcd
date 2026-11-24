#ifndef ABCD_SOURCE_RECORD_POSITIONS_H_
#define ABCD_SOURCE_RECORD_POSITIONS_H_

#include "abcd/source/printed_source.h"
#include "family_print.h"

namespace abcd::source {
struct RecordPositionOwner {
  const FunctionTree* tree;
  const OriginalFlow* original;
};
struct RecordPositions {
  std::vector<GeneratedSpan> entry;
  std::vector<MethodGeneratedSpan> methods;

  std::size_t Bytes() const {
    return entry.capacity() * sizeof(GeneratedSpan) +
        methods.capacity() * sizeof(MethodGeneratedSpan);
  }
};

// Owners are sorted by syntax occurrence, since one ABC method can be printed
// at several destinations. Ranges describe reused printer events and may overlap.
// This optional diagnostic creates no source-verification evidence.
[[nodiscard]] RecordPositions BuildRecordPositions(std::span<const RecordPositionOwner> owners,
    std::span<const PrintedFunction> fragments, FunctionOwnerId entry,
    std::string_view source, std::size_t prelude, analysis::SemanticBudget budget);
}  // namespace abcd::source
#endif

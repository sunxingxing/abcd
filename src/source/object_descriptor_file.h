// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_DESCRIPTOR_FILE_H_
#define ABCD_SOURCE_OBJECT_DESCRIPTOR_FILE_H_
#include <utility>

#include "object_buffer.h"
#include "object_descriptors.h"
#include "object_property_order.h"
namespace abcd::source {
struct ObjectDescriptorBuffer {
  analysis::OpId allocation;
  std::optional<ObjectBuffer> buffer;
};
struct ObjectDescriptorPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<MemberDefinitionSite> sites;
  MemberDefinitionProjection projection;
  std::vector<ObjectDescriptorBuffer> buffers;
  ObjectDescriptorState state;
  ObjectPropertyOrder property_order;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;

  // Signature projection can retain the same immutable buffer identities in
  // a new body revision. Only the constants cross this handoff. Evaluation
  // checks the member occurrences and their effect corridor on the new graph.
  [[nodiscard]] bool BindResidualConstants(const analysis::ValueProgram& original,
      const analysis::ValueProgram& residual);
  [[nodiscard]] bool MatchesConstants(const analysis::ValueProgram&) const;
 private:
  std::optional<std::pair<analysis::IrRevision, analysis::CfgRevision>> residual_revision_;
};
struct ObjectDescriptorReadFailure {
  std::variant<ObjectDescriptorError, MemberDefinitionError, BodyEmitFailure,
               abc::MetadataError>
      cause;
};
// Batch adapter for objects with discovered member installations. Resolves real
// buffer/key constants, rederives the private corridor and folds its updates.
// Other objects remain outside this plan. An unresolved accessor seed refuses.
// Graph and constants must belong to the same method. Prepared child functions,
// descriptor attributes, captures and source correspondence remain obligations;
// this is NOT permission to publish source or erase an unclaimed operation.
[[nodiscard]] std::variant<ObjectDescriptorPlan, ObjectDescriptorReadFailure>
ReadObjectDescriptors(const analysis::ValueProgram&, const MethodConstants&,
                      analysis::SemanticBudget = {},
                      std::span<const analysis::GuardedRead> = {});
}  // namespace abcd::source
#endif

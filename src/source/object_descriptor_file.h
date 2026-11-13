#ifndef ABCD_SOURCE_OBJECT_DESCRIPTOR_FILE_H_
#define ABCD_SOURCE_OBJECT_DESCRIPTOR_FILE_H_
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
  std::vector<MemberDefinitionSite> sites;
  MemberDefinitionProjection projection;
  std::vector<ObjectDescriptorBuffer> buffers;
  ObjectDescriptorState state;
  ObjectPropertyOrder property_order;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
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
                      analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif

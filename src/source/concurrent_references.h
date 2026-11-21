#ifndef ABCD_SOURCE_CONCURRENT_REFERENCES_H_
#define ABCD_SOURCE_CONCURRENT_REFERENCES_H_
#include "abcd/source/source_tree.h"
namespace abcd::source {
class TreeCheckBudget;
// Consumes typed identifiers from the final serialization projection. The
// printer reports identity only; this proof never parses names or source text.
class ConcurrentReferenceProof {
 public:
  ConcurrentReferenceProof(abc::EntityOffset method, ModuleOwnerId owner,
      std::span<const abc::ModuleRequestId> requests, std::span<const abc::ModuleRequestId> bindings,
      TreeCheckBudget&);
  ConcurrentReferenceProof(ConcurrentReferenceProof&&) noexcept = default;
  ConcurrentReferenceProof& operator=(ConcurrentReferenceProof&&) noexcept = default;
  std::optional<ConcurrentFailure> Observe(ModuleSymbol, TreeCheckBudget&);
  std::optional<ConcurrentFailure> Finish(TreeCheckBudget&) const;
  std::size_t AllocatedBytes() const;
 private:
  struct RequestUse {
    abc::ModuleRequestId request;
    std::uint32_t element;
    bool observed = false;
  };
  ConcurrentFailure Failure() const;
  abc::EntityOffset method_;
  ModuleOwnerId owner_;
  std::span<const abc::ModuleRequestId> bindings_;
  std::vector<RequestUse> requests_;
};
}
#endif

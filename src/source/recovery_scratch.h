#ifndef ABCD_SOURCE_RECOVERY_SCRATCH_H_
#define ABCD_SOURCE_RECOVERY_SCRATCH_H_
#include "tree_checks.h"
#include <limits>
#include <memory_resource>
#include <memory>
namespace abcd::source {
// Published syntax uses stable integer IDs. Grow its existing contiguous
// storage geometrically and admit both buffers during relocation. Return
// the old buffer's charge only after reserve has destroyed it.
template<class T>
bool GrowSyntax(std::vector<T>& items, std::size_t additional, std::size_t& available) {
  constexpr auto kMax = std::numeric_limits<std::uint32_t>::max();
  if (items.size() > kMax || additional > kMax - items.size()) return false;
  const auto required = items.size() + additional;
  const auto previous = items.capacity();
  if (required <= previous) return true;
  const auto limit = std::min(std::size_t{kMax}, available / sizeof(T));
  if (required > limit) return false;
  const auto geometric = previous > limit / 2 ? limit : 2 * previous;
  items.reserve(std::max(required, geometric));
  if (items.capacity() > limit) return false;
  available -= items.capacity() * sizeof(T);
  available += previous * sizeof(T);
  return true;
}

// Immutable shared owners debit the allocator's actual rebound control block.
// Admission is borrowed only while constructing; destruction never reads it.
template<class T> struct RecoveryAllocator {
  using value_type=T;
  TreeCheckBudget* admission;
  explicit RecoveryAllocator(TreeCheckBudget& budget):admission(&budget){}
  template<class U> RecoveryAllocator(const RecoveryAllocator<U>& other):admission(other.admission){}
  T* allocate(std::size_t count) {admission->Admit(count,sizeof(T));return std::allocator<T>{}.allocate(count);}
  void deallocate(T* memory,std::size_t count) noexcept {std::allocator<T>{}.deallocate(memory,count);}
  template<class U> bool operator==(const RecoveryAllocator<U>&)const noexcept{return true;}
};
// Charge live scratch allocations, including old and new buffers during
// reallocation. Each container returns its charge when it releases storage.
class RecoveryScratch final : public std::pmr::memory_resource {
 public:
  explicit RecoveryScratch(TreeCheckBudget& budget) : budget_(budget) {}
 private:
  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    budget_.Admit(bytes, 1);
    try {
      return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    } catch (...) {
      budget_.Release(bytes);
      throw;
    }
  }
  void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override {
    std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    budget_.Release(bytes);
  }
  bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
  TreeCheckBudget& budget_;
};
}
#endif

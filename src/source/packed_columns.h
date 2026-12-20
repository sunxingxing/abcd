// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PACKED_COLUMNS_H_
#define ABCD_SOURCE_PACKED_COLUMNS_H_

#include <cstddef>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace abcd::source {
// Fixed columns published together cannot borrow a PhaseArena. Each vector
// carries its block through moves, including a move out of the enclosing plan.
// A copy gets ordinary independent storage and never allocates in the source.
template<class T>
struct ColumnAllocator {
  using value_type = T;
  using propagate_on_container_move_assignment = std::true_type;
  using propagate_on_container_swap = std::true_type;
  using Block = std::pmr::monotonic_buffer_resource;
  std::shared_ptr<Block> block;

  ColumnAllocator() noexcept = default;
  explicit ColumnAllocator(const std::shared_ptr<Block>& owner) noexcept : block(owner) {}
  template<class U>
  ColumnAllocator(const ColumnAllocator<U>& other) noexcept : block(other.block) {}
  ColumnAllocator select_on_container_copy_construction() const noexcept { return {}; }
  template<class U>
  bool operator==(const ColumnAllocator<U>& other) const noexcept { return block == other.block; }

  [[nodiscard]] T* allocate(std::size_t n) {
    if (!block) return std::allocator<T>{}.allocate(n);
    return std::pmr::polymorphic_allocator<T>{block.get()}.allocate(n);
  }
  void deallocate(T* ptr, std::size_t n) noexcept {
    if (!block) std::allocator<T>{}.deallocate(ptr, n);
    // Monotonic storage is reclaimed by the last column.
  }
};
template<class T>
using PackedColumn = std::vector<T, ColumnAllocator<T>>;

template<class T>
struct ColumnSize {
  PackedColumn<T>& column;
  std::size_t size;

  void Account(std::size_t& bytes) const {
    if (!size) return;
    constexpr auto max = std::numeric_limits<std::size_t>::max();
    constexpr auto padding = alignof(T) - 1;
    if (bytes > max - padding || size > (max - bytes - padding) / sizeof(T))
      throw std::bad_array_new_length{};
    bytes += padding + size * sizeof(T);
  }
  void Reserve(const std::shared_ptr<std::pmr::monotonic_buffer_resource>& owner) const {
    if (!size) return;
    PackedColumn<T> storage{ColumnAllocator<T>{owner}};
    storage.reserve(size);
    column = std::move(storage);
  }
};
template<class T> ColumnSize(PackedColumn<T>&, std::size_t) -> ColumnSize<T>;

template<class... T>
void ReserveColumns(ColumnSize<T>... columns) {
  std::size_t bytes = 0;
  (columns.Account(bytes), ...);
  if (!bytes) return;
  // The published plan can outlive a caller's temporary default resource.
  auto owner = std::make_shared<std::pmr::monotonic_buffer_resource>(
      bytes, std::pmr::new_delete_resource());
  (columns.Reserve(owner), ...);
}

template<class... T>
void PackColumns(ColumnSize<T>... columns) {
  ReserveColumns(columns...);
  (columns.column.resize(columns.size), ...);
}
}  // namespace abcd
#endif

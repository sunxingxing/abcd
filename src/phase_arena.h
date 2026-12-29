// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SRC_PHASE_ARENA_H_
#define ABCD_SRC_PHASE_ARENA_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <new>

namespace abcd {
// Lexical scratch only. Declare before its containers, on the executing
// thread. Never put a result, a suspended task or a shared cache here.
class PhaseArena final : public std::pmr::memory_resource {
 public:
  PhaseArena() noexcept : buffer_(Current()), parent_(buffer_.active), mark_(buffer_.used) {
    buffer_.active = this;
  }
  ~PhaseArena() override {
    buffer_.used = mark_;
    buffer_.active = parent_;
  }
  PhaseArena(const PhaseArena&) = delete;
  PhaseArena& operator=(const PhaseArena&) = delete;

 private:
  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    // An outer container may grow during a nested call. Don't let the
    // nested rewind invalidate its storage. Large rows also bypass the
    // arena and are returned immediately by the owning container.
    if (buffer_.active == this) {
      auto space = sizeof(buffer_.data) - buffer_.used;
      void* start = buffer_.data + buffer_.used;
      const auto size = bytes ? bytes : 1;
      if (size <= space && std::align(alignment, size, start, space)) {
        buffer_.used = sizeof(buffer_.data) - space + size;
        return start;
      }
    }
    // Use the executable's paired C++ operators (mimalloc in the Windows CLI).
    if (alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
      return ::operator new(bytes, std::align_val_t{alignment});
    return ::operator new(bytes);
  }
  void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) noexcept override {
    const auto offset = reinterpret_cast<std::uintptr_t>(p) -
                        reinterpret_cast<std::uintptr_t>(buffer_.data);
    if (offset < sizeof(buffer_.data)) {
      // A temporary vector may die well before the phase ends. Reclaim
      // the exact tail without per-allocation headers. A nested scope
      // owns its mark, even when its first allocation has not happened.
      if (buffer_.active == this && offset + (bytes ? bytes : 1) == buffer_.used)
        buffer_.used = offset;
      return;
    }
    if (alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
      ::operator delete(p, std::align_val_t{alignment});
    else
      ::operator delete(p);
  }
  bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }
  // Shared by all frontends on this thread, independent of their caches.
  struct Buffer {
    PhaseArena* active = nullptr;
    std::size_t used = 0;
    alignas(std::max_align_t) std::byte data[256 * 1024]{};
  };
  static Buffer& Current() noexcept {
    static thread_local constinit Buffer buffer{};
    return buffer;
  }
  Buffer& buffer_;
  PhaseArena* const parent_;
  const std::size_t mark_;
};
}  // namespace abcd
#endif

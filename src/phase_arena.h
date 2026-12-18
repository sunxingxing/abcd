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
  PhaseArena() noexcept : buffer_(Local()), parent_(buffer_.active), mark_(buffer_.used) {
    buffer_.active = this;
  }
  ~PhaseArena() override {
    buffer_.used = mark_;
    buffer_.active = parent_;
  }
  PhaseArena(const PhaseArena&) = delete;
  PhaseArena& operator=(const PhaseArena&) = delete;

 private:
  struct Buffer {
    PhaseArena* active;
    std::size_t used;
    // Shared across nested phases. The three largest ABCs serve 94-97%
    // of phase-local requests here. Capacity never limits an input.
    alignas(std::max_align_t) std::byte data[256 * 1024];
  };
  static Buffer& Local() noexcept {
    static thread_local constinit Buffer storage{};
    return storage;
  }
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
  void do_deallocate(void* p, std::size_t, std::size_t alignment) noexcept override {
    const auto offset = reinterpret_cast<std::uintptr_t>(p) -
                        reinterpret_cast<std::uintptr_t>(buffer_.data);
    if (offset < sizeof(buffer_.data)) return;
    if (alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
      ::operator delete(p, std::align_val_t{alignment});
    else
      ::operator delete(p);
  }
  bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }
  Buffer& buffer_;
  PhaseArena* const parent_;
  const std::size_t mark_;
};
}  // namespace abcd
#endif

#ifndef ABCD_SOURCE_CLASS_STACK_H_
#define ABCD_SOURCE_CLASS_STACK_H_

#include <cstddef>
#include <cstdint>
#include <pthread.h>

namespace abcd::source {
// Class construction and emission currently call the ordinary family pipeline
// synchronously. Check the actual thread stack before descending so input depth
// cannot turn a recoverable resource failure into a process signal.
inline bool ClassStackAvailable() {
  static const thread_local auto bottom = []() -> std::uintptr_t {
#if defined(__APPLE__)
    const auto thread = pthread_self();
    const auto top = reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(thread));
    const auto size = pthread_get_stacksize_np(thread);
    return size <= top ? top - size : 0;
#elif defined(__linux__)
    pthread_attr_t attributes;
    if (pthread_getattr_np(pthread_self(), &attributes)) return 0;
    void* address = nullptr;
    std::size_t size = 0;
    const auto error = pthread_attr_getstack(&attributes, &address, &size);
    pthread_attr_destroy(&attributes);
    return error ? 0 : reinterpret_cast<std::uintptr_t>(address);
#else
    return 0;
#endif
  }();
  // Leave space for one nonrecursive class/family step and failure unwinding.
  // This is physical stack headroom, independent of input owner/depth counts.
  constexpr std::uintptr_t kClassStackReserve = 256 * 1024;
  const auto current = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
  return bottom && current > bottom && current - bottom >= kClassStackReserve;
}
}  // namespace abcd::source

#endif

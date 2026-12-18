// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <mimalloc.h>

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <new>
#include <thread>

int main() {
  for (std::size_t size : {0U, 1U, 48U, 1024U, 65537U}) {
    void* data = ::operator new(size);
    if (!mi_is_in_heap_region(data)) return EXIT_FAILURE;
    std::thread worker([data] { ::operator delete(data); });
    worker.join();

    constexpr std::align_val_t alignment{128};
    void* array = ::operator new[](size, alignment);
    if (reinterpret_cast<std::uintptr_t>(array) % 128 || !mi_is_in_heap_region(array))
      return EXIT_FAILURE;
    ::operator delete[](array, alignment);
  }

  // Exercise both failure contracts without consuming physical memory.
  volatile std::size_t impossible = std::numeric_limits<std::size_t>::max();
  if (::operator new(impossible, std::nothrow)) return EXIT_FAILURE;
  try {
    ::operator delete(::operator new(impossible));
  } catch (const std::bad_alloc&) {
    return EXIT_SUCCESS;
  }
  return EXIT_FAILURE;
}

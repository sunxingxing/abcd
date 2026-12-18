// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Exactly one translation unit in the static CLI owns the C++ allocation
// operators, including aligned, array, sized and nothrow variants.
#if __cplusplus < 201703L || !defined(__cpp_aligned_new)
#error "mimalloc requires aligned C++ allocation overloads"
#endif
#include <mimalloc-new-delete.h>

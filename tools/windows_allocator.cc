// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Exactly one translation unit in the static CLI owns the C++ allocation
// operators, including aligned, array, sized and nothrow variants.
#include <mimalloc-new-delete.h>

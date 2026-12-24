// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/arm64/decode.h"
namespace abcd::arm64 {
native::Decoded DecodeVector(std::uint32_t word, std::size_t pc,
                             Features features);
}

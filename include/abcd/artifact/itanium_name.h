// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace abcd::artifact {
// Presentation of a complete non-template function encoding. Never a
// callable signature, a symbol lookup key or a source of register facts.
std::optional<std::string> ItaniumFunctionSpelling(std::string_view symbol);
}  // namespace abcd::artifact

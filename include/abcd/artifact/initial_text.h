// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string_view>

#include "abcd/artifact/dispatch_table.h"

namespace abcd::artifact {

// A display annotation, not a pointer type or a prediction of runtime memory.
// The text borrows the backend's file bytes for the duration of Visit.
struct InitialText {
  LoadCoordinate coordinate;
  std::string_view text;

  static std::optional<InitialText> Observe(const Backend& backend, const Address& start,
                                            const ReadingInput& input) {
    if (!input.pc_address || input.bits != 64 ||
        input.evaluation != ReadingInput::Evaluation::kImmutable) return {};
    const auto key = LoadCoordinate::LinkedTarget(start, *input.pc_address);
    if (!key) return {};
    const auto bytes = backend.ReadOnlyData(VirtualAddress{key->address});
    // Inline only complete, single-line printable ASCII literals. Never
    // truncate or scan an unbounded suffix for every interior reference.
    constexpr std::size_t max_inline_chars = 80;
    for (std::size_t i = 0; i < bytes.size() && i <= max_inline_chars; ++i) {
      if (!bytes[i] && i)
        return InitialText{*key, {reinterpret_cast<const char*>(bytes.data()), i}};
      if (bytes[i] < 0x20 || bytes[i] > 0x7e) break;
    }
    return {};
  }
};

}  // namespace abcd::artifact

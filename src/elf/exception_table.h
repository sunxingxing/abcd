// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>

#include "abcd/artifact/image.h"

namespace abcd::elf::detail {
inline std::optional<std::uint64_t> TakeUnsigned(artifact::Bytes& bytes) {
  std::uint64_t value = 0;
  for (unsigned shift = 0; shift < 64 && !bytes.empty(); shift += 7) {
    const auto byte = bytes.front();
    bytes = bytes.subspan(1);
    if (shift == 63 && byte > 1) return {};
    value |= std::uint64_t(byte & 127) << shift;
    if (!(byte & 128)) return value;
  }
  return {};
}

// Itanium language-specific data area, implicit landing base, no type
// table, unsigned LEB128 call sites. Never publish a partial prefix.
inline artifact::ExceptionTable CleanupTable(artifact::Bytes bytes,
                                             std::uint64_t size) {
  if (bytes.size() < 3 || bytes[0] != 255 || bytes[1] != 255 || bytes[2] != 1)
    return {};
  bytes = bytes.subspan(3);
  const auto length = TakeUnsigned(bytes);
  if (!length || *length > bytes.size()) return {};
  bytes = bytes.first(static_cast<std::size_t>(*length));
  artifact::ExceptionTable table;
  std::uint64_t end = 0;
  while (!bytes.empty()) {
    const auto begin = TakeUnsigned(bytes), span = TakeUnsigned(bytes),
               landing = TakeUnsigned(bytes), action = TakeUnsigned(bytes);
    if (!begin || !span || !landing || !action || *action || !*span ||
        *begin < end || *begin >= size || *span > size - *begin ||
        *landing >= size || ((*begin | *span | *landing) & 3))
      return {};
    end = *begin + *span;
    table.routes.push_back({*begin, end, *landing});
  }
  table.verified = true;
  return table;
}
}  // namespace abcd::elf::detail

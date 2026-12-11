// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TESTS_SUPPORT_SOURCE_NUMBERED_NAME_H_
#define ABCD_TESTS_SUPPORT_SOURCE_NUMBERED_NAME_H_

#include <string_view>

namespace abcd::test {
// A plain property such as "value" must not count as a retained temporary.
inline bool HasNumberedName(std::string_view source, std::string_view stem) {
  constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$";
  std::size_t at = 0;
  while ((at = source.find(stem, at)) != std::string_view::npos) {
    const bool start = !at || letters.find(source[at - 1]) == std::string_view::npos;
    at += stem.size();
    if (!start || at == source.size() || source[at] < '0' || source[at] > '9') continue;
    const auto end = source.find_first_not_of("0123456789", at);
    if (end == std::string_view::npos || letters.find(source[end]) == std::string_view::npos) return true;
  }
  return false;
}
}  // namespace abcd::test
#endif

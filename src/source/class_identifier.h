// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_IDENTIFIER_H_
#define ABCD_SOURCE_CLASS_IDENTIFIER_H_

#include "abcd/source/scalar_expression.h"

namespace abcd::source {
// Preserve a class's immutable inner name when its metadata uses Han
// ideographs. Keep byte-oriented names on the ordinary ASCII contract.
inline bool HanIdentifier(std::u16string_view name) {
  bool ideograph = false;
  for (std::size_t i = 0; i < name.size(); ++i) {
    const auto c = name[i];
    // A conservative subset of ID_Start and ID_Continue, excluding
    // unassigned code points, punctuation and surrogate code units.
    if (c >= 0x4e00 && c <= 0x9fa5) ideograph = true;
    else if (!(c == '_' || c == '$' || (c >= 'A' && c <= 'Z') ||
               (c >= 'a' && c <= 'z') || (i && c >= '0' && c <= '9'))) return false;
  }
  return ideograph;  // Reserved ASCII bindings stay rejected.
}
inline bool ClassBindingIdentifier(std::u16string_view name) {
  return IsSourceIdentifier(name) || HanIdentifier(name);
}

// Class bindings and module names may contain BMP ideographs. Use the same UTF-8
// spelling for declarations and references, counting bytes via append.
template<class Append>
void WriteIdentifier(std::u16string_view name, Append&& append) {
  for (const auto unit : name) {
    if (unit < 128) {
      const char byte = static_cast<char>(unit);
      append(std::string_view(&byte, 1));
    } else {
      // The shared identifier check admits only three-byte non-ASCII units.
      const char bytes[]{static_cast<char>(0xe0 | (unit >> 12)),
                         static_cast<char>(0x80 | ((unit >> 6) & 0x3f)),
                         static_cast<char>(0x80 | (unit & 0x3f))};
      append(std::string_view(bytes, sizeof(bytes)));
    }
  }
}

}  // namespace abcd::source
#endif

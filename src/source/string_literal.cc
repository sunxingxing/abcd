// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/string_literal.h"

#include <array>
#include <cstdint>
#include <ostream>

namespace abcd::source {
namespace {
constexpr unsigned kHexDigitsPerUnit = 4;
constexpr unsigned kHexBits = 4;
constexpr unsigned kHexMask = 0xf;
constexpr unsigned kTopHexShift = 12;
constexpr std::string_view kHexDigits = "0123456789abcdef";

// Unicode Blocks.txt: BMP CJK unified ideographs (including Extension A),
// compatibility ideographs, CJK punctuation and fullwidth forms. Keep
// invisible separators and controls explicit in source.
bool ReadableCjk(char16_t unit) {
  return (unit >= 0x3400 && unit <= 0x4dbf) || (unit >= 0x4e00 && unit <= 0x9fff) ||
         (unit >= 0xf900 && unit <= 0xfaff) || (unit >= 0x3001 && unit <= 0x303f) ||
         (unit >= 0xff01 && unit <= 0xff60) || (unit >= 0xffe0 && unit <= 0xffe6);
}
// Unicode Miscellaneous Symbols and Dingbats. Keep a presentation
// selector visible as part of its symbol, never as a standalone format mark.
bool Pictograph(char16_t unit) { return unit >= 0x2600 && unit <= 0x27bf; }
bool PresentationSelector(char16_t unit) { return unit == 0xfe0e || unit == 0xfe0f; }
// Unicode UTF-16, D91. Decode only complete pairs. Unpaired units must
// round-trip through JavaScript escapes, never the replacement character.
constexpr char16_t kHighStart = 0xd800, kLowStart = 0xdc00, kLowEnd = 0xdfff;
constexpr unsigned kPayloadBits = 10;
constexpr char32_t kSupplementary = 0x10000;
bool ReadableSupplementary(char32_t point) {
  // Unicode Blocks.txt, pictographs, emoji and CJK extensions in planes 2/3.
  return (point >= 0x1f000 && point <= 0x1faff) ||
         (point >= 0x20000 && point <= 0x2a6df) ||
         (point >= 0x2a700 && point <= 0x2ee5f) ||
         (point >= 0x2f800 && point <= 0x2fa1f) ||
         (point >= 0x30000 && point <= 0x323af);
}
}  // namespace

std::variant<std::size_t, EmitError> WriteStringLiteral(
    std::u16string_view value, std::ostream& output) {
  std::size_t bytes = 0;
  try {
    constexpr std::size_t kBufferBytes = 1024;
    std::array<char, kBufferBytes> buffer{};
    std::size_t used = 0;
    const auto append = [&](char byte) {
      buffer[used++] = byte;
      if (used == buffer.size()) {
        output.write(buffer.data(), static_cast<std::streamsize>(used));
        bytes += used;
        used = 0;
      }
    };
    append('"');
    bool follows_symbol = false;
    for (std::size_t i = 0; i < value.size(); ++i) {
      const auto unit = value[i];
      const bool selector = follows_symbol && PresentationSelector(unit);
      follows_symbol = Pictograph(unit);
      if (unit >= kHighStart && unit < kLowStart && i + 1 < value.size() &&
          value[i + 1] >= kLowStart && value[i + 1] <= kLowEnd) {
        const char32_t point = kSupplementary + ((unit - kHighStart) << kPayloadBits) +
                               (value[i + 1] - kLowStart);
        if (ReadableSupplementary(point)) {
          // RFC 3629 UTF8-4. append also handles a scalar spanning two chunks.
          append(static_cast<char>(0xf0 | (point >> 18)));
          append(static_cast<char>(0x80 | ((point >> 12) & 0x3f)));
          append(static_cast<char>(0x80 | ((point >> 6) & 0x3f)));
          append(static_cast<char>(0x80 | (point & 0x3f)));
          ++i;
          follows_symbol = point <= 0x1faff;
          if (!output) return EmitError::kWrite;
          continue;
        }
      }
      if (unit >= u' ' && unit <= u'~') {
        if (unit == u'"' || unit == u'\\') append('\\');
        append(static_cast<char>(unit));
      } else if (ReadableCjk(unit) || follows_symbol || selector) {
        // RFC 3629 UTF8-3. This range excludes surrogate code points.
        append(static_cast<char>(0xe0 | (unit >> 12)));
        append(static_cast<char>(0x80 | ((unit >> 6) & 0x3f)));
        append(static_cast<char>(0x80 | (unit & 0x3f)));
      } else {
        append('\\');
        append('u');
        for (unsigned digit = 0; digit < kHexDigitsPerUnit; ++digit)
          append(kHexDigits[(static_cast<std::uint16_t>(unit) >>
                             (kTopHexShift - digit * kHexBits)) & kHexMask]);
      }
      if (!output) return EmitError::kWrite;
    }
    append('"');
    output.write(buffer.data(), static_cast<std::streamsize>(used));
    if (!output) return EmitError::kWrite;
    return bytes + used;
  } catch (const std::ios_base::failure&) {
    return EmitError::kWrite;
  }
}

}  // namespace abcd::source

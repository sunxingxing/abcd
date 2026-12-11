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
// invisible separators, controls and surrogate units explicit in source.
bool ReadableCjk(char16_t unit) {
  return (unit >= 0x3400 && unit <= 0x4dbf) || (unit >= 0x4e00 && unit <= 0x9fff) ||
         (unit >= 0xf900 && unit <= 0xfaff) || (unit >= 0x3001 && unit <= 0x303f) ||
         (unit >= 0xff01 && unit <= 0xff60) || (unit >= 0xffe0 && unit <= 0xffe6);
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
    for (const auto unit : value) {
      if (unit >= u' ' && unit <= u'~') {
        if (unit == u'"' || unit == u'\\') append('\\');
        append(static_cast<char>(unit));
      } else if (ReadableCjk(unit)) {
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

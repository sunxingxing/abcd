// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/string_literal.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

namespace {
void Check(bool value) {
  if (!value) std::abort();
}
void Expect(std::u16string_view input, std::string_view expected) {
  std::ostringstream output;
  const auto result = abcd::source::WriteStringLiteral(input, output);
  Check(std::get<std::size_t>(result) == expected.size());
  Check(output.str() == expected);
}
}  // namespace

int main(int argc, char** argv) {
  using namespace abcd::source;
  if (argc == 2 && std::string_view(argv[1]) == "--javascript") {
    std::u16string units;
    for (std::uint32_t unit = 0; unit <= UINT16_MAX; ++unit)
      units.push_back(static_cast<char16_t>(unit));
    std::cout << "const value = ";
    Check(std::holds_alternative<std::size_t>(
        WriteStringLiteral(units, std::cout)));
    std::cout << ";\nif (value.length !== 65536) throw Error('length');\n"
                 "for (let i = 0; i < value.length; ++i) {\n"
                 "  if (value.charCodeAt(i) !== i) throw Error('unit ' + i);\n"
                 "}\n";
    std::cout << "const symbols = ";
    Check(std::holds_alternative<std::size_t>(
        WriteStringLiteral(u"\U0001f4cf\u26a0\ufe0f\U00020000", std::cout)));
    std::cout << ";\nif (symbols !== String.fromCodePoint(0x1f4cf, 0x26a0, 0xfe0f, 0x20000))"
                 " throw Error('symbol round trip');\n";
    return std::cout ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  Expect(u"", "\"\"");
  Expect(u"hello", "\"hello\"");
  Expect(u"\u542f\u52a8\uff01", "\"\xe5\x90\xaf\xe5\x8a\xa8\xef\xbc\x81\"");
  Expect(u"\u202e\u200b\ufeff\u3000", "\"\\u202e\\u200b\\ufeff\\u3000\"");
  Expect(u"\\u542f", "\"\\\\u542f\"");
  Expect(std::u16string(1022, u'a') + u'\u542f', '"' + std::string(1022, 'a') + "\xe5\x90\xaf\"");
  Expect(u"\"\\'", "\"\\\"\\\\'\"");
  Expect(std::u16string({0, u'9', 0x2028, 0x2029, 0xd800, 0xdfff}),
         "\"\\u00009\\u2028\\u2029\\ud800\\udfff\"");
  Expect(u"\n\r\t", "\"\\u000a\\u000d\\u0009\"");
  Expect(u"\u26a0\ufe0f\u2705\u274c", "\"\xe2\x9a\xa0\xef\xb8\x8f\xe2\x9c\x85\xe2\x9d\x8c\"");
  Expect(u"\ufe0f", "\"\\ufe0f\"");
  Expect(u"\U0001f600", "\"\xf0\x9f\x98\x80\"");
  Expect(u"\U0001f4cf \u539f\U00020000", "\"\xf0\x9f\x93\x8f \xe5\x8e\x9f\xf0\xa0\x80\x80\"");
  Expect(std::u16string({0xd83d, 0xd83d, 0xdccf, 0xdccf, 0xd83d}),
         "\"\\ud83d\xf0\x9f\x93\x8f\\udccf\\ud83d\"");
  Expect(u"\\ud83d\\udccf", "\"\\\\ud83d\\\\udccf\"");
  Expect(u"\U000e0001", "\"\\udb40\\udc01\"");
  Expect(std::u16string(1022, u'a') + u"\U0001f4cf", '"' + std::string(1022, 'a') + "\xf0\x9f\x93\x8f\"");
  for (const std::size_t length : {200U, 201U, 1024U, 8192U})
    Expect(std::u16string(length, u'a'), '"' + std::string(length, 'a') + '"');
  // The closing quote can exactly fill a chunk or follow a split escape.
  Expect(std::u16string(1022, u'a'), '"' + std::string(1022, 'a') + '"');
  Expect(std::u16string(1021, u'a') + u'\n', '"' + std::string(1021, 'a') + "\\u000a\"");
  std::ostringstream failed;
  failed.setstate(std::ios::badbit);
  Check(std::get<EmitError>(WriteStringLiteral(u"abc", failed)) ==
        EmitError::kWrite);
  failed.exceptions(std::ios::goodbit);
  failed.clear();
  failed.exceptions(std::ios::badbit);
  try {
    failed.setstate(std::ios::badbit);
  } catch (const std::ios_base::failure&) {
  }
  Check(std::get<EmitError>(WriteStringLiteral(u"abc", failed)) ==
        EmitError::kWrite);
}

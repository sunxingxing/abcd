// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/string_literal.h"
#include "cli_fixture.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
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

void RoundTrip(const std::string& node, std::u16string_view units) {
  using cli_fixture::Require;
  std::ofstream fixture("literal.cjs", std::ios::binary);
  fixture << "process.stdout.write(Buffer.from(";
  const auto emitted = abcd::source::WriteStringLiteral(units, fixture);
  Require(std::holds_alternative<std::size_t>(emitted), "String emission failed");
  fixture << ", 'utf16le'));\n";
  fixture.close();
  Require(fixture.good(), "Failed to write literal fixture");

  const auto result = cli_fixture::Run({node, "literal.cjs"});
  Require(result.status == 0, "Node failed with status " + std::to_string(result.status));
  Require(result.output.size() == 2 * units.size(),
          "Expected " + std::to_string(2 * units.size()) + " UTF-16LE bytes, got " +
              std::to_string(result.output.size()));
  for (std::size_t i = 0; i < units.size(); ++i) {
    const auto low = static_cast<unsigned char>(result.output[2 * i]);
    const auto high = static_cast<unsigned char>(result.output[2 * i + 1]);
    const auto actual = static_cast<char16_t>(low | (high << 8));
    if (actual != units[i]) {
      throw std::runtime_error("UTF-16 unit " + std::to_string(i) + ": expected " +
                               std::to_string(units[i]) + ", got " + std::to_string(actual));
    }
  }
}

int CheckJavaScript(const std::string& node) try {
  cli_fixture::Workspace workspace;
  std::u16string units;
  for (std::uint32_t unit = 0; unit <= UINT16_MAX; ++unit)
    units.push_back(static_cast<char16_t>(unit));
  RoundTrip(node, units);
  RoundTrip(node, u"\U0001f4cf\u26a0\ufe0f\U00020000");
  return EXIT_SUCCESS;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return EXIT_FAILURE;
}
}  // namespace

int main(int argc, char** argv) {
  using namespace abcd::source;
  if (argc != 1) {
    if (argc != 3 || std::string_view(argv[1]) != "--javascript") {
      std::cerr << "usage: string_literal_test [--javascript <nodepath>]\n";
      return EXIT_FAILURE;
    }
    const std::filesystem::path node(argv[2]);
    return CheckJavaScript(node.has_parent_path() ? std::filesystem::absolute(node).string() : argv[2]);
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

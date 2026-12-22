// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RUNTIME_NAME_H_
#define ABCD_SOURCE_RUNTIME_NAME_H_
#include <optional>
#include <string_view>

#include "abcd/abc/metadata_index.h"
#include "abcd/abc/string_entity.h"

namespace abcd::source {
// Pinned MethodLiteral::ParseFunctionNameView. Non-ASCII uses a UTF-16-length
// byte view upstream; reject it rather than invent Unicode substring semantics.
inline std::optional<std::string_view> RuntimeName(
    const abc::MethodInfo& method) {
  constexpr unsigned char kAsciiLimit = 0x80;
  std::string_view name = method.name;
  if (name.empty() || name.size() != method.name_utf16_length) return {};
  for (const unsigned char byte : name)
    if (byte == 0 || byte >= kAsciiLimit) return {};
  if (name.front() == '#') {
    name.remove_prefix(name.find_last_of('#') + 1);
    const auto suffix = name.find_last_of('^');
    if (suffix != std::string_view::npos) name = name.substr(0, suffix);
  }
  return name;
}
// Source names are UTF-16. Decode the complete string entity before
// locating delimiters so the metadata length never slices a multibyte unit.
// Byte-oriented consumers retain the stricter RuntimeName contract.
inline std::optional<std::u16string> SourceMethodName(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MethodInfo& method) {
  if (const auto ascii = RuntimeName(method)) return std::u16string(ascii->begin(), ascii->end());
  if (method.name.empty() || method.name.size() <= method.name_utf16_length) return {};
  const auto raw = abc::ReadEncodedStringEntity(file, header, method.name_offset);
  const auto* encoded = std::get_if<abc::EncodedStringView>(&raw);
  if (!encoded || encoded->text != method.name ||
      encoded->utf16_length != method.name_utf16_length) return {};
  auto decoded = abc::ReadStringEntity(file, header, method.name_offset);
  auto* name = std::get_if<std::u16string>(&decoded);
  if (!name || name->empty() || name->size() != method.name_utf16_length ||
      name->find(char16_t{}) != name->npos) return {};
  if (name->front() == u'#') {
    name->erase(0, name->find_last_of(u'#') + 1);
    const auto suffix = name->find_last_of(u'^');
    if (suffix != name->npos) name->resize(suffix);
  }
  return std::move(*name);
}
}  // namespace abcd::source
#endif

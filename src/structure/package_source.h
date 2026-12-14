// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_STRUCTURE_PACKAGE_SOURCE_H_
#define ABCD_STRUCTURE_PACKAGE_SOURCE_H_

#include <optional>
#include <string_view>

namespace abcd::structure {
// OpenHarmony v7 es2panda GetRecordNameFromNormalizedOhmurl emits
// bundle&normalizedImport&version. Either outer field can be empty.
// Only a complete identity may remove separators from a literal filename.
template<class Char>
struct NormalizedRecord {
  std::basic_string_view<Char> bundle, module, version;
};

template<class Char>
std::optional<NormalizedRecord<Char>> ParseNormalizedRecord(std::basic_string_view<Char> descriptor) {
  using View = std::basic_string_view<Char>;
  if (descriptor.size() < 3 || descriptor.front() != 'L' || descriptor.back() != ';') return {};
  const auto name = descriptor.substr(1, descriptor.size() - 2);
  const auto first = name.find('&');
  if (first == View::npos) return {};
  const auto last = name.find('&', first + 1);
  if (last == View::npos || name.find('&', last + 1) != View::npos) return {};
  const NormalizedRecord<Char> record{name.substr(0, first), name.substr(first + 1, last - first - 1),
                                      name.substr(last + 1)};
  if (record.bundle.find('/') != View::npos || record.version.find('/') != View::npos) return {};
  for (auto unit : name)
    if (unit == '\\' || unit == ':' || unit == '|' || (unit >= 0 && unit < ' ')) return {};
  auto rest = record.module;
  while (true) {
    const auto slash = rest.find('/');
    const auto part = rest.substr(0, slash);
    if (part.empty() || (part.size() == 1 && part[0] == '.') ||
        (part.size() == 2 && part[0] == '.' && part[1] == '.')) return {};
    if (slash == View::npos) break;
    rest.remove_prefix(slash + 1);
  }
  return record;
}

std::u16string_view ModulePackage(std::u16string_view module);
enum class SourceLanguage { kJavaScript, kTypeScript, kArkTS };
inline std::optional<SourceLanguage> OriginalLanguage(std::u16string_view file) {
  if (file.ends_with(u".ets")) return SourceLanguage::kArkTS;
  if (file.ends_with(u".ts")) return SourceLanguage::kTypeScript;
  if (file.ends_with(u".js") || file.ends_with(u".mjs") || file.ends_with(u".cjs"))
    return SourceLanguage::kJavaScript;
  return {};
}
struct PackageSource {
  std::u16string_view entry;
  std::u16string_view package;
  std::u16string_view version;
  std::u16string_view path;
};
// v7 ace_ets2bundle SourceMapGenerator::genKey wire format, as embedded in
// ABC sourceFile by module_mode.ts. Does not read a source map artifact.
std::optional<PackageSource> ParsePackageSource(std::u16string_view name);
}  // namespace abcd::structure
#endif

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "package_source.h"

#include <array>
#include <sstream>
#include <stdexcept>

#include "abcd/abc/string_entity.h"
#include "abcd/source/string_literal.h"
#include "abcd/structure/record_path.h"

namespace abcd::structure {
std::optional<PackageSource> ParsePackageSource(std::u16string_view name) {
  constexpr std::size_t kFields = 4;
  std::array<std::u16string_view, kFields> fields;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto end = name.find(u'|');
    if ((i + 1 == fields.size()) != (end == std::u16string_view::npos)) return {};
    fields[i] = name.substr(0, end);
    if (fields[i].empty()) return {};
    if (end != std::u16string_view::npos) name.remove_prefix(end + 1);
  }
  return PackageSource{fields[0], fields[1], fields[2], fields[3]};
}

// abc2program GetPkgNameFromNormalizedImport treats @scope/name as
// a single package. Do not infer a package from an arbitrary filename.
std::u16string_view ModulePackage(std::u16string_view module) {
  auto slash = module.find(u'/');
  if (slash == module.npos) return {};
  if (module.starts_with(u'@')) slash = module.find(u'/', slash + 1);
  return slash == module.npos ? std::u16string_view{} : module.substr(0, slash);
}

std::string SourceProvenance(const corpus::AbcFile& file, const abc::Header& header,
    const abc::RecordInfo& record, const RecordPath& path, std::u16string_view runtime_package) {
  const auto embedded = ParsePackageSource(path.embedded_file);
  const auto raw = ParseNormalizedRecord(std::string_view(record.descriptor));
  if (!raw && path.embedded_file.empty() && runtime_package.empty()) return {};
  std::u16string descriptor;
  if (raw) {
    // Non-ASCII descriptors use Panda MUTF-8, not necessarily UTF-8.
    if (record.descriptor.size() == record.utf16_length) {
      descriptor.assign(record.descriptor.begin(), record.descriptor.end());
    } else {
      auto decoded = abc::ReadStringEntity(file, header, record.offset);
      if (const auto* error = std::get_if<abc::MetadataError>(&decoded)) {
        if (*error == abc::MetadataError::kResourceLimit) throw std::bad_alloc{};
        throw std::runtime_error("cannot read record identity");
      }
      descriptor = std::get<std::u16string>(std::move(decoded));
    }
  }
  const auto normalized = ParseNormalizedRecord(std::u16string_view(descriptor));
  const auto module_package = normalized ? ModulePackage(normalized->module) : std::u16string_view{};
  const auto package = embedded ? embedded->package : module_package;
  std::ostringstream out;
  out.exceptions(std::ios::badbit | std::ios::failbit);
  const auto field = [&](std::string_view label, std::u16string_view value) {
    if (value.empty()) return;
    // One line per field. Escape all line terminators, including U+2028
    // and U+2029. Untrusted metadata must never become executable text.
    out << "// " << label << ": ";
    if (std::holds_alternative<source::EmitError>(source::WriteStringLiteral(value, out)))
      throw std::runtime_error("cannot format record identity");
    out << '\n';
  };
  out << '\n';
  field("Package", package.empty() ? runtime_package : package);
  if (embedded) {
    field("Package version", embedded->version);
    field("Entry", embedded->entry);
  }
  const auto original = embedded ? embedded->path : std::u16string_view(path.embedded_file);
  field("Source file", original);
  if (const auto language = OriginalLanguage(original)) {
    switch (*language) {
      case SourceLanguage::kArkTS: field("Source language", u"ArkTS"); break;
      case SourceLanguage::kTypeScript: field("Source language", u"TypeScript"); break;
      case SourceLanguage::kJavaScript: field("Source language", u"JavaScript"); break;
    }
  }
  if (normalized) {
    field("Bundle", normalized->bundle);
    field("Module", normalized->module);
    if (!embedded) field("Package version", normalized->version);
    else if (normalized->version != embedded->version || module_package != package)
      field("Module version", normalized->version);
  }
  if (!package.empty() && runtime_package != package) field("Runtime package", runtime_package);
  return std::move(out).str();
}
}  // namespace abcd::structure

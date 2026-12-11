// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_MODULE_SPECIFIER_H_
#define ABCD_ABC_MODULE_SPECIFIER_H_

#include <string_view>

namespace abcd::abc {
// Ark ModulePathHelper::Concat{NotSo,NativeSo}NormalizedOhmurl records a
// resolved package path. Bundle/module-qualified requests need deployment
// context; keep them intact. Preserve the entry path, including any /Index.
constexpr std::u16string_view SourceModuleSpecifier(std::u16string_view request) {
  constexpr std::u16string_view package = u"@normalized:N&&&";
  constexpr std::u16string_view native = u"@normalized:Y&&&";
  const bool is_native = request.starts_with(native);
  if (!is_native && !request.starts_with(package)) return request;
  const auto fields = request.substr(is_native ? native.size() : package.size());
  const auto end = fields.find(u'&');
  if (end == fields.npos || fields.find(u'&', end + 1) != fields.npos) return request;
  const auto path = fields.substr(0, end);
  if (path.empty() || (is_native && !path.ends_with(u".so"))) return request;
  auto rest = path;
  while (true) {
    const auto slash = rest.find(u'/');
    const auto part = rest.substr(0, slash);
    if (part.empty() || part == u"." || part == u".." ||
        part.find_first_of(u"\\:#?") != part.npos) return request;
    for (const auto ch : part)
      if (ch <= u' ') return request;
    if (slash == rest.npos) break;
    rest.remove_prefix(slash + 1);
  }
  return path;
}
}  // namespace abcd::abc
#endif

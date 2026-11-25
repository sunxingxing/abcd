#ifndef ABCD_ABC_MODULE_REQUEST_SPELLINGS_H_
#define ABCD_ABC_MODULE_REQUEST_SPELLINGS_H_

#include <algorithm>
#include <numeric>
#include <span>
#include <string>
#include <vector>

#include "abcd/abc/module_specifier.h"
#include "abcd/abc/string_entity.h"

namespace abcd::abc {
// In one importer two resolved identities can share a package spelling.
// Preserve both wire requests in that case. If the index would exceed the
// caller's scratch allowance, the unshortened spellings are always available.
inline std::vector<bool> ShortenableRequests(const corpus::AbcFile& file, const Header& header,
                                             std::span<const EntityOffset> requests,
                                             std::size_t bytes, StringBudget strings) {
  struct Name {
    std::u16string raw;
    std::u16string_view spelling;
  };
  constexpr auto width = sizeof(Name) + sizeof(std::size_t) + sizeof(bool);
  if (requests.size() > bytes / width) return {};
  bytes -= requests.size() * width;
  std::vector<Name> names(requests.size());
  std::vector<bool> shorten(requests.size());
  bool any = false;
  for (std::size_t i = 0; i < requests.size(); ++i) {
    auto& name = names[i];
    auto decoded = ReadStringEntity(file, header, requests[i], {std::min(bytes, strings.bytes)});
    auto* raw = std::get_if<std::u16string>(&decoded);
    if (!raw) return {};
    name.raw = std::move(*raw);
    if (name.raw.capacity() >= bytes / sizeof(char16_t)) return {};
    bytes -= (name.raw.capacity() + 1) * sizeof(char16_t);
    name.spelling = SourceModuleSpecifier(name.raw);
    shorten[i] = name.spelling.size() != name.raw.size();
    any |= shorten[i];
  }
  if (!any) return {};
  std::vector<std::size_t> order(requests.size());
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::sort(order.begin(), order.end(), [&](auto a, auto b) {
    return names[a].spelling < names[b].spelling;
  });
  for (std::size_t first = 0; first < order.size();) {
    auto end = first + 1;
    const auto& head = names[order[first]];
    bool ambiguous = false;
    while (end < order.size() && names[order[end]].spelling == head.spelling) {
      ambiguous |= names[order[end]].raw != head.raw;
      ++end;
    }
    if (ambiguous) {
      for (auto i = first; i < end; ++i) shorten[order[i]] = false;
    }
    first = end;
  }
  return shorten;
}
}  // namespace abcd::abc
#endif

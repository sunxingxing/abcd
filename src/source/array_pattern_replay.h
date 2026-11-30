#ifndef ABCD_SOURCE_ARRAY_PATTERN_REPLAY_H_
#define ABCD_SOURCE_ARRAY_PATTERN_REPLAY_H_

#include <algorithm>
#include <memory_resource>
#include <set>
#include <span>

#include "abcd/abc/frame_layout.h"

namespace abcd::source {

// Registers with equal values at a replay entry. Origin identifies the
// unchanged external value; aliases are unique and sorted by slot.
struct ArrayPatternAlias {
  abc::RegisterId slot, origin;
  bool operator==(const ArrayPatternAlias&) const = default;
};

inline abc::RegisterId ArrayPatternAliasOrigin(
    std::span<const ArrayPatternAlias> aliases, abc::RegisterId reg) {
  const auto at = std::lower_bound(aliases.begin(), aliases.end(), reg,
      [](const auto& alias, auto slot) { return alias.slot < slot; });
  return at != aliases.end() && at->slot == reg ? at->origin : reg;
}

// Borrow the index derived before acquisition. A replay may use a fact only
// while no earlier folded step or retained binding has replaced either slot.
struct ArrayPatternAliases {
  std::span<const ArrayPatternAlias> incoming;
  std::span<const abc::RegisterId> protocol;
  const std::pmr::set<abc::RegisterId>& retained_writes;

  bool Invalidated(abc::RegisterId reg) const {
    return std::find(protocol.begin(), protocol.end(), reg) != protocol.end() ||
        retained_writes.contains(reg);
  }
  abc::RegisterId Origin(abc::RegisterId slot) const {
    const auto origin = ArrayPatternAliasOrigin(incoming, slot);
    return origin != slot && !Invalidated(slot) && !Invalidated(origin) ? origin : slot;
  }
};

}  // namespace abcd::source
#endif  // ABCD_SOURCE_ARRAY_PATTERN_REPLAY_H_

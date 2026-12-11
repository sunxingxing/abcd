// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_REPLAY_H_
#define ABCD_SOURCE_ARRAY_PATTERN_REPLAY_H_

#include <algorithm>
#include <functional>
#include <map>
#include <memory_resource>
#include <set>
#include <span>
#include <variant>
#include <vector>

#include "abcd/abc/frame_layout.h"
#include "abcd/analysis/scalar.h"

namespace abcd::source {
enum class ArrayPatternSurfaceError : std::uint8_t { kRestStorePropagatesWithoutClose };
// The complete collector replay proves that a strict Set can propagate without
// IteratorClose. Coordinates refer to the original body, before compaction.
struct ArrayRestStoreGap { abc::CodeOffset begin, store, end; };

// Registers with equal values at a replay entry. Origin identifies the
// unchanged external value; aliases are unique and sorted by slot.
struct ArrayPatternAlias {
  abc::RegisterId slot, origin;
  bool operator==(const ArrayPatternAlias&) const = default;
};

struct ArrayWriteFailure {
  // Registers with the appropriate settled truth value on every route to
  // this failure (false while active, true after exhaustion).
  std::vector<abc::RegisterId> done_slots;
  std::vector<ArrayPatternAlias> aliases;
  // Registers proven to carry this activation's acquired iterator.
  std::vector<abc::RegisterId> iterator_slots;
  std::size_t Bytes() const noexcept {
    return (done_slots.capacity() + iterator_slots.capacity()) * sizeof(abc::RegisterId) +
        aliases.capacity() * sizeof(ArrayPatternAlias);
  }
};

inline abc::RegisterId ArrayPatternAliasOrigin(
    std::span<const ArrayPatternAlias> aliases, abc::RegisterId reg) {
  const auto at = std::lower_bound(aliases.begin(), aliases.end(), reg,
      [](const auto& alias, auto slot) { return alias.slot < slot; });
  return at != aliases.end() && at->slot == reg ? at->origin : reg;
}

// Register versions along a single-entry normal corridor. The original
// register remains a usable identity only while it holds that same version.
// Calls and reads can change acc or heap state without changing saved slots.
class ArrayPatternIncomingAliases {
 public:
  explicit ArrayPatternIncomingAliases(std::pmr::memory_resource* memory) : registers_(memory) {}

  void Clear() {
    registers_.clear();
    accumulator_.reset();
  }

  void Define(const analysis::ScalarSlot& target, std::size_t definition) {
    if (const auto* reg = std::get_if<abc::RegisterId>(&target)) {
      // A slot without any copy can acquire its identity on the first read.
      const auto prior = registers_.find(*reg);
      if (prior != registers_.end()) prior->second = Version{*reg, definition};
    } else accumulator_.reset();
  }

  void Copy(const analysis::ScalarSlot& target, const analysis::ScalarSlot& source,
            std::size_t definition) {
    const auto* source_register = std::get_if<abc::RegisterId>(&source);
    const auto version = source_register ? std::optional{Track(*source_register)} : accumulator_;
    if (const auto* reg = std::get_if<abc::RegisterId>(&target)) {
      const auto stored = version.value_or(Version{*reg, definition});
      registers_.insert_or_assign(*reg, stored);
      if (!source_register && !version) accumulator_ = stored;
    } else accumulator_ = version;
  }

  abc::RegisterId Origin(abc::RegisterId slot) const {
    const auto version = Read(slot);
    return Read(version.origin) == version ? version.origin : slot;
  }

 private:
  struct Version {
    abc::RegisterId origin;
    std::size_t definition;
    bool operator==(const Version&) const = default;
  };
  Version Read(abc::RegisterId reg) const {
    const auto at = registers_.find(reg);
    return at == registers_.end() ? Version{reg, 0} : at->second;
  }
  Version Track(abc::RegisterId reg) {
    return registers_.try_emplace(reg, Version{reg, 0}).first->second;
  }

  std::pmr::map<abc::RegisterId, Version> registers_;
  std::optional<Version> accumulator_;
};

// Borrow the index derived before acquisition. An incoming fact is usable
// only if neither slot can be replaced on the paths reaching this replay.
struct ArrayPatternAliases {
  using ReplacedSlots = std::variant<std::span<const abc::RegisterId>,
      std::reference_wrapper<const std::pmr::set<abc::RegisterId>>>;
  const ArrayPatternIncomingAliases& incoming;
  ReplacedSlots replaced;
  const std::pmr::set<abc::RegisterId>& retained_writes;
  // The parser visits acquisitions backwards. For a prefix of the current
  // pattern, only already committed children can have a store before end.
  const std::map<abc::RegisterId, std::size_t>* nested_stores = nullptr;
  std::size_t end = 0;

  bool Retained(abc::RegisterId reg) const {
    if (retained_writes.contains(reg)) return true;
    if (!nested_stores) return false;
    const auto at = nested_stores->find(reg);
    return at != nested_stores->end() && at->second < end;
  }
  bool Invalidated(abc::RegisterId reg) const {
    if (Retained(reg)) return true;
    if (const auto* slots = std::get_if<std::span<const abc::RegisterId>>(&replaced))
      return std::ranges::find(*slots, reg) != slots->end();
    return std::get<1>(replaced).get().contains(reg);
  }
  abc::RegisterId Origin(abc::RegisterId slot) const {
    const auto origin = incoming.Origin(slot);
    return origin != slot && !Invalidated(slot) && !Invalidated(origin) ? origin : slot;
  }
};

}  // namespace abcd::source
#endif  // ABCD_SOURCE_ARRAY_PATTERN_REPLAY_H_

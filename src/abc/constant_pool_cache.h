// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SRC_ABC_CONSTANT_POOL_CACHE_H_
#define ABCD_SRC_ABC_CONSTANT_POOL_CACHE_H_

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <optional>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <variant>

#include "abcd/abc/literal_array.h"
#include "abcd/abc/pool_reference.h"
#include "abcd/abc/string_entity.h"

namespace abcd::abc {

struct EncodedString {
  // A snapshot already owns these bytes. A streaming input retains the same
  // validated bytes separately for the lifetime of the cache entry.
  std::string_view text;
  std::unique_ptr<std::string> streamed;
  std::uint32_t utf16_length;
};

struct DecodedString {
  std::u16string text;
};

struct PoolSlotPage {
  static constexpr std::uint32_t kWords = 256;
  std::array<std::uint32_t, kWords> entries;
};

// Decode one checked page of a regional index. Its callers validate the
// selected word as a primitive field encoding or an entity of the correct kind.
std::variant<std::uint32_t, MetadataError> ReadPoolSlot(
    const corpus::AbcFile& file, const Header& header, IndexSection table,
    PoolIndex slot);

// Stable nodes own every successful decode until the file closes. A worker
// remembers only recent node addresses. The file identity guards those
// addresses even when another file is allocated at the same address.
template <typename Value, typename Error, std::size_t RecentCount>
class ConstantPoolEntries {
 public:
  template <typename Read>
  std::variant<const Value*, Error> Get(std::uint64_t owner, std::uint64_t key,
                                      Read&& read) {
    const auto hash = static_cast<std::uint32_t>(key ^ (key >> 13) ^ (key >> 27));
    static_assert(std::has_single_bit(RecentCount));
    auto& recent = recent_[hash & (RecentCount - 1)];
    if (recent.owner == owner && recent.key == key) return recent.value;

    auto& part = parts_[hash & (kParts - 1)];
    std::unique_lock lock(part.mutex);
    const auto lookup = [&]() -> const Value* {
      if (!part.table) return nullptr;
      const auto& values = part.table->values;
      const auto found = values.find(key);
      if (found == values.end()) return nullptr;
      recent = {owner, key, &found->second};
      return recent.value;
    };
    if (const auto* hit = lookup()) return hit;

    // Only a miss needs the decoder. Never wait for it while holding the
    // table mutex: the current decoder needs that mutex to publish its node.
    // The raw reader cannot reenter this table. Hits remain available even
    // during a long literal decode, and failures leave no cached placeholder.
    std::unique_lock decoder(part.decoder, std::try_to_lock);
    if (!decoder.owns_lock()) {
      lock.unlock();
      decoder.lock();
      lock.lock();
      if (const auto* hit = lookup()) return hit;
    }
    lock.unlock();
    auto decoded = read();
    if (const auto* failure = std::get_if<Error>(&decoded)) return *failure;
    lock.lock();
    if (!part.table) part.table.emplace();
    const auto added = part.table->values.try_emplace(key, std::get<Value>(std::move(decoded)));
    recent = {owner, key, &added.first->second};
    return recent.value;
  }

 private:
  static constexpr std::size_t kParts = 32;
  // File-owned nodes never move on rehash. Only the publishing shard
  // accesses its allocator, always under its mutex. Thread-local readers
  // borrow the immutable payload and never touch the table or the pool.
  struct Table {
    std::pmr::unsynchronized_pool_resource nodes{
        std::pmr::pool_options{256, 128}, std::pmr::new_delete_resource()};
    std::pmr::unordered_map<std::uint64_t, Value> values{&nodes};
  };
  struct Part {
    std::mutex mutex;
    std::mutex decoder;
    // Empty shards, including failed decodes, do not allocate a pool.
    std::optional<Table> table;
  };
  struct Recent {
    std::uint64_t owner = 0;
    std::uint64_t key = 0;
    const Value* value = nullptr;
  };
  std::array<Part, kParts> parts_;
  inline static thread_local std::array<Recent, RecentCount> recent_{};
};

class ConstantPoolCache {
 public:
  template <typename Read>
  auto String(ProfileId profile, EntityOffset offset, Read&& read) {
    return strings_.Get(identity_, Key(profile, offset.value), std::forward<Read>(read));
  }
  template <typename Read>
  auto Encoded(ProfileId profile, EntityOffset offset, Read&& read) {
    return encoded_.Get(identity_, Key(profile, offset.value), std::forward<Read>(read));
  }
  template <typename Read>
  auto Literal(ProfileId profile, EntityOffset offset, Read&& read) {
    return literals_.Get(identity_, Key(profile, offset.value), std::forward<Read>(read));
  }
  template <typename Read>
  auto Slots(std::uint32_t address, std::uint32_t count, Read&& read) {
    const auto key = (static_cast<std::uint64_t>(count) << 32) | address;
    return slots_.Get(identity_, key, std::forward<Read>(read));
  }

 private:
  static std::uint64_t Key(ProfileId profile, std::uint32_t offset) {
    return (static_cast<std::uint64_t>(profile) << 32) | offset;
  }
  inline static std::atomic<std::uint64_t> next_identity_{1};
  const std::uint64_t identity_ = next_identity_.fetch_add(1, std::memory_order_relaxed);
  // Pointer-only hot lookups. Measure lookup locality separately
  // from how many entries the file retains.
  static constexpr std::size_t kRecentStrings = 512;
  static constexpr std::size_t kRecentLiterals = 128;
  static constexpr std::size_t kRecentSlots = 512;
  ConstantPoolEntries<EncodedString, MetadataError, kRecentStrings> encoded_;
  ConstantPoolEntries<DecodedString, MetadataError, kRecentStrings> strings_;
  ConstantPoolEntries<LiteralArray, LiteralFailure, kRecentLiterals> literals_;
  ConstantPoolEntries<PoolSlotPage, MetadataError, kRecentSlots> slots_;
};

}  // namespace abcd::abc

#endif  // ABCD_SRC_ABC_CONSTANT_POOL_CACHE_H_

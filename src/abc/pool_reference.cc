// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/pool_reference.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <new>

#include "abcd/abc/byte_reader.h"
#include "abcd/corpus/abc_file.h"
#include "constant_pool_cache.h"

namespace abcd::abc {
namespace {
bool UsesRegionalPool(ProfileId profile) {
  switch (profile) {
    case ProfileId::kDynamic9:
    case ProfileId::kDynamic1102:
    case ProfileId::kDynamic1202:
    case ProfileId::kDynamic1206:
    case ProfileId::kDynamic1301:
    case ProfileId::kDynamic2400:
      return true;
    case ProfileId::kUnknown:
    case ProfileId::kStatic0107:
      return false;
  }
  return false;
}
}  // namespace

std::variant<std::uint32_t, MetadataError> ReadPoolSlot(
    const corpus::AbcFile& file, const Header& header, IndexSection table,
    PoolIndex slot) {
  constexpr std::uint32_t kEntityOffsetBytes = sizeof(std::uint32_t);
  if (table.offset > header.file_size ||
      table.count > (header.file_size - table.offset) / kEntityOffsetBytes ||
      slot.value >= table.count)
    return MetadataError::kIndexRange;
  // The immutable view already serves as a shared, dense slot index.
  // Avoid cache locks, page allocation and decoding unused neighbors.
  const auto word = file.View(table.offset + slot.value * kEntityOffsetBytes, kEntityOffsetBytes);
  if (!word.empty()) return std::get<std::uint32_t>(ByteReader(word).ReadU32Le());
  // One contiguous group of slots is mostly dense in real ABCs. Retain
  // decoded words together and keep validation of each referenced entity at
  // its use. An invalid unused neighbor must not reject a valid slot.
  const auto in_page = slot.value % PoolSlotPage::kWords;
  const auto first = slot.value - in_page;
  const auto count = std::min(table.count - first, PoolSlotPage::kWords);
  const auto address = table.offset + first * kEntityOffsetBytes;
  try {
    const auto cached = file.Constants().Slots(address, count, [&]() -> std::variant<PoolSlotPage, MetadataError> {
      std::array<std::uint8_t, PoolSlotPage::kWords * kEntityOffsetBytes> bytes;
      const auto words = std::span(bytes).first(count * kEntityOffsetBytes);
      if (file.ReadAt(address, words)) return MetadataError::kRead;
      ByteReader reader(words);
      PoolSlotPage page{};
      for (auto i = std::uint32_t{0}; i < count; ++i)
        page.entries[i] = std::get<std::uint32_t>(reader.ReadU32Le());
      if (file.CheckReadConsistency()) return MetadataError::kFileChanged;
      return page;
    });
    if (const auto* failure = std::get_if<MetadataError>(&cached)) return *failure;
    return std::get<const PoolSlotPage*>(cached)->entries[in_page];
  } catch (const std::bad_alloc&) {
    return MetadataError::kResourceLimit;
  }
}

std::variant<PoolReference, MetadataError> ResolvePoolReference(
    const corpus::AbcFile& file, const Header& header,
    const MetadataIndex& index, EntityOffset enclosing_method, PoolIndex slot,
    PoolEntityKind kind) {
  if (header.kind != AbcKind::kDynamic ||
      !std::holds_alternative<DynamicLayout>(header.layout) ||
      !UsesRegionalPool(header.profile))
    return MetadataError::kUnsupportedProfile;
  if (file.Size() != header.file_size || file.CheckReadConsistency())
    return MetadataError::kFileChanged;
  switch (kind) {
    case PoolEntityKind::kMethod:
    case PoolEntityKind::kString:
    case PoolEntityKind::kLiteralArray:
      break;
    default:
      return MetadataError::kReference;
  }
  const auto it = std::upper_bound(
      index.regions.begin(), index.regions.end(), enclosing_method.value,
      [](std::uint32_t value, const IndexRegion& region) {
        return value < region.start;
      });
  if (it == index.regions.begin()) return MetadataError::kRegionRange;
  const auto& region = *std::prev(it);
  if (enclosing_method.value >= region.end) return MetadataError::kRegionRange;
  // Pinned ConstantPool::GetEntityId uses method_idx for all three roles.
  // Literal payload EntityIds are already direct offsets.
  const auto result = ReadPoolSlot(file, header, region.methods, slot);
  if (const auto* failure = std::get_if<MetadataError>(&result)) return *failure;
  const auto offset = std::get<std::uint32_t>(result);
  if (offset < kDynamicHeaderSize || offset >= header.file_size)
    return MetadataError::kReference;
  return PoolReference{kind, {offset}};
}

}  // namespace abcd::abc

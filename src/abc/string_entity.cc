// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/string_entity.h"

#include <algorithm>
#include <new>

#include "abcd/corpus/abc_file.h"
#include "constant_pool_cache.h"
#include "metadata_cursor.h"

namespace abcd::abc {
namespace {
// MUTF-8 accepts UTF-16 surrogate units; the shared metadata validator also
// accepts canonical four-byte scalars. Never normalize either representation.
constexpr std::uint8_t kAsciiLimit = 0x80;
constexpr std::uint8_t kThreeByteLead = 0xe0;
constexpr std::uint8_t kFourByteLead = 0xf0;
constexpr std::uint8_t kTwoByteMask = 0x1f;
constexpr std::uint8_t kThreeByteMask = 0x0f;
constexpr std::uint8_t kFourByteMask = 0x07;
constexpr std::uint8_t kContinuationMask = 0x3f;
constexpr unsigned kContinuationBits = 6;
constexpr std::uint32_t kSupplementaryStart = 0x10000;
constexpr std::uint32_t kHighSurrogateStart = 0xd800;
constexpr std::uint32_t kLowSurrogateStart = 0xdc00;
constexpr unsigned kSurrogateBits = 10;
constexpr std::uint32_t kSurrogateMask = 0x3ff;

bool SupportsStrings(ProfileId profile) {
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
std::variant<const EncodedString*, MetadataError> Encoded(
    const corpus::AbcFile& file, const Header& header,
    EntityOffset offset, StringBudget budget) {
  const auto cached = file.Constants().Encoded(header.profile, offset,
      [&]() -> std::variant<EncodedString, MetadataError> {
        MetadataCursor cursor(file, offset.value, header.file_size);
        EncodedString result{};
        std::size_t storage = 0;
        std::size_t required = 0;
        auto parsed = ReadMetadataString(&cursor, &result.utf16_length,
            &storage, budget.bytes, &required);
        if (const auto* error = std::get_if<MetadataError>(&parsed)) return *error;
        auto& text = std::get<std::string>(parsed);
        // The decoder bounds strings to 16 MiB, including geometric growth.
        result.storage = static_cast<std::uint32_t>(storage);
        result.required_bytes = static_cast<std::uint32_t>(required);
        const auto snapshot = file.Snapshot();
        if (header.file_size <= snapshot.size()) {
          // The wire prefix is variable-width and the trailing NUL was
          // validated but excluded from text.
          const auto begin = cursor.Position() - text.size() - 1;
          result.text = {reinterpret_cast<const char*>(snapshot.data() + begin), text.size()};
        } else {
          result.streamed = std::make_unique<std::string>(std::move(text));
          result.text = *result.streamed;
        }
        return result;
      });
  if (const auto* found = std::get_if<const EncodedString*>(&cached);
      found && (*found)->required_bytes > budget.bytes)
    return MetadataError::kResourceLimit;
  return cached;
}

std::variant<DecodedString, MetadataError> DecodeString(
    const corpus::AbcFile& file, const EncodedString& data, StringBudget budget) {
  const auto& raw = data.text;
  const auto units = data.utf16_length;
  const auto available_units = (budget.bytes - data.storage) / sizeof(char16_t);
  // Include the terminator, and retain the raw buffer until conversion ends.
  if (units >= available_units) return MetadataError::kResourceLimit;
  std::u16string value;
  value.reserve(units);
  if (value.capacity() >= available_units)
    return MetadataError::kResourceLimit;
  for (std::size_t pos = 0; pos < raw.size();) {
    const auto lead = static_cast<std::uint8_t>(raw[pos++]);
    std::uint32_t scalar = lead;
    if (lead >= kAsciiLimit) {
      const unsigned followers = lead < kThreeByteLead  ? 1
                                 : lead < kFourByteLead ? 2
                                                        : 3;
      scalar &= followers == 1   ? kTwoByteMask
                : followers == 2 ? kThreeByteMask
                                 : kFourByteMask;
      // ReadMetadataString already checked byte sequences and unit count.
      for (unsigned i = 0; i < followers; ++i)
        scalar = (scalar << kContinuationBits) |
                 (static_cast<std::uint8_t>(raw[pos++]) & kContinuationMask);
    }
    if (scalar < kSupplementaryStart) {
      value.push_back(static_cast<char16_t>(scalar));
    } else {
      scalar -= kSupplementaryStart;
      value.push_back(static_cast<char16_t>(kHighSurrogateStart +
                                            (scalar >> kSurrogateBits)));
      value.push_back(static_cast<char16_t>(kLowSurrogateStart +
                                            (scalar & kSurrogateMask)));
    }
  }
  if (file.CheckReadConsistency()) return MetadataError::kFileChanged;
  const auto required = data.storage + (value.capacity() + 1) * sizeof(char16_t);
  return DecodedString{std::move(value), std::max<std::size_t>(data.required_bytes, required)};
}
}  // namespace

std::variant<EncodedStringView, MetadataError> ReadEncodedStringEntity(
    const corpus::AbcFile& file, const Header& header, EntityOffset offset,
    StringBudget budget) {
  if (offset.value < kDynamicHeaderSize || offset.value >= header.file_size)
    return MetadataError::kReference;
  try {
    const auto result = Encoded(file, header, offset, budget);
    if (const auto* failure = std::get_if<MetadataError>(&result)) return *failure;
    const auto& value = *std::get<const EncodedString*>(result);
    return EncodedStringView{value.text, value.utf16_length};
  } catch (const std::bad_alloc&) {
    return MetadataError::kResourceLimit;
  }
}

StringResult ReadStringEntity(const corpus::AbcFile& file, const Header& header,
                              EntityOffset offset, StringBudget budget) {
  if (header.kind != AbcKind::kDynamic || !SupportsStrings(header.profile) ||
      !std::holds_alternative<DynamicLayout>(header.layout))
    return MetadataError::kUnsupportedProfile;
  if (file.Size() != header.file_size || file.CheckReadConsistency())
    return MetadataError::kFileChanged;
  if (offset.value < kDynamicHeaderSize || offset.value >= header.file_size)
    return MetadataError::kReference;
  try {
    const auto encoded = Encoded(file, header, offset, budget);
    if (const auto* failure = std::get_if<MetadataError>(&encoded)) return *failure;
    const auto& raw = *std::get<const EncodedString*>(encoded);
    // After validation every multibyte sequence occupies more bytes than
    // UTF-16 units. ASCII can share a single cached representation, copied
    // directly to the caller's owned UTF-16 string.
    if (raw.text.size() == raw.utf16_length) {
      const auto available = (budget.bytes - raw.storage) / sizeof(char16_t);
      if (raw.utf16_length >= available) return MetadataError::kResourceLimit;
      std::u16string value(raw.text.begin(), raw.text.end());
      if (value.capacity() >= available) return MetadataError::kResourceLimit;
      if (file.CheckReadConsistency()) return MetadataError::kFileChanged;
      return value;
    }
    const auto cached = file.Constants().String(header.profile, offset, [&] {
      return DecodeString(file, raw, budget);
    });
    if (const auto* failure = std::get_if<MetadataError>(&cached)) return *failure;
    const auto& value = *std::get<const DecodedString*>(cached);
    if (value.required_bytes > budget.bytes)
      return MetadataError::kResourceLimit;
    return value.text;
  } catch (const std::bad_alloc&) {
    return MetadataError::kResourceLimit;
  }
}

}  // namespace abcd::abc

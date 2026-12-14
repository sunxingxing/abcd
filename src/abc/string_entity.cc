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
    EntityOffset offset) {
  const auto cached = file.Constants().Encoded(header.profile, offset,
      [&]() -> std::variant<EncodedString, MetadataError> {
        MetadataCursor cursor(file, offset.value, header.file_size);
        EncodedString result{};
        if (header.file_size <= file.Snapshot().size()) {
          auto scanned = ScanMetadataString(&cursor, &result.utf16_length);
          if (const auto* error = std::get_if<MetadataError>(&scanned)) return *error;
          const auto length = std::get<std::size_t>(scanned);
          const auto bytes = file.View(cursor.Position() - length - 1, length);
          result.text = {reinterpret_cast<const char*>(bytes.data()), length};
        } else {
          auto parsed = ReadMetadataString(&cursor, &result.utf16_length);
          if (const auto* error = std::get_if<MetadataError>(&parsed)) return *error;
          auto& text = std::get<std::string>(parsed);
          result.streamed = std::make_unique<std::string>(std::move(text));
          result.text = *result.streamed;
        }
        return result;
      });
  return cached;
}

std::variant<DecodedString, MetadataError> DecodeString(
    const corpus::AbcFile& file, const EncodedString& data) {
  const auto& raw = data.text;
  const auto units = data.utf16_length;
  std::u16string value;
  value.reserve(units);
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
  return DecodedString{std::move(value)};
}
}  // namespace

std::variant<EncodedStringView, MetadataError> ReadEncodedStringEntity(
    const corpus::AbcFile& file, const Header& header, EntityOffset offset) {
  if (offset.value < kDynamicHeaderSize || offset.value >= header.file_size)
    return MetadataError::kReference;
  try {
    const auto result = Encoded(file, header, offset);
    if (const auto* failure = std::get_if<MetadataError>(&result)) return *failure;
    const auto& value = *std::get<const EncodedString*>(result);
    return EncodedStringView{value.text, value.utf16_length};
  } catch (const std::bad_alloc&) {
    return MetadataError::kResourceLimit;
  }
}

StringResult ReadStringEntity(const corpus::AbcFile& file, const Header& header,
                              EntityOffset offset) {
  if (header.kind != AbcKind::kDynamic || !SupportsStrings(header.profile) ||
      !std::holds_alternative<DynamicLayout>(header.layout))
    return MetadataError::kUnsupportedProfile;
  if (file.Size() != header.file_size || file.CheckReadConsistency())
    return MetadataError::kFileChanged;
  if (offset.value < kDynamicHeaderSize || offset.value >= header.file_size)
    return MetadataError::kReference;
  try {
    const auto encoded = Encoded(file, header, offset);
    if (const auto* failure = std::get_if<MetadataError>(&encoded)) return *failure;
    const auto& raw = *std::get<const EncodedString*>(encoded);
    // After validation every multibyte sequence occupies more bytes than
    // UTF-16 units. ASCII can share a single cached representation, copied
    // directly to the caller's owned UTF-16 string.
    if (raw.text.size() == raw.utf16_length) {
      std::u16string value(raw.text.begin(), raw.text.end());
      if (file.CheckReadConsistency()) return MetadataError::kFileChanged;
      return value;
    }
    const auto cached = file.Constants().String(header.profile, offset, [&] {
      return DecodeString(file, raw);
    });
    if (const auto* failure = std::get_if<MetadataError>(&cached)) return *failure;
    const auto& value = *std::get<const DecodedString*>(cached);
    return value.text;
  } catch (const std::bad_alloc&) {
    return MetadataError::kResourceLimit;
  }
}

}  // namespace abcd::abc

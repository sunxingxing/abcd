// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/sendable_fields.h"
#include <new>
#include <stdexcept>
namespace abcd::abc {
std::variant<SendableFields, SendableFieldFailure> DecodeSendableFields(
    const LiteralArray& input) {
  using Error = SendableFieldError;
  std::optional<std::uint32_t> field;
  try {
    const auto require = [&](bool ok, Error kind) {
      if (!ok) throw SendableFieldFailure{kind, field};
    };
    const auto& entries = input.entries;
    constexpr std::size_t kPair = 2;
    require(!entries.empty() && entries.size() % kPair == 1, Error::kShape);
    require(entries.back().tag == LiteralTag::kInteger, Error::kSplit);
    const auto* count = std::get_if<LiteralBits>(&entries.back().value);
    const auto size = (entries.size() - 1) / kPair;
    require(count && count->value <= size && size <= UINT32_MAX, Error::kSplit);
    SendableFields result;
    result.instance_count = static_cast<std::uint32_t>(count->value);
    result.fields.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
      field = static_cast<std::uint32_t>(i);
      const auto& key = entries[i * kPair];
      const auto* name = std::get_if<EntityOffset>(&key.value);
      require(key.tag == LiteralTag::kString && name && name->value >= kDynamicHeaderSize, Error::kKey);
      const auto& mask = entries[i * kPair + 1];
      const auto* bits = std::get_if<LiteralBits>(&mask.value);
      require(mask.tag == LiteralTag::kInteger && bits && bits->value <= UINT8_MAX, Error::kMask);
      result.fields.push_back({key, {static_cast<std::uint8_t>(bits->value)},
          i < result.instance_count ? SendableFieldPlacement::kInstance : SendableFieldPlacement::kStatic});
    }
    return result;
  } catch (const SendableFieldFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return SendableFieldFailure{Error::kResourceLimit, field};
  } catch (const std::length_error&) { return SendableFieldFailure{Error::kResourceLimit, field}; }
}
}

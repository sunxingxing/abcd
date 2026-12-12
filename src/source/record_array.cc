// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_array.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <utility>

namespace abcd::source {
namespace {
class ArrayReader {
 public:
  ArrayReader(const corpus::AbcFile& file, const abc::Header& header,
              const abc::MetadataIndex& index, abc::EntityOffset method)
      : file_(file), header_(header), index_(index), method_(method) {}

  BufferedArrayResult Read(const analysis::BufferedArrayCreation& creation) {
    const auto reference = abc::ResolvePoolReference(
        file_, header_, index_, method_,
        creation.literal,
        abc::PoolEntityKind::kLiteralArray);
    if (const auto* error = std::get_if<abc::MetadataError>(&reference))
      return *error;
    const auto decoded = abc::ReadLiteralArrayView(
        file_, header_, std::get<abc::PoolReference>(reference).offset);
    if (const auto* error = std::get_if<abc::LiteralFailure>(&decoded))
      return *error;
    const auto& entries = std::get<const abc::LiteralArray*>(decoded)->entries;
    result_.elements.reserve(entries.size());
    for (const auto& entry : entries) {
      auto atom = Element(entry);
      if (const auto* error = std::get_if<abc::MetadataError>(&atom))
        return *error;
      if (const auto* error = std::get_if<BufferedArrayError>(&atom))
        return *error;
      result_.elements.push_back(std::get<StaticAtom>(std::move(atom)));
    }
    return std::move(result_);
  }

 private:
  std::variant<StaticAtom, BufferedArrayError, abc::MetadataError> Element(
      const abc::LiteralEntry& entry) const {
    if (entry.tag == abc::LiteralTag::kString) {
      const auto* offset = std::get_if<abc::EntityOffset>(&entry.value);
      if (!offset) return BufferedArrayError::kValue;
      auto text = abc::ReadStringEntity(
          file_, header_, *offset);
      if (const auto* error = std::get_if<abc::MetadataError>(&text))
        return *error;
      return StaticAtom{std::get<std::u16string>(std::move(text))};
    }
    const auto* bits = std::get_if<abc::LiteralBits>(&entry.value);
    if (!bits) return BufferedArrayError::kValue;
    switch (entry.tag) {
      case abc::LiteralTag::kNull:
        return StaticAtom{StaticNull{}};
      case abc::LiteralTag::kBoolean:
        if (bits->value > 1) return BufferedArrayError::kValue;
        return StaticAtom{bits->value == 1};
      case abc::LiteralTag::kInteger:
        if (bits->value > UINT32_MAX) return BufferedArrayError::kValue;
        return StaticAtom{std::bit_cast<std::int32_t>(
            static_cast<std::uint32_t>(bits->value))};
      case abc::LiteralTag::kFloat: {
        if (bits->value > UINT32_MAX) return BufferedArrayError::kValue;
        const auto value = std::bit_cast<float>(
            static_cast<std::uint32_t>(bits->value));
        return StaticAtom{StaticFloat{std::bit_cast<std::uint64_t>(
            static_cast<double>(value))}};
      }
      case abc::LiteralTag::kDouble:
        return StaticAtom{StaticFloat{bits->value}};
      default:
        return BufferedArrayError::kValue;
    }
  }
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  abc::EntityOffset method_;
  BufferedArray result_;
};
}  // namespace

BufferedArrayResult ReadBufferedArray(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const analysis::BufferedArrayCreation& creation) {
  try {
    return ArrayReader(file, header, index, method)
        .Read(creation);
  } catch (const std::bad_alloc&) {
    return BufferedArrayError::kResourceLimit;
  } catch (const std::length_error&) {
    return BufferedArrayError::kResourceLimit;
  }
}
BufferedArrayResult ReadBufferedArray(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const abc::DecodedInstruction& instruction) {
  const auto lifted = analysis::LiftArrayCreation(instruction);
  const auto* creation = std::get_if<analysis::BufferedArrayCreation>(&lifted);
  if (!creation) return BufferedArrayError::kInstruction;
  return ReadBufferedArray(file, header, index, method, *creation);
}
}  // namespace abcd::source

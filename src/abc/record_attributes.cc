// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/record_attributes.h"

#include <algorithm>
#include <iterator>
#include <new>
#include <span>

#include "abcd/corpus/abc_file.h"
#include "constant_pool_cache.h"
#include "metadata_cursor.h"

namespace abcd::abc {
namespace {
// JSPandaFile::JSRecordInfo defaults for the two optional metadata pointers.
constexpr std::uint32_t kNoModule = UINT32_MAX;
constexpr std::uint32_t kNoRequestPhases = 0;
enum class RecordField {
  kOther,
  kCommonJs,
  kJson,
  kModule,
  kShared,
  kAwait,
  kPhases
};

RecordField DecodeName(std::u16string_view name) {
  // External schema boundary from JSPandaFile constants, not semantic string
  // dispatch on generated code or IR. Everything after this mapping is typed.
  if (name == u"isCommonjs") return RecordField::kCommonJs;
  if (name == u"jsonFileContent") return RecordField::kJson;
  if (name == u"moduleRecordIdx") return RecordField::kModule;
  if (name == u"isSharedModule") return RecordField::kShared;
  if (name == u"hasTopLevelAwait") return RecordField::kAwait;
  if (name == u"moduleRequestPhaseIdx") return RecordField::kPhases;
  return RecordField::kOther;
}

bool Supported(ProfileId profile) {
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

std::optional<AttributeError> CheckWordType(const corpus::AbcFile& file,
                                            const Header& header,
                                            const MetadataIndex& index,
                                            const FieldInfo& field) {
  const auto it = std::upper_bound(
      index.regions.begin(), index.regions.end(), field.offset.value,
      [](std::uint32_t value, const IndexRegion& region) {
        return value < region.start;
      });
  if (it == index.regions.begin()) return AttributeError::kTypeReference;
  const auto& region = *std::prev(it);
  if (field.offset.value >= region.end) return AttributeError::kTypeReference;
  const auto result = ReadPoolSlot(file, header, region.classes, PoolIndex{field.type_index.value});
  const auto* encoding = std::get_if<std::uint32_t>(&result);
  if (!encoding) return AttributeError::kTypeReference;
  // types.yaml codes minus U1 code, per Type::GetFieldEncoding. These VALUE
  // encodings hold offsets to U64 storage, incompatible with GetValue<U32>.
  enum class WideType : std::uint32_t { kF64 = 8, kI64 = 9, kU64 = 10 };
  switch (static_cast<WideType>(*encoding)) {
    case WideType::kF64:
    case WideType::kI64:
    case WideType::kU64:
      return AttributeError::kWideValue;
  }
  return std::nullopt;
}
}  // namespace

PackagingResult DetectFilePackaging(const corpus::AbcFile& file,
                                    const Header& header,
                                    const MetadataIndex& index) {
  if (header.kind != AbcKind::kDynamic || !Supported(header.profile) ||
      !std::holds_alternative<DynamicLayout>(header.layout))
    return AttributeFailure{
        AttributeError::kUnsupportedProfile, {}, std::nullopt};
  if (file.Size() != header.file_size || file.CheckReadConsistency())
    return AttributeFailure{AttributeError::kFileChanged, {}, std::nullopt};
  FilePackaging packaging = FilePackaging::kBundle;
  for (const auto& field : index.fields) {
    const auto name =
        ReadStringEntity(file, header, field.name_offset);
    if (const auto* error = std::get_if<MetadataError>(&name))
      return AttributeFailure{AttributeError::kName, field.offset, *error};
    const auto kind = DecodeName(std::get<std::u16string>(name));
    if (kind == RecordField::kCommonJs || kind == RecordField::kModule) {
      packaging = FilePackaging::kMerged;
      break;
    }
  }
  if (file.CheckReadConsistency())
    return AttributeFailure{AttributeError::kFileChanged, {}, std::nullopt};
  return packaging;
}

AttributeResult ReadMergedRecordAttributes(const corpus::AbcFile& file,
                                           const Header& header,
                                           const MetadataIndex& index,
                                           const RecordInfo& record) {
  const auto fail = [](AttributeError kind, EntityOffset field) {
    return AttributeFailure{kind, field, std::nullopt};
  };
  if (header.kind != AbcKind::kDynamic || !Supported(header.profile) ||
      !std::holds_alternative<DynamicLayout>(header.layout))
    return fail(AttributeError::kUnsupportedProfile, record.offset);
  if (file.Size() != header.file_size || file.CheckReadConsistency())
    return fail(AttributeError::kFileChanged, record.offset);
  if (record.first_field > index.fields.size() ||
      record.field_count > index.fields.size() - record.first_field)
    return fail(AttributeError::kFieldRange, record.offset);
  RecordAttributes attributes;
  for (const auto& field :
       std::span(index.fields)
           .subspan(record.first_field, record.field_count)) {
    if (field.owner_offset != record.offset)
      return fail(AttributeError::kOwnerMismatch, field.offset);
    const auto name =
        ReadStringEntity(file, header, field.name_offset);
    if (const auto* error = std::get_if<MetadataError>(&name))
      return AttributeFailure{AttributeError::kName, field.offset, *error};
    const auto kind = DecodeName(std::get<std::u16string>(name));
    if (kind == RecordField::kOther) {
      // OpenHarmony v7 JSPandaFile::PACKAGE_NAME stores the package in
      // the field name itself. Like the VM, take the last nonempty suffix.
      constexpr std::u16string_view prefix = u"pkgName@";
      const std::u16string_view field_name = std::get<std::u16string>(name);
      if (field_name.starts_with(prefix) && field_name.size() > prefix.size())
        attributes.package_name = field_name.substr(prefix.size());
      continue;
    }
    if (!field.value) return fail(AttributeError::kMissingValue, field.offset);
    if (field.value->encoding == FieldValueEncoding::kWord) {
      if (const auto error = CheckWordType(file, header, index, field))
        return fail(*error, field.offset);
    }
    const auto bits = field.value->bits;
    std::optional<EntityOffset>* target = nullptr;
    switch (kind) {
      case RecordField::kOther:
        break;
      case RecordField::kCommonJs:
        attributes.common_js = bits != 0;
        break;
      case RecordField::kShared:
        attributes.shared = bits != 0;
        break;
      case RecordField::kAwait:
        attributes.top_level_await = bits != 0;
        break;
      case RecordField::kModule:
        if (bits == kNoModule) {
          attributes.module.reset();
          break;
        }
        target = &attributes.module;
        break;
      case RecordField::kJson:
        target = &attributes.json_content;
        break;
      case RecordField::kPhases:
        if (bits == kNoRequestPhases) {
          attributes.request_phases.reset();
          break;
        }
        target = &attributes.request_phases;
        break;
    }
    if (target) {
      if (bits < kDynamicHeaderSize || bits >= header.file_size)
        return fail(AttributeError::kReference, field.offset);
      *target = EntityOffset{bits};
    }
  }
  if (file.CheckReadConsistency())
    return fail(AttributeError::kFileChanged, record.offset);
  return attributes;
}

AttributeResult ReadBundleRecordAttributes(const corpus::AbcFile& file,
                                           const Header& header,
                                           const MetadataIndex& index,
                                           BundleDescriptor descriptor) {
  const auto fail = [](AttributeError kind, EntityOffset field) {
    return AttributeFailure{kind, field, std::nullopt};
  };
  if (header.kind != AbcKind::kDynamic || !Supported(header.profile) ||
      !std::holds_alternative<DynamicLayout>(header.layout))
    return fail(AttributeError::kUnsupportedProfile, {});
  if (file.Size() != header.file_size || file.CheckReadConsistency())
    return fail(AttributeError::kFileChanged, {});
  RecordAttributes attributes;
  attributes.common_js = false;
  attributes.shared = false;
  attributes.top_level_await = false;
  const auto* exact = std::get_if<std::string_view>(&descriptor);
  const bool anonymous = std::holds_alternative<AnonymousBundleBuffer>(descriptor);
  const bool conditional = std::holds_alternative<ConditionalBundleModule>(descriptor);
  for (const auto& record : index.records) {
    // External class-name schema of InitializeUnMergedPF. Field enumeration
    // does not short-circuit: the last non-excluded value in this class wins.
    // With no descriptor a whole class can be excluded, exposing a later
    // class. Check every field across classes before offering a candidate.
    if ((!attributes.module || conditional) && record.descriptor == "L_ESModuleRecord;") {
      if (record.first_field > index.fields.size() ||
          record.field_count > index.fields.size() - record.first_field)
        return fail(AttributeError::kFieldRange, record.offset);
      if (record.field_count && !anonymous && !conditional && (!exact || exact->empty()))
        return fail(AttributeError::kDescriptorRequired, record.offset);
      for (const auto& field :
           std::span(index.fields)
               .subspan(record.first_field, record.field_count)) {
        if (field.owner_offset != record.offset)
          return fail(AttributeError::kOwnerMismatch, field.offset);
        const auto name = ReadEncodedStringEntity(file, header, field.name_offset);
        if (const auto* error = std::get_if<MetadataError>(&name))
          return AttributeFailure{AttributeError::kName, field.offset, *error};
        // Pinned VM compares a MUTF-8 byte view whose length is utf16_length.
        // Do not normalize or replace this with decoded Unicode comparison.
        const auto& spelling = std::get<EncodedStringView>(name);
        const auto key = spelling.text.substr(0, spelling.utf16_length);
        if (exact && key == *exact) continue;
        // OpenPandaFileFromMemory names an unnamed buffer with to_string(hash).
        // Admit a field only when its comparison has the same result for every hash.
        if (anonymous && !key.empty() && std::ranges::all_of(key, [](char byte) {
              return byte >= '0' && byte <= '9';
            }))
          return fail(AttributeError::kDescriptorRequired, field.offset);
        if (!field.value)
          return fail(AttributeError::kMissingValue, field.offset);
        if (field.value->encoding == FieldValueEncoding::kWord) {
          if (const auto error = CheckWordType(file, header, index, field))
            return fail(*error, field.offset);
        }
        const auto bits = field.value->bits;
        if (bits == kNoModule) {
          if (conditional) return fail(AttributeError::kDescriptorRequired, field.offset);
          attributes.module.reset();
        } else {
          if (bits < kDynamicHeaderSize || bits >= header.file_size)
            return fail(AttributeError::kReference, field.offset);
          if (conditional && attributes.module && attributes.module->value != bits)
            return fail(AttributeError::kDescriptorRequired, field.offset);
          attributes.module = EntityOffset{bits};
        }
      }
    }
    if (record.descriptor == "L_CommonJsRecord;") attributes.common_js = true;
    if (record.descriptor == "isSharedModule") attributes.shared = true;
    if (record.descriptor == "L_HasTopLevelAwait;")
      attributes.top_level_await = true;
  }
  if (file.CheckReadConsistency()) return fail(AttributeError::kFileChanged, {});
  return attributes;
}

}  // namespace abcd::abc

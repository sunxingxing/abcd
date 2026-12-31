// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <vector>

#include "abcd/corpus/abc_file.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/record_source.h"
#include "abcd/analysis/method_roles.h"
#include "../../../src/source/commonjs_carry.h"

namespace {
void Check(bool condition) {
  if (!condition) std::abort();
}
void Word(std::vector<std::uint8_t>& bytes, std::size_t offset,
          std::uint32_t value) {
  for (unsigned i = 0; i < sizeof(value); ++i)
    bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
void String(std::vector<std::uint8_t>& bytes, std::size_t offset,
            std::string_view value) {
  Check(value.size() < 64);
  bytes[offset++] = static_cast<std::uint8_t>(value.size() * 2 + 1);
  std::copy(value.begin(), value.end(), bytes.begin() + offset);
}
}  // namespace

int main() {
  using namespace abcd;
  constexpr std::uint32_t kTypeTable = 200;
  constexpr std::uint32_t kRecord = 500;
  constexpr std::uint32_t kModule = 420;
  constexpr std::uint32_t kRequest = 560;
  std::vector<std::uint8_t> bytes(640);
  String(bytes, abc::kDynamicHeaderSize, "moduleRecordIdx");
  String(bytes, 90, "isCommonjs");
  String(bytes, 112, "isSharedModule");
  String(bytes, 144, "hasTopLevelAwait");
  String(bytes, kRequest, "./dependency.mjs");
  bytes[kTypeTable] = 5;
  Word(bytes, kModule + 4, 1);
  Word(bytes, kModule + 8, kRequest);
  char path[] = "/tmp/abcd-record-module-XXXXXX";
  const int fd = mkstemp(path);
  Check(fd >= 0);
  Check(write(fd, bytes.data(), bytes.size()) ==
        static_cast<ssize_t>(bytes.size()));
  Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  Check(std::holds_alternative<std::unique_ptr<corpus::AbcFile>>(opened));
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({250, 600, {1, kTypeTable}, {}, {}, {}});
  abc::RecordInfo record;
  record.offset = {kRecord};
  record.field_count = 1;
  index.fields.push_back({{300}, record.offset,
                          {abc::kDynamicHeaderSize}, {}, 0,
                          abc::FieldValue{abc::FieldValueEncoding::kSignedLeb,
                                          kModule}});
  auto read = [&] {
    return source::ReadRecordModuleContext(
        file, header, index, record, abc::FilePackaging::kMerged);
  };
  const auto result = read();
  const auto& context = std::get<source::RecordModuleContext>(result);
  Check(context.record() == record.offset);
  Check(context.Attributes(file, record.offset) && !context.Attributes(file, record.offset)->shared);
  Check(!context.Attributes(file, {kRecord + 1}));
  Check(context.OrdinarySynchronous(file, record.offset));
  Check(!context.OrdinarySynchronous(file, {kRecord + 1}));
  Check(context.ForOwner(file, record.offset) != nullptr);
  Check(context.ForOwner(file, {kRecord + 1}) == nullptr);
  Check(context.ForOwner(file, record.offset)->requests[0].value == kRequest);
  const auto lookup_result = abc::MethodLookup::Build(index.methods);
  const auto& lookup = std::get<abc::MethodLookup>(lookup_result);
  const auto roles_result = analysis::MethodRoleIndex::Build(
      file, header, index, lookup);
  const auto& roles = std::get<analysis::MethodRoleIndex>(roles_result);
  // The empty method inventory has no valid record entry: the value-tree
  // record route reports a typed entry failure without fabricating metadata.
  const source::RouteInputIdentity identity{};
  const auto missing_entry = source::BuildRecordSource(file, header, index,
      lookup, record, context, roles, identity);
  const auto* entry_failure =
      std::get_if<source::RecordProgramFailure>(&missing_entry);
  Check(entry_failure &&
        entry_failure->kind == source::RecordProgramError::kEntry);
  auto second_opened = corpus::AbcFile::Open(path);
  Check(std::holds_alternative<std::unique_ptr<corpus::AbcFile>>(second_opened));
  const auto& second = *std::get<std::unique_ptr<corpus::AbcFile>>(second_opened);
  Check(context.ForOwner(second, record.offset) == nullptr);
  Check(!context.OrdinarySynchronous(second, record.offset));
  Check(!context.Attributes(second, record.offset));
  std::shared_ptr<const abc::ModuleInfo> retained;
  {
    const auto temporary = read();
    retained = std::get<source::RecordModuleContext>(temporary)
                   .ForOwner(file, record.offset);
  }
  Check(retained && retained->requests[0].value == kRequest);
  for (const std::uint32_t name : {112U,144U}) {
    index.fields.push_back({{310}, record.offset, {name}, {}, 0,
        abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, 1}});
    record.field_count = 2;
    const auto restricted = read();
    Check(!std::get<source::RecordModuleContext>(restricted).OrdinarySynchronous(file,record.offset));
    index.fields.pop_back(); record.field_count = 1;
  }
  index.fields.push_back({{310}, record.offset, {90}, {}, 0,
                          abc::FieldValue{abc::FieldValueEncoding::kSignedLeb,
                                          1}});
  record.field_count = 2;
  const auto common_js = read();
  Check(std::get<source::RecordModuleError>(
            std::get<source::RecordModuleFailure>(common_js).reason) ==
        source::RecordModuleError::kCommonJs);
  index.fields[0].value->bits = UINT32_MAX;
  const auto common_js_only = read();
  const auto& common_js_context = std::get<source::RecordModuleContext>(common_js_only);
  Check(!common_js_context.ForOwner(file, record.offset));
  Check(!common_js_context.OrdinarySynchronous(file, record.offset));
  Check(common_js_context.Attributes(file, record.offset)->common_js == true);
  const source::FunctionContext loader(source::EntryTreeContext{
      identity, {0}, {320}, {}, source::RecordEntryKind::kCommonJs});
  const source::FunctionContext module(source::EntryTreeContext{
      identity, {0}, {320}, {}, source::RecordEntryKind::kModule});
  auto legacy = identity;
  legacy.contract = source::SourceContract::kLanguageSourceV7;
  const source::FunctionContext old_loader(source::EntryTreeContext{
      legacy, {0}, {320}, {}, source::RecordEntryKind::kCommonJs});
  Check(source::CommonJsCarryRoot(&loader, &common_js_context, file, record.offset));
  Check(!source::CommonJsCarryRoot(&loader, &common_js_context, second, record.offset));
  Check(!source::CommonJsCarryRoot(&loader, &common_js_context, file, {kRecord + 1}));
  Check(!source::CommonJsCarryRoot(&loader, &context, file, record.offset));
  Check(!source::CommonJsCarryRoot(&module, &common_js_context, file, record.offset));
  Check(!source::CommonJsCarryRoot(&old_loader, &common_js_context, file, record.offset));
  Check(!source::CommonJsCarryRoot(nullptr, &common_js_context, file, record.offset));
  Check(!source::CommonJsCarryRoot(&loader, nullptr, file, record.offset));
  index.fields[0].value->bits = kModule;
  record.field_count = 1;
  index.fields.pop_back();
  index.fields[0].value->bits = UINT32_MAX;
  const auto absent = read();
  Check(std::get<source::RecordModuleContext>(absent)
            .ForOwner(file, record.offset) == nullptr);
  index.fields[0].value->bits = 639;
  const auto malformed = read();
  Check(std::holds_alternative<abc::ModuleFailure>(
      std::get<source::RecordModuleFailure>(malformed).reason));
  index.fields[0].value->bits = kModule;
  index.fields[0].owner_offset = {kRecord + 1};
  const auto foreign = read();
  Check(std::holds_alternative<abc::AttributeFailure>(
      std::get<source::RecordModuleFailure>(foreign).reason));
  abc::MetadataIndex bundle;
  abc::RecordInfo entry_record;
  entry_record.offset = {kRecord};
  entry_record.method_count = 1;
  abc::MethodInfo entry_method;
  entry_method.owner_offset = entry_record.offset;
  entry_method.name = abc::kDefaultEntryMethod;
  entry_method.code = abc::CodeInfo{};
  bundle.records.push_back(entry_record);
  bundle.methods.push_back(entry_method);
  abc::RecordInfo auxiliary;
  auxiliary.offset = {kRecord + 1};
  bundle.records.push_back(auxiliary);
  auto read_bundle = [&](const auto& owner, const auto& entry,
                         abc::BundleDescriptor descriptor = {}) {
    return source::ReadRecordModuleContext(file, header, bundle, owner,
        abc::FilePackaging::kBundle, &entry, descriptor);
  };
  const auto bundle_entry = source::BundleSourceEntry::Find(bundle);
  const auto script = read_bundle(entry_record, bundle_entry);
  const auto& script_context = std::get<source::RecordModuleContext>(script);
  Check(script_context.Attributes(file, entry_record.offset)->common_js == false);
  Check(!script_context.ForOwner(file, entry_record.offset));
  const auto metadata = read_bundle(auxiliary, bundle_entry);
  Check(!std::get<source::RecordModuleContext>(metadata)
             .Attributes(file, auxiliary.offset)->common_js.has_value());

  auto module_record = auxiliary;
  module_record.descriptor = "L_ESModuleRecord;";
  module_record.field_count = 1;
  bundle.records.back() = module_record;
  bundle.fields.push_back({{300}, module_record.offset, {kRequest}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, kModule}});
  const auto undecided = read_bundle(entry_record, bundle_entry);
  Check(std::get<abc::AttributeFailure>(std::get<source::RecordModuleFailure>(undecided).reason).kind ==
        abc::AttributeError::kDescriptorRequired);
  const auto bundle_module = read_bundle(entry_record, bundle_entry, "bundle.abc");
  Check(std::get<source::RecordModuleContext>(bundle_module)
            .ForOwner(file, entry_record.offset)->requests[0].value == kRequest);
  const auto unnamed = read_bundle(entry_record, bundle_entry, abc::AnonymousBundleBuffer{});
  Check(std::get<source::RecordModuleContext>(unnamed)
            .ForOwner(file, entry_record.offset)->requests[0].value == kRequest);
  const auto unnamed_auxiliary = read_bundle(module_record, bundle_entry, abc::AnonymousBundleBuffer{});
  Check(!std::get<source::RecordModuleContext>(unnamed_auxiliary).ForOwner(file, module_record.offset));
  const auto excluded = read_bundle(entry_record, bundle_entry, "./dependency.mjs");
  Check(!std::get<source::RecordModuleContext>(excluded).ForOwner(file, entry_record.offset));

  auto other_entry = entry_method;
  other_entry.owner_offset = {kRecord + 2};
  bundle.methods.push_back(other_entry);
  const auto ambiguous = source::BundleSourceEntry::Find(bundle);
  const auto duplicate = read_bundle(entry_record, ambiguous);
  Check(std::get<source::RecordModuleError>(std::get<source::RecordModuleFailure>(duplicate).reason) ==
        source::RecordModuleError::kBundleOwnership);
  const auto foreign_entry = source::BundleSourceEntry::Find(index);
  const auto wrong = read_bundle(entry_record, foreign_entry);
  Check(std::get<source::RecordModuleError>(std::get<source::RecordModuleFailure>(wrong).reason) ==
        source::RecordModuleError::kBundleOwnership);
  Check(unlink(path) == 0);
}

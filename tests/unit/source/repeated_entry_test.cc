// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/instruction.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/record_source.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>

namespace {
using namespace abcd;
using test::Check;
using O = abc::Opcode;
constexpr std::uint8_t Op(O opcode) { return static_cast<std::uint8_t>(opcode); }

struct TemporaryFixture {
  std::filesystem::path directory = std::filesystem::temp_directory_path() /
      ("abcd-repeated-entry-" + std::to_string(std::random_device{}()));
  TemporaryFixture() { Check(std::filesystem::create_directory(directory)); }
  ~TemporaryFixture() {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }
};

enum class Example { kLoop, kStrict, kOtherEntry, kExtraSlot, kNonString };
source::RecordSourceResult Build(Example example, bool family) {
  std::vector<std::uint8_t> bytes(2048);
  const auto word = [&](std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
  };
  const auto text = [&](std::size_t offset, std::string_view value) {
    bytes[offset] = static_cast<std::uint8_t>(value.size() * 2 + 1);
    std::copy(value.begin(), value.end(), bytes.begin() + offset + 1);
  };
  text(100, "moduleRecordIdx");
  text(140, "isSharedModule");
  text(180, "@ohos:events.emitter");
  text(224, "nextValue");
  text(256, "answer");
  bytes[320] = 5;
  word(340, 224); word(344, 256);
  // One eager named import and no exports.
  word(1028, 1); word(1032, 180);
  word(1036, 1); word(1040, 224); word(1044, 224);
  constexpr auto guard = static_cast<std::uint16_t>(O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
  const auto low = static_cast<std::uint8_t>(guard);
  const auto high = static_cast<std::uint8_t>(guard >> 8);
  // The first dispatch always selects the allocation. Later iterations
  // test the external call's real return value and may allocate again.
  std::vector<std::uint8_t> body{
      Op(O::kSTA_V8), 0,
      Op(O::kLDEXTERNALMODULEVAR_IMM8), 0, low, high, 0, 0, Op(O::kCALLARG0_IMM8), 0,
      Op(O::kLDA_V8), 0, Op(O::kLDAI_IMM32), 7, 0, 0, 0, Op(O::kSTA_V8), 1,
      Op(O::kJMP_IMM8), 12,
      Op(O::kLDEXTERNALMODULEVAR_IMM8), 0, low, high, 0, 0, Op(O::kCALLARG0_IMM8), 1,
      Op(O::kSTA_V8), 1,
      Op(O::kLDAI_IMM32), 7, 0, 0, 0, Op(O::kSTRICTNOTEQ_IMM8_V8), 2, 1,
      Op(O::kJEQZ_IMM8), 5,
      Op(O::kLDA_V8), 0, Op(O::kRETURNUNDEFINED),
      Op(O::kLDA_V8), 0, Op(O::kNEWLEXENV_IMM8), 1, Op(O::kLDA_STR_ID16), 1, 0,
      Op(O::kSTLEXVAR_IMM4_IMM4), 0, Op(O::kJMP_IMM8), 224};
  if (example == Example::kOtherEntry) body[13] = 8;
  if (example == Example::kExtraSlot) body[47] = 2;
  if (example == Example::kNonString) {
    body[48] = Op(O::kLDTRUE);
    body[49] = body[50] = Op(O::kNOP);
  }
  abc::MetadataIndex index;
  index.regions.push_back({400, 1000, {1, 320}, {2, 340}, {}, {}});
  abc::RecordInfo record;
  record.descriptor = "L&demo/Entry&;";
  record.offset = {512};
  record.field_count = 2;
  record.method_count = 1;
  index.records.push_back(record);
  index.fields.push_back({{700}, record.offset, {100}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, 1024}});
  index.fields.push_back({{701}, record.offset, {140}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, false}});
  abc::MethodInfo entry;
  entry.offset = {600};
  entry.owner_offset = record.offset;
  entry.name = "func_main_0";
  entry.name_utf16_length = entry.name.size();
  bytes[1196] = 2;  // locals
  bytes[1197] = 3;  // ABI arguments
  bytes[1198] = static_cast<std::uint8_t>(body.size());
  std::copy(body.begin(), body.end(), bytes.begin() + 1200);
  entry.code = abc::CodeInfo{{1196}, {1200}, 2, 3, bytes[1198], 0};
  index.methods.push_back(entry);
  TemporaryFixture fixture;
  const auto path = fixture.directory / "loop.abc";
  std::ofstream output(path, std::ios::binary);
  output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  output.close();
  Check(output.good());
  const auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.version = {12, 0, 6, 0};
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  const auto context = std::get<source::RecordModuleContext>(source::ReadRecordModuleContext(
      *file, header, index, record, abc::FilePackaging::kMerged));
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<analysis::MethodRoleIndex>(analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  source::RouteInputIdentity identity;
  identity.profile = header.profile;
  identity.abc_version = header.version;
  identity.file_size = header.file_size;
  identity.contract = example == Example::kStrict ? source::SourceContract::kLanguageSourceV9 :
      source::SourceContract::kLanguageSourceV10;
  if (family) {
    const auto functions = std::get<analysis::FunctionCreationSites>(
        analysis::FunctionCreationSites::Build(*file, header, index, lookup));
    const auto classes = std::get<analysis::ClassMethodSites>(
        analysis::ClassMethodSites::Build(*file, header, index, lookup));
    return source::BuildRecordSource(*file, header, index, lookup, record, context, roles, identity,
        &functions, &classes);
  }
  return source::BuildRecordSource(*file, header, index, lookup, record, context, roles, identity);
}
}  // namespace

void CheckRoute(bool family) {
  for (auto example : {Example::kStrict, Example::kOtherEntry, Example::kExtraSlot, Example::kNonString}) {
    const auto rejected = Build(example, family);
    Check(!std::holds_alternative<source::PrintedSource>(rejected));
  }
  const auto result = Build(Example::kLoop, family);
  Check(std::holds_alternative<source::PrintedSource>(result));
  const auto& printed = std::get<source::PrintedSource>(result);
  const auto text = printed.text.View();
  const auto initial = text.find("nextValue()");
  // The first dispatch enters the initializer directly. Each subsequent
  // call observes that assignment and its real result controls re-entry.
  const auto loop = text.find("while (", initial);
  const auto update = text.find("nextValue()", initial + 1);
  const auto condition = text.find("= \"answer\", nextValue() === 7) {", loop);
  Check(initial != text.npos && initial < loop && loop < condition && condition < update);
  Check(update != text.npos && text.find("nextValue()", update + 1) == text.npos);
  Check(text.find("= \"answer\"") == condition);
  Check(printed.approximate && !printed.incomplete);
  Check(text.find("APPROXIMATE: repeated entry frame allocation at PC 46") != text.npos);
}

int main() {
  CheckRoute(false);
  CheckRoute(true);
}

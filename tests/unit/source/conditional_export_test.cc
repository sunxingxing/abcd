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
      ("abcd-conditional-export-" + std::to_string(std::random_device{}()));
  TemporaryFixture() { Check(std::filesystem::create_directory(directory)); }
  ~TemporaryFixture() {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }
};

enum class Example { kLoop, kStrict, kLocalRead, kSelfImport, kShared, kNestedRead, kNestedWrite, kSelf };
source::RecordSourceResult Build(Example example) {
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
  text(180, example == Example::kSelfImport ? "@normalized:N&demo&&demo/Entry&" : "@ohos:events.emitter");
  text(224, "nextValue");
  text(256, "answer");
  text(288, "default");
  bytes[320] = 5;
  word(340, 224); word(344, 256);
  // Single import and single live default export.
  word(1028, 1); word(1032, 180);
  word(1036, 1); word(1040, 224); word(1044, 224);
  word(1054, 1); word(1058, 256); word(1062, 288);
  constexpr auto guard = static_cast<std::uint16_t>(O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
  const auto low = static_cast<std::uint8_t>(guard);
  const auto high = static_cast<std::uint8_t>(guard >> 8);
  std::vector<std::uint8_t> body{Op(O::kLDEXTERNALMODULEVAR_IMM8), 0, low, high, 0, 0,
      Op(O::kCALLARG0_IMM8), 0, Op(O::kJEQZ_IMM8), 6, Op(O::kSTMODULEVAR_IMM8), 0,
      Op(O::kJMP_IMM8), 244};
  if (example == Example::kLocalRead)
    body.insert(body.end(), {Op(O::kLDLOCALMODULEVAR_IMM8), 0, low, high, 1, 0});
  if (example == Example::kSelf) body.push_back(Op(O::kLDFUNCTION));
  body.push_back(Op(O::kRETURNUNDEFINED));
  abc::MetadataIndex index;
  index.regions.push_back({400, 1000, {1, 320}, {2, 340}, {}, {}});
  abc::RecordInfo record;
  record.descriptor = "L&demo/Entry&;";
  record.offset = {512};
  record.field_count = 2;
  record.method_count = example == Example::kNestedRead || example == Example::kNestedWrite ? 2 : 1;
  index.records.push_back(record);
  index.fields.push_back({{700}, record.offset, {100}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, 1024}});
  index.fields.push_back({{701}, record.offset, {140}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, example == Example::kShared}});
  const auto method = [&](std::uint32_t offset, std::string name, std::uint32_t code,
                          const std::vector<std::uint8_t>& instructions) {
    abc::MethodInfo item;
    item.offset = {offset};
    item.owner_offset = record.offset;
    item.name = std::move(name);
    item.name_utf16_length = item.name.size();
    bytes[code - 3] = 3;
    bytes[code - 2] = static_cast<std::uint8_t>(instructions.size());
    std::copy(instructions.begin(), instructions.end(), bytes.begin() + code);
    item.code = abc::CodeInfo{{code - 4}, {code}, 0, 3, bytes[code - 2], 0};
    index.methods.push_back(item);
  };
  method(600, "func_main_0", 1200, body);
  if (example == Example::kNestedRead) method(640, "reader", 1300,
      {Op(O::kLDLOCALMODULEVAR_IMM8), 0, low, high, 1, 0, Op(O::kRETURN)});
  if (example == Example::kNestedWrite) method(640, "writer", 1300,
      {Op(O::kLDTRUE), Op(O::kSTMODULEVAR_IMM8), 0, Op(O::kRETURNUNDEFINED)});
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
  return source::BuildRecordSource(*file, header, index, lookup, record, context, roles, identity);
}
}  // namespace

int main() {
  auto result = Build(Example::kLoop);
  Check(std::holds_alternative<source::PrintedSource>(result));
  const auto& printed = std::get<source::PrintedSource>(result);
  Check(printed.approximate && !printed.incomplete);
  const auto text = printed.text.View();
  const auto declaration = text.find("let answer;");
  const auto loop = text.find("while (");
  const auto call = text.find("nextValue()");
  const auto write = text.find("answer = ");
  const auto exit = text.find('}', loop);
  Check(text.find("undefined") < declaration && text.find("TDZ") < declaration);
  Check(declaration < loop && loop < call && call < write && write < exit);
  Check(exit < text.find("export { answer as default };") && text.find("answer = ", write + 1) == text.npos);
  for (auto mode : {Example::kStrict, Example::kLocalRead, Example::kSelfImport, Example::kShared,
                    Example::kNestedRead, Example::kNestedWrite, Example::kSelf})
    Check(!std::holds_alternative<source::PrintedSource>(Build(mode)));
}

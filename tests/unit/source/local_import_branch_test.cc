// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/local_import_branch.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>

namespace {
using namespace abcd;
using O = abc::Opcode;
using test::Check;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint8_t Op(O code) { return static_cast<std::uint8_t>(code); }

struct TemporaryPool {
  std::filesystem::path directory = std::filesystem::temp_directory_path() /
      ("abcd-import-branch-" + std::to_string(std::random_device{}()));
  TemporaryPool() { Check(std::filesystem::create_directory(directory)); }
  ~TemporaryPool() {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }
};

enum class Producer { kLeaf, kCopies, kUnknown, kDepends, kRewrite, kShared, kDuplicate, kExtraMethod, kNegative };
bool Project(abc::MethodBody& body, Producer variant = Producer::kLeaf) {
  Bytes bytes(1024);
  const auto word = [&](std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
  };
  const auto text = [&](std::size_t offset, std::string_view value) {
    bytes[offset] = static_cast<std::uint8_t>(value.size() * 2 + 1);
    std::copy(value.begin(), value.end(), bytes.begin() + offset + 1);
  };
  text(60, "moduleRecordIdx");
  text(112, "isSharedModule");
  text(140, "@package:&flag&");
  text(164, "x");
  bytes[200] = 5;
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({250, 600, {1, 200}, {}, {}, {}});
  const auto record = [&](std::uint32_t offset, std::string descriptor, std::uint32_t module, bool shared) {
    abc::RecordInfo owner;
    owner.offset = {offset};
    owner.descriptor = std::move(descriptor);
    owner.first_field = index.fields.size();
    owner.field_count = 2;
    owner.first_method = index.methods.size();
    owner.method_count = 1;
    index.fields.push_back({{offset + 1}, owner.offset, {60}, {}, 0,
        abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, module}});
    index.fields.push_back({{offset + 2}, owner.offset, {112}, {}, 0,
        abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, shared}});
    index.records.push_back(owner);
    abc::MethodInfo method;
    method.offset = {offset + 3};
    method.owner_offset = owner.offset;
    index.methods.push_back(method);
  };
  record(500, "L&consumer&;", 640, false);
  record(520, "L&flag&;", 720, variant == Producer::kShared);
  if (variant == Producer::kDuplicate) record(540, "L&flag&;", 720, false);
  if (variant == Producer::kExtraMethod) {
    ++index.records[1].method_count;
    auto extra = index.methods[1];
    extra.offset = {524};
    index.methods.push_back(extra);
  }
  // One eager import x and one leaf export x.
  word(644, 1); word(648, 140);
  word(652, 1); word(656, 164); word(660, 164);
  const bool depends = variant == Producer::kDepends;
  if (depends) { word(724, 1); word(728, 140); }
  const auto exports = depends ? 740 : 736;
  word(exports, 1); word(exports + 4, 164); word(exports + 8, 164);
  Bytes code{Op(O::kLDAI_IMM32), 1, 0, 0, 0, Op(O::kSTMODULEVAR_IMM8), 0};
  if (variant == Producer::kCopies)
    code.insert(code.begin() + 5, {Op(O::kSTA_V8), 0, Op(O::kLDUNDEFINED), Op(O::kLDA_V8), 0});
  if (variant == Producer::kUnknown) code.insert(code.begin() + 5, {Op(O::kLDA_V8), 1});
  if (variant == Producer::kRewrite) code.insert(code.end(), {Op(O::kSTMODULEVAR_IMM8), 0});
  code.insert(code.end(), {Op(O::kLDUNDEFINED), Op(O::kRETURNUNDEFINED)});
  bytes[797] = 3;
  bytes[798] = static_cast<std::uint8_t>(code.size());
  std::copy(code.begin(), code.end(), bytes.begin() + 800);
  if (variant == Producer::kNegative) word(801, UINT32_MAX);
  auto& entry = index.methods[1];
  entry.name = "func_main_0";
  entry.code = abc::CodeInfo{{796}, {800}, 0, 3, bytes[798], 0};
  TemporaryPool pool;
  const auto path = pool.directory / "leaf.abc";
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  out.close();
  Check(out.good());
  const auto opened = corpus::AbcFile::Open(path);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  const auto context = std::get<source::RecordModuleContext>(source::ReadRecordModuleContext(
      file, header, index, index.records.front(), abc::FilePackaging::kMerged));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 1, {}));
  return source::ProjectLocalImportBranch(body, source::MethodConstants(file, header, index, {503}), context, frame);
}

Bytes Predicate() {
  constexpr auto guard = static_cast<std::uint16_t>(O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
  // (x + 1) % 2 == 0
  return {Op(O::kLDEXTERNALMODULEVAR_IMM8), 0, static_cast<std::uint8_t>(guard),
      static_cast<std::uint8_t>(guard >> 8), 0, 0, Op(O::kSTA_V8), 0,
      Op(O::kLDAI_IMM32), 1, 0, 0, 0, Op(O::kADD2_IMM8_V8), 0, 0,
      Op(O::kSTA_V8), 0, Op(O::kLDAI_IMM32), 2, 0, 0, 0, Op(O::kMOD2_IMM8_V8), 0, 0,
      Op(O::kSTA_V8), 0, Op(O::kLDAI_IMM32), 0, 0, 0, 0, Op(O::kEQ_IMM8_V8), 0, 0,
      Op(O::kJEQZ_IMM8), 3, Op(O::kRETURNUNDEFINED), Op(O::kRETURNUNDEFINED)};
}
}  // namespace

int main() {
  const auto original = test::Body(Predicate());
  auto copies = original;
  Check(Project(copies, Producer::kCopies));
  auto body = original;
  Check(Project(body));
  Check(body.instructions.size() == original.instructions.size());
  for (std::size_t i = 0; i < body.instructions.size(); ++i) {
    const auto& site = body.instructions[i];
    const auto& before = original.instructions[i];
    Check(site.offset == before.offset && site.decoded.size == before.decoded.size);
    if (before.branch_target) Check(!site.branch_target && site.decoded.opcode == O::kNOP);
    else Check(site.decoded.opcode == before.decoded.opcode);
  }
  for (auto variant : {Producer::kUnknown, Producer::kDepends, Producer::kRewrite, Producer::kShared, Producer::kDuplicate,
                       Producer::kExtraMethod, Producer::kNegative}) {
    auto denied = original;
    Check(!Project(denied, variant));
  }
  const auto reject = [](Bytes bytes) {
    auto denied = test::Body(bytes);
    Check(!Project(denied));
  };
  auto bytes = Predicate();
  bytes[19] = 0;  // modulo zero
  reject(bytes);
  bytes = Predicate();
  bytes[29] = 1;  // false predicate
  reject(bytes);
  bytes = Predicate();
  bytes[15] = 1;  // unknown register
  reject(bytes);
  bytes = Predicate();
  bytes[9] = bytes[10] = bytes[11] = 255;
  bytes[12] = 127;  // INT32_MAX + 1
  reject(bytes);
  bytes = Predicate();
  bytes.insert(bytes.begin(), {Op(O::kJMP_IMM8), 4});  // bypass the import
  reject(bytes);
  bytes = Predicate();
  bytes.erase(bytes.begin() + 2, bytes.begin() + 6);
  reject(bytes);
}

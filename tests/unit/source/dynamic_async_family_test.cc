// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <unistd.h>

#include <algorithm>
#include <array>
#include <sstream>

#include "abcd/source/module_enclosure.h"
#include "analysis/ssa_fixture.h"
#include "dynamic_async.h"
#include "prepared_family.h"

namespace {
using namespace abcd;
using namespace abcd::source;
using test::Check;
using O = abc::Opcode;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint8_t Op(O op) { return static_cast<std::uint8_t>(op); }
constexpr unsigned kImplicit = 3, kWord = 4, kBits = 8, kKindShift = 8;
constexpr unsigned kPool = 100, kLocal = 200, kRequest = 225, kImported = 235,
                   kModule = 260, kType = 350, kModuleName = 370, kRecord = 400,
                   kCaller = 420, kOuter = 440, kChild = 460, kField = 480, kCode = 500;
enum class Case { kDirect, kSaved, kWrongName, kMissingGuard, kOverwriteState, kResume, kSplitGuard };

void Verify(Case variant) {
  // File-backed Code, guard string and eager import, synthetic metadata.
  Bytes bytes(kCode);
  auto word = [&](unsigned at, unsigned value) {
    for (unsigned i = 0; i < kWord; ++i)
      bytes[at + i] = static_cast<std::uint8_t>(value >> (kBits * i));
  };
  auto text = [&](unsigned at, std::string_view value) {
    bytes[at] = static_cast<std::uint8_t>(value.size() * 2 + 1);
    std::copy(value.begin(), value.end(), bytes.begin() + at + 1);
  };
  word(kPool, kOuter);
  word(kPool + kWord, kChild);
  word(kPool + 2 * kWord, kLocal);
  word(kPool + 3 * kWord, kImported);
  text(kLocal, "service");
  text(kRequest, "dep");
  text(kImported, "fn");
  text(kModuleName, "moduleRecordIdx");
  constexpr unsigned kI32 = 5;
  word(kType, kI32);
  word(kModule + kWord, 1);
  word(kModule + 2 * kWord, kRequest);
  word(kModule + 3 * kWord, 1);
  word(kModule + 4 * kWord, kLocal);
  word(kModule + 5 * kWord, kImported);
  auto code = [&](const Bytes& body, std::uint8_t locals, std::uint8_t args,
                  const Bytes& table = {}) {
    // Every encoded ULEB in these small entities fits in one byte.
    Check(body.size() < 128);
    const auto start = static_cast<unsigned>(bytes.size());
    const auto tries = static_cast<std::uint8_t>(!table.empty());
    bytes.insert(bytes.end(), {locals, args, static_cast<std::uint8_t>(body.size()), tries});
    bytes.insert(bytes.end(), body.begin(), body.end());
    bytes.insert(bytes.end(), table.begin(), table.end());
    return abc::CodeInfo{{start}, {start + kWord}, locals, args,
                         static_cast<unsigned>(body.size()), tries};
  };
  const auto caller = code({Op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0,
                            Op(O::kRETURNUNDEFINED)}, 0, kImplicit);
  const auto outer = code({Op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 1,
                           Op(O::kRETURN)}, 0, kImplicit);

  // The same branch selects ENTER on the first visit and returns the
  // caller's argument on the second. Resolving does not terminate the body.
  constexpr std::uint8_t state = 0, selector = 1, saved = 2, locals = 3,
                         argument = locals + kImplicit;
  Bytes child{Op(O::kLDAI_IMM32), 7, 0, 0, 0, Op(O::kSTA_V8), selector};
  const auto dispatch = child.size();
  child.insert(child.end(), {
      Op(O::kLDAI_IMM32), 7, 0, 0, 0, Op(O::kSTRICTNOTEQ_IMM8_V8), 0, selector,
      Op(O::kJEQZ_IMM8), 5, Op(O::kLDA_V8), argument, Op(O::kRETURN),
      Op(O::kASYNCFUNCTIONENTER), Op(O::kSTA_V8), state});
  const auto begin = static_cast<std::uint8_t>(child.size());
  child.insert(child.end(), {Op(O::kLDEXTERNALMODULEVAR_IMM8), 0});
  if (variant == Case::kSaved || variant == Case::kOverwriteState)
    child.insert(child.end(), {Op(O::kSTA_V8), variant == Case::kSaved ? saved : state});
  constexpr auto guard = O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16;
  if (variant != Case::kMissingGuard)
    child.insert(child.end(), {Op(guard), static_cast<std::uint8_t>(static_cast<unsigned>(guard) >> kBits),
                               static_cast<std::uint8_t>(variant == Case::kWrongName ? 3 : 2), 0});
  if (variant == Case::kSaved) child.insert(child.end(), {Op(O::kLDA_V8), saved});
  if (variant == Case::kResume) {
    child.insert(child.end(), {Op(O::kASYNCFUNCTIONAWAITUNCAUGHT_V8), state, Op(O::kSUSPENDGENERATOR_V8), state,
        Op(O::kLDA_V8), state, Op(O::kRESUMEGENERATOR), Op(O::kSTA_V8), saved, Op(O::kLDA_V8), state,
        Op(O::kGETRESUMEMODE), Op(O::kSTA_V8), selector, Op(O::kLDA_V8), saved});
  }
  const auto end = static_cast<std::uint8_t>(variant == Case::kSplitGuard ? begin + 2 : child.size());
  child.insert(child.end(), {Op(O::kASYNCFUNCTIONRESOLVE_V8), state,
                             Op(O::kLDAI_IMM32), 8, 0, 0, 0, Op(O::kSTA_V8), selector});
  const auto back = static_cast<std::uint8_t>(dispatch - child.size());
  child.insert(child.end(), {Op(O::kJMP_IMM8), back});
  const auto handler = static_cast<std::uint8_t>(child.size());
  child.insert(child.end(), {Op(O::kASYNCFUNCTIONREJECT_V8), state, Op(O::kRETURN),
                             Op(O::kRETURNUNDEFINED)});
  const auto leaf = code(child, locals, kImplicit + 1,
      {begin, static_cast<std::uint8_t>(end - begin), 1, 0, handler, 3});

  char path[] = "/tmp/abcd-dynamic-family-XXXXXX";
  const auto fd = mkstemp(path);
  Check(fd >= 0);
  Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
  Check(close(fd) == 0);
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.version = {12, 0, 6, 0};
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kRecord, kCode, {1, kType}, {4, kPool}, {}, {}});
  abc::RecordInfo record;
  record.offset = {kRecord};
  record.method_count = 3;
  record.field_count = 1;
  index.records.push_back(record);
  index.fields.push_back({{kField}, record.offset, {kModuleName}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, kModule}});
  for (const auto& [entity, body, name] : std::array{
      std::tuple{kCaller, caller, "caller"}, std::tuple{kOuter, outer, "outer"},
      std::tuple{kChild, leaf, "child"}}) {
    abc::MethodInfo method;
    method.offset = {entity};
    method.owner_offset = record.offset;
    method.code = body;
    method.name = name;
    method.name_utf16_length = method.name.size();
    const auto kind = entity == kChild ? abc::FunctionKind::kAsyncArrow : abc::FunctionKind::kBaseConstructor;
    method.access_flags = static_cast<unsigned>(kind) << kKindShift;
    index.methods.push_back(method);
  }
  auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  auto roles = std::get<analysis::MethodRoleIndex>(analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  auto sites = std::get<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  RouteInputIdentity identity;
  identity.profile = header.profile;
  identity.abc_version = header.version;
  identity.file_size = header.file_size;
  identity.contract = SourceContract::kLanguageSourceV10;
  auto context = std::get<RecordModuleContext>(ReadRecordModuleContext(
      *file, header, index, record, abc::FilePackaging::kMerged));
  auto enclosure = std::get<ModuleEnclosure>(ModuleEnclosure::Build(*file, header, context, identity, {}));
  GlobalScope globals{};
  globals.module_enclosure = &enclosure;
  FamilyDestination destination{Strictness::kStrict, &globals};
  auto result = PreparedFamily::PrepareCreated(*file, header, index, lookup, roles, sites,
      sites.Find({kOuter}).first, identity, destination);
  Check(unlink(path) == 0);
  if (variant != Case::kDirect && variant != Case::kSaved && variant != Case::kResume) {
    const auto& failure = std::get<FamilyPrepareFailure>(result);
    const auto& input = std::get<FamilyFileFailure>(failure.cause);
    Check(input.method == abc::EntityOffset{kChild});
    const auto& phased = std::get<PhasedFileFailure>(input.cause);
    const auto& async = std::get<AsyncCompletionFailure>(phased);
    Check(async.async.check == AsyncCompletionCheck::kPreludeEffects);
    return;
  }
  auto& prepared = std::get<PreparedFamily>(result);
  const auto& members = prepared.Family().members;
  Check(members.size() == 2 && !members.front().dynamic);
  const auto& member = members.back();
  Check(member.dynamic && member.dynamic->Covers(member.tree));
  Check(member.tree.callable == CallableKind::kAsyncArrow && member.tree.modules.size() == 1);
  Check(member.abi && member.abi->length == 1 && member.abi->parameters.size() == 1);
  const auto& instructions = member.dynamic->Body().instructions;
  Check(member.sources && member.sources->input_sites == instructions.size() &&
        member.sources->occurrences.size() == instructions.size());
  for (unsigned i = 0; i < instructions.size(); ++i) {
    const auto& site = member.sources->occurrences[i];
    const auto& origin = std::get<OriginalSite>(member.tree.origins.at(site.origin.value));
    Check(site.site.value == i && origin.site == site.site && origin.pc == instructions[i].offset);
    if (i + 1 == instructions.size()) Check(std::holds_alternative<UnreachableInstruction>(site.target));
    else Check(std::get<StmtId>(site.target) == member.tree.body);
  }
  std::ostringstream output;
  auto draft = prepared.PrintDraft(destination, output);
  const auto& printed = std::get<PrintedFamilyDraft>(draft);
  Check(printed.members.size() == 2 && printed.members.back().approximate);
  const auto js = output.str();
  for (const auto token : {"APPROXIMATE", "runtime.enter()", " = service;", "catch (reason)",
                           "runtime.resolve(", "runtime.reject(", "return arg1;", "return run('start');"})
    Check(js.find(token) != std::string::npos);
  if (variant == Case::kResume) {
    Check(js.find("return runtime.suspend(") != std::string::npos);
    Check(js.find(" = resumed;") != std::string::npos && js.find(" = outcome;") != std::string::npos);
  } else Check(js.find("return runtime.suspend(") == std::string::npos);
  auto changed = member.tree;
  changed.modules.front().access = ModuleAccess::kMutable;
  Check(!member.dynamic->Covers(changed));
  changed = member.tree;
  std::get<OriginalSite>(changed.origins[1]).pc.value++;
  Check(!member.dynamic->Covers(changed));
  changed = member.tree;
  changed.parameters.front().rest = true;
  Check(!member.dynamic->Covers(changed));
  Check(js.find("async (arg1)") == std::string::npos);
}
}  // namespace

int main() {
  for (auto example : {Case::kDirect, Case::kSaved, Case::kWrongName,
                       Case::kMissingGuard, Case::kOverwriteState, Case::kResume, Case::kSplitGuard})
    Verify(example);
}

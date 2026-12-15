// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/record_source.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <source_location>

#include "abcd/analysis/method_roles.h"

namespace {
void Check(bool condition, std::source_location at = std::source_location::current()) {
  if (!condition) {
    std::cerr << at.file_name() << ":" << at.line() << " check failed\n";
    std::abort();
  }
}

void CheckHostedLiteral(const char* path) {
  using namespace abcd;
  const auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  const auto functions = std::get<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  const auto entry = std::ranges::find(index.methods, abc::kDefaultEntryMethod, &abc::MethodInfo::name);
  Check(entry != index.methods.end());
  const auto record = std::ranges::find(index.records, entry->owner_offset, &abc::RecordInfo::offset);
  Check(record != index.records.end());
  const auto module = std::get<source::RecordModuleContext>(source::ReadRecordModuleContext(
      *file, header, index, *record, abc::FilePackaging::kMerged));
  const auto identity = source::MakeRouteInputIdentity(hash, header);
  const auto build = [&](const source::HostOperationBindings* host) {
    const auto result = source::BuildRecordSource(*file, header, index, lookup, *record, module,
        roles, identity, &functions, nullptr, nullptr, host);
    const auto* text = std::get_if<source::PrintedSource>(&result);
    Check(text && !text->incomplete && !text->host_operations);
    return std::string(text->text.View());
  };
  const source::HostOperationBindings host{{u"fixtureAcquire", u"fixtureCheck"}, {u"fixtureCall"}};
  const auto ordinary = build(nullptr);
  const auto embedded = build(&host);
  Check(embedded == ordinary);
  std::cout << embedded;
}
}  // namespace

int main(int argc, char** argv) {
  using namespace abcd;
  if (argc == 3 && std::string_view(argv[1]) == "--hosted-literal") {
    CheckHostedLiteral(argv[2]);
    return 0;
  }
  constexpr std::uint32_t kRecord = 100;
  constexpr std::uint32_t kEntry = 120;
  constexpr std::uint32_t kTarget = 200;
  constexpr std::uint32_t kPool = 300;
  constexpr std::uint32_t kEntryCode = 350;
  constexpr std::uint32_t kTargetCode = 400;
  constexpr std::uint32_t kConstructCode = 600;
  constexpr std::uint32_t kInitialArgumentCode = 700;
  constexpr std::uint32_t kAcquireCode = 740;
  constexpr std::uint32_t kReceiverCode = 760;
  constexpr std::uint32_t kSavedMemberCode = 640;
  constexpr std::uint32_t kDifferentReceiverCode = 670;
  constexpr std::uint32_t kLocalJoinCode = 780;
  constexpr std::uint32_t kName = 500;
  constexpr std::size_t kFixtureBytes = 1024;
  constexpr std::uint32_t kTypes = 800;
  constexpr std::uint32_t kModule = 860;
  constexpr std::uint32_t kModuleName = 920;
  constexpr std::uint32_t kModuleField = 950;
  constexpr std::uint32_t kI32FieldEncoding = 5; // types.yaml: i32 code 7 minus u1 code 2.
  constexpr std::size_t kWordBytes = sizeof(std::uint32_t);
  // Pinned encoded-count, request/import/namespace counts precede local exports.
  constexpr std::size_t kLocalExportCount = 4 * kWordBytes;
  constexpr std::size_t kCodeHeaderBytes = 4;
  constexpr std::uint8_t kEntryArguments = 3;
  constexpr std::uint8_t kTargetArguments = 4;
  constexpr std::uint8_t kEntryInstructionBytes = 8;
  constexpr std::uint8_t kTargetInstructionBytes = 3;
  constexpr std::uint8_t kConstructInstructionBytes = 14;
  constexpr std::uint8_t kFunctionLength = 1;
  constexpr std::uint8_t kEmpty = 0;
  // Pinned v7 ISA bytes; the generated decoder independently verifies them.
  constexpr std::uint8_t kDefineFunc = 0x33;
  constexpr std::uint8_t kStoreModule = 0x7c;
  constexpr std::uint8_t kReturnUndefined = 0x65;
  constexpr std::uint8_t kLoadRegister = 0x60;
  constexpr std::uint8_t kReturn = 0x64;
  constexpr std::uint8_t kAsciiFlag = 1;
  constexpr unsigned kStringLengthShift = 1;
  std::array<std::uint8_t, kFixtureBytes> bytes{};
  for (unsigned i = 0; i < sizeof(std::uint32_t); ++i)
    bytes[kPool + i] = static_cast<std::uint8_t>(kTarget >> (8 * i));
  constexpr std::array<std::uint8_t, 12> kEntryBody{
      kEmpty, kEntryArguments, kEntryInstructionBytes, kEmpty,
      kDefineFunc, kEmpty, kEmpty, kEmpty, kFunctionLength,
      kStoreModule, kEmpty, kReturnUndefined};
  constexpr std::array<std::uint8_t, 7> kTargetBody{
      kEmpty, kTargetArguments, kTargetInstructionBytes, kEmpty,
      kLoadRegister, kEntryArguments, kReturn};
  constexpr std::array<std::uint8_t, 18> kConstructBody{
      1, kEntryArguments, kConstructInstructionBytes, kEmpty,
      kDefineFunc, kEmpty, kEmpty, kEmpty, kFunctionLength,
      0x61, 0, 0x08, 0, 1, 0, kStoreModule, kEmpty,
      kReturnUndefined};
  std::copy(kEntryBody.begin(), kEntryBody.end(),
            bytes.begin() + kEntryCode);
  std::copy(kTargetBody.begin(), kTargetBody.end(),
            bytes.begin() + kTargetCode);
  std::copy(kConstructBody.begin(), kConstructBody.end(),
            bytes.begin() + kConstructCode);
  auto initial_argument = kConstructBody;
  initial_argument[0] = 2;
  initial_argument[13] = 2;
  std::copy(initial_argument.begin(), initial_argument.end(),
            bytes.begin() + kInitialArgumentCode);
  constexpr auto kAcquire = static_cast<std::uint8_t>(abc::Opcode::kGETITERATOR_IMM8);
  constexpr auto kReceiverCall = static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS0_IMM8_V8);
  constexpr std::uint8_t kThis = 2, kAcquireBytes = 5, kReceiverBytes = 6;
  constexpr std::array<std::uint8_t, kCodeHeaderBytes + kAcquireBytes> acquire_body{
      kEmpty, kTargetArguments, kAcquireBytes, kEmpty,
      kLoadRegister, kEntryArguments, kAcquire, kEmpty, kReturn};
  constexpr std::array<std::uint8_t, kCodeHeaderBytes + kReceiverBytes> receiver_body{
      kEmpty, kTargetArguments, kReceiverBytes, kEmpty,
      kLoadRegister, kEntryArguments, kReceiverCall, kEmpty, kThis, kReturn};
  std::copy(acquire_body.begin(), acquire_body.end(), bytes.begin() + kAcquireCode);
  std::copy(receiver_body.begin(), receiver_body.end(), bytes.begin() + kReceiverCode);
  constexpr auto kJumpIfFalse = static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8);
  constexpr auto kStoreRegister = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
  constexpr std::uint8_t kLocalJoinBytes = 9, kLocalCount = 1, kStoreSize = 2, kBranchSize = 2;
  constexpr std::array<std::uint8_t, kCodeHeaderBytes + kLocalJoinBytes> local_join{
      kLocalCount, kTargetArguments, kLocalJoinBytes, kEmpty,
      kLoadRegister, kLocalCount + kEntryArguments, kJumpIfFalse, kBranchSize + kStoreSize,
      kStoreRegister, kEmpty, kLoadRegister, kEmpty, kReturn};
  std::copy(local_join.begin(), local_join.end(), bytes.begin() + kLocalJoinCode);
  // Load arg[this] once. Either return the same function after invoking it
  // or invoke it with a different receiver and return the result.
  constexpr auto kReadMember = static_cast<std::uint8_t>(abc::Opcode::kLDOBJBYVALUE_IMM8_V8);
  constexpr std::uint8_t kArgument = kLocalCount + kEntryArguments;
  constexpr std::uint8_t kReceiver = kLocalCount + kThis;
  constexpr std::uint8_t kSavedBytes = 13, kDifferentBytes = 9;
  constexpr std::array<std::uint8_t, kCodeHeaderBytes + kSavedBytes> saved_member{
      kLocalCount, kTargetArguments, kSavedBytes, kEmpty,
      kLoadRegister, kReceiver, kReadMember, kEmpty, kArgument, kStoreRegister, kEmpty,
      kReceiverCall, kEmpty, kArgument, kLoadRegister, kEmpty, kReturn};
  constexpr std::array<std::uint8_t, kCodeHeaderBytes + kDifferentBytes> different_receiver{
      kLocalCount, kTargetArguments, kDifferentBytes, kEmpty,
      kLoadRegister, kReceiver, kReadMember, kEmpty, kArgument,
      kReceiverCall, kEmpty, kReceiver, kReturn};
  std::copy(saved_member.begin(), saved_member.end(), bytes.begin() + kSavedMemberCode);
  std::copy(different_receiver.begin(), different_receiver.end(), bytes.begin() + kDifferentReceiverCode);
  constexpr std::string_view kNameText = "identity";
  bytes[kName] = (kNameText.size() << kStringLengthShift) | kAsciiFlag;
  std::copy(kNameText.begin(), kNameText.end(), bytes.begin() + kName + 1);
  // Merged-module wire metadata, not a fabricated context: requests/imports/
  // namespace counts precede the local/export pair (pinned module format).
  const auto word = [&](std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < sizeof(value); ++i)
      bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
  };
  constexpr std::string_view kModuleNameText = "moduleRecordIdx";
  bytes[kModuleName] = (kModuleNameText.size() << kStringLengthShift) | kAsciiFlag;
  std::copy(kModuleNameText.begin(), kModuleNameText.end(), bytes.begin() + kModuleName + 1);
  word(kTypes, kI32FieldEncoding);
  word(kModule + kLocalExportCount, 1);
  word(kModule + kLocalExportCount + kWordBytes, kName);
  word(kModule + kLocalExportCount + 2 * kWordBytes, kName);
  char path[] = "/tmp/abcd-record-function-XXXXXX";
  const auto fd = mkstemp(path);
  Check(fd >= 0);
  Check(write(fd, bytes.data(), bytes.size()) ==
        static_cast<ssize_t>(bytes.size()));
  Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  Check(std::holds_alternative<std::unique_ptr<corpus::AbcFile>>(opened));
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1301;
  header.file_size = bytes.size();
  header.version = {13, 0, 1, 0};
  header.layout = abc::DynamicLayout{};
  abc::MetadataIndex index;
  index.regions.push_back({kRecord, bytes.size(), {1, kTypes}, {1, kPool}, {}, {}});
  abc::RecordInfo record;
  record.offset = {kRecord};
  record.method_count = 2;
  record.field_count = 1;
  index.fields.push_back({{kModuleField}, record.offset, {kModuleName}, {}, 0,
      abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, kModule}});
  index.records.push_back(record);
  abc::MethodInfo entry;
  entry.offset = {kEntry};
  entry.owner_offset = record.offset;
  entry.name = "func_main_0";
  entry.name_utf16_length = entry.name.size();
  entry.code = abc::CodeInfo{{kEntryCode}, {kEntryCode + kCodeHeaderBytes},
                             0, kEntryArguments, kEntryInstructionBytes, 0};
  index.methods.push_back(entry);
  abc::MethodInfo target;
  target.offset = {kTarget};
  target.owner_offset = record.offset;
  target.name = "#scope#identity^1";
  target.name_utf16_length = target.name.size();
  constexpr std::uint32_t kFunctionKindShift = 8;
  target.access_flags =
      static_cast<std::uint32_t>(abc::FunctionKind::kBaseConstructor)
      << kFunctionKindShift;
  target.code = abc::CodeInfo{{kTargetCode}, {kTargetCode + kCodeHeaderBytes},
                              0, kTargetArguments,
                              kTargetInstructionBytes, 0};
  index.methods.push_back(target);
  // All published fixtures use the production value-tree record route. A
  // legacy writer pass cannot certify family expansion or route identity.
  const auto build = [&](const abc::Header& current_header,
                         const abc::MetadataIndex& current_index,
                         const source::HostOperationBindings* host = nullptr) {
    const auto lookup = std::get<abc::MethodLookup>(
        abc::MethodLookup::Build(current_index.methods));
    const auto roles = std::get<analysis::MethodRoleIndex>(
        analysis::MethodRoleIndex::Build(file, current_header, current_index, lookup));
    const auto functions = std::get<analysis::FunctionCreationSites>(
        analysis::FunctionCreationSites::Build(file, current_header, current_index, lookup));
    const auto context = std::get<source::RecordModuleContext>(
        source::ReadRecordModuleContext(file, current_header, current_index, record,
                                       abc::FilePackaging::kMerged));
    source::RouteInputIdentity identity;
    identity.profile = current_header.profile;
    identity.abc_version = current_header.version;
    identity.file_size = current_header.file_size;
    return source::BuildRecordSource(file, current_header, current_index, lookup, record,
        context, roles, identity, &functions, nullptr, nullptr, host);
  };
  const auto printed = [](const source::RecordSourceResult& result) {
    if (!std::holds_alternative<source::PrintedSource>(result)) {
      std::cerr << "record variant=" << result.index() << '\n';
      if (const auto* failure = std::get_if<source::RecordProgramFailure>(&result))
        std::cerr << "failure=" << static_cast<unsigned>(failure->kind)
                  << " pc=" << (failure->pc ? std::to_string(failure->pc->value) : "absent") << '\n';
    }
    Check(std::holds_alternative<source::PrintedSource>(result));
    const auto& text = std::get<source::PrintedSource>(result);
    Check(!text.incomplete);
    return std::string(text.text.View());
  };
  const auto source_text = printed(build(header, index));
  std::u16string acquire_name = u"fixtureAcquire";
  const source::HostOperationBindings host{{acquire_name, u"fixtureCheck"}, {u"fixtureCall"}};
  const auto unused = build(header, index, &host);
  Check(printed(unused) == source_text && !std::get<source::PrintedSource>(unused).host_operations);
  auto hosted_index = index;
  hosted_index.methods[1].code = abc::CodeInfo{{kAcquireCode}, {kAcquireCode + kCodeHeaderBytes},
      0, kTargetArguments, kAcquireBytes, 0};
  Check(!std::holds_alternative<source::PrintedSource>(build(header, hosted_index)));
  auto acquired = build(header, hosted_index, &host);
  acquire_name.front() = u'X';
  Check(printed(acquired).find("(0, fixtureAcquire)(") != std::string::npos);
  const auto& acquisitions = std::get<source::PrintedSource>(acquired).host_operations;
  Check(acquisitions && acquisitions->acquire_iterator == "fixtureAcquire" &&
      acquisitions->check_object.empty() && acquisitions->call_receiver.empty());
  const source::HostOperationBindings collision{{u"identity", u"fixtureCheck"}, {u"fixtureCall"}};
  Check(!std::holds_alternative<source::PrintedSource>(build(header, hosted_index, &collision)));
  hosted_index.methods[1].code = abc::CodeInfo{{kReceiverCode}, {kReceiverCode + kCodeHeaderBytes},
      0, kTargetArguments, kReceiverBytes, 0};
  const auto check_receiver = [&](const auto& input) {
    const auto recovered = build(header, input);
    const auto text = printed(recovered);
    const auto& artifact = std::get<source::PrintedSource>(recovered);
    Check(artifact.approximate && !artifact.host_operations);
    Check(text.find("APPROXIMATE") != std::string::npos &&
          text.find("return Reflect.apply(fn, receiver, args)") != std::string::npos &&
          text.find("(0, invokeWithReceiver)(") != std::string::npos);
    return text;
  };
  Check(!std::holds_alternative<source::PrintedSource>(build(header, hosted_index)));
  auto member_index = index;
  member_index.methods[1].code = abc::CodeInfo{{kSavedMemberCode}, {kSavedMemberCode + kCodeHeaderBytes},
      kLocalCount, kTargetArguments, kSavedBytes, 0};
  const auto saved_text = check_receiver(member_index);
  Check(saved_text.find("[this]") != std::string::npos &&
        saved_text.find("[this]") == saved_text.rfind("[this]"));
  member_index.methods[1].code = abc::CodeInfo{{kDifferentReceiverCode}, {kDifferentReceiverCode + kCodeHeaderBytes},
      kLocalCount, kTargetArguments, kDifferentBytes, 0};
  const auto different_text = check_receiver(member_index);
  Check(different_text.find(", this, []") != std::string::npos);
  Check(!std::get<source::PrintedSource>(unused).approximate &&
        source_text.find("Reflect.apply") == std::string::npos);
  const auto invoked = build(header, hosted_index, &host);
  Check(printed(invoked).find("(0, fixtureCall)(") != std::string::npos);
  const auto& invocations = std::get<source::PrintedSource>(invoked).host_operations;
  Check(invocations && invocations->call_receiver == "fixtureCall" &&
      invocations->acquire_iterator.empty() && invocations->check_object.empty());
  auto async_index = index;
  async_index.methods[1].access_flags =
      static_cast<std::uint32_t>(abc::FunctionKind::kAsync)
      << kFunctionKindShift;
  const auto async_text = printed(build(header, async_index));
  auto constructed_index = index;
  constructed_index.methods[0].code = abc::CodeInfo{
      {kConstructCode}, {kConstructCode + kCodeHeaderBytes}, 1,
      kEntryArguments, kConstructInstructionBytes, 0};
  const auto constructed_text = printed(build(header, constructed_index));
  auto historical_header = header;
  historical_header.profile = abc::ProfileId::kDynamic1206;
  historical_header.version = {12, 0, 6, 0};
  printed(build(historical_header, constructed_index));
  auto initial_argument_index = constructed_index;
  initial_argument_index.methods[0].code = abc::CodeInfo{
      {kInitialArgumentCode}, {kInitialArgumentCode + kCodeHeaderBytes}, 2,
      kEntryArguments, kConstructInstructionBytes, 0};
  // The initial local is a supplied undefined argument. Omitting it changes argc.
  const auto initial_argument_text = printed(build(header, initial_argument_index));
  Check(initial_argument_text.find("(void 0)") != std::string::npos);
  auto local_join_index = index;
  local_join_index.methods[1].code = abc::CodeInfo{
      {kLocalJoinCode}, {kLocalJoinCode + kCodeHeaderBytes}, kLocalCount,
      kTargetArguments, kLocalJoinBytes, 0};
  const auto local_join_text = printed(build(header, local_join_index));
  if (argc == 2 && std::string_view(argv[1]) == "--emit")
    std::cout << source_text;
  if (argc == 2 && std::string_view(argv[1]) == "--emit-async")
    std::cout << async_text;
  if (argc == 2 && std::string_view(argv[1]) == "--emit-constructed")
    std::cout << constructed_text;
  if (argc == 2 && std::string_view(argv[1]) == "--emit-initial-local")
    std::cout << local_join_text;
  if (argc == 2 && std::string_view(argv[1]) == "--emit-saved")
    std::cout << saved_text;
  if (argc == 2 && std::string_view(argv[1]) == "--emit-different")
    std::cout << different_text;
  Check(unlink(path) == 0);
}

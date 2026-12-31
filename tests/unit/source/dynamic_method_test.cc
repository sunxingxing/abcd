// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <unistd.h>

#include <algorithm>
#include <sstream>

#include "abcd/analysis/exception_dispatch.h"
#include "abcd/source/module_enclosure.h"
#include "analysis/ssa_fixture.h"
#include "dynamic_async.h"
#include "family_print.h"
#include "family_tree.h"
#include "function_file.h"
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
                   kCaller = 420, kCtor = 440, kMethod = 460, kChild = 470,
                   kField = 480, kCode = 500;
constexpr unsigned kLiteral = 128, kName = 170, kNested = 475;
enum class Case {
  kRead,
  kWrite,
  kChildImport,
  kBadSlot,
  kBeforeEntry,
  kBeforeCreation,
  kBadArity,
  kInvalidImport,
  kNoImport,
  kOuterRead,
  kNested,
  kOldContract,
  kNoFrame,
  kParentDepth,
  kDerived,
  kBadSeed,
  kBadCommitGuard,
  kStaleReturn,
  kWriteReceiver,
  kUnprovedOuter
};

enum class Escape {
  kNone,
  kIterator,
  kCall,
  kNoTry,
  kOnlyStore,
  kMissing,
  kDead,
  kNoImport,
  kCapture,
  kChild,
  kV9
};

void Constructor(Bytes& body, Case variant, const Bytes& external) {
  using U = std::uint8_t;
  body.clear();
  auto emit = [&](O op, std::initializer_list<U> operands = {}) {
    const auto pc = body.size();
    const auto raw = static_cast<unsigned>(op);
    body.push_back(static_cast<U>(raw));
    if (raw > 255) body.push_back(static_cast<U>(raw >> kBits));
    body.insert(body.end(), operands);
    return pc;
  };
  auto patch = [&](std::size_t from, std::size_t to) {
    const auto jump = static_cast<int>(to) - static_cast<int>(from);
    Check(jump >= -128 && jump <= 127);
    body.at(from + 1) = static_cast<U>(jump);
  };
  constexpr U saved = 0, tmp = 1, callback = 2, function = 3, receiver = 5;
  // Only the first activation is statically selected. A call receiving the
  // arrow can request another one and keep every earlier closure alive.
  emit(O::kNOP);
  emit(O::kLDAI_IMM32, {1, 0, 0, 0});
  emit(O::kSTA_V8, {tmp});
  emit(O::kLDAI_IMM32, {1, 0, 0, 0});
  emit(O::kSTRICTNOTEQ_IMM8_V8, {0, tmp});
  auto enter = emit(O::kJEQZ_IMM8, {0});
  emit(O::kRETURN);
  const auto begin = emit(O::kNEWLEXENV_IMM8, {1});
  patch(enter, begin);
  emit(O::kLDA_V8, {variant == Case::kBadSeed ? tmp : receiver});
  emit(O::kSTLEXVAR_IMM4_IMM4, {0});
  emit(O::kCOPYRESTARGS_IMM8, {0});
  emit(O::kSTA_V8, {tmp});
  emit(O::kLDA_V8, {function});
  emit(O::kSUPERCALLSPREAD_IMM8_V8, {0, tmp});
  emit(O::kSTA_V8, {saved});
  emit(O::kLDLEXVAR_IMM4_IMM4, {0});
  emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8,
       {static_cast<U>(variant != Case::kBadCommitGuard)});
  emit(O::kLDA_V8, {saved});
  emit(O::kSTLEXVAR_IMM4_IMM4, {0});
  emit(O::kLDLEXVAR_IMM4_IMM4, {0});
  emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8, {0});
  emit(O::kDEFINEFUNC_IMM8_ID16_IMM8, {0, 3, 0, 1});
  emit(O::kSTA_V8, {callback});
  body.insert(body.end(), external.begin(), external.end());
  emit(O::kCALLTHIS2_IMM8_V8_V8_V8, {0, saved, saved, callback});
  patch(emit(O::kJNEZ_IMM8, {0}), begin);
  emit(O::kLDA_V8, {variant == Case::kStaleReturn ? tmp : saved});
  emit(O::kRETURN);
}

void Verify(Case variant, std::uint8_t size, std::uint8_t key,
            Escape escape = Escape::kNone) {
  // File-backed Code, guard string and eager import, synthetic metadata.
  Bytes bytes(kCode);
  const bool derived = variant >= Case::kDerived;
  auto word = [&](unsigned at, unsigned value) {
    for (unsigned i = 0; i < kWord; ++i)
      bytes[at + i] = static_cast<std::uint8_t>(value >> (kBits * i));
  };
  auto text = [&](unsigned at, std::string_view value) {
    bytes[at] = static_cast<std::uint8_t>(value.size() * 2 + 1);
    std::copy(value.begin(), value.end(), bytes.begin() + at + 1);
  };
  word(kPool, kCtor);
  word(kPool + kWord, kLiteral);
  word(kPool + 2 * kWord, kLocal);
  word(kPool + 3 * kWord, kChild);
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
    bytes.insert(bytes.end(),
                 {locals, args, static_cast<std::uint8_t>(body.size()), tries});
    bytes.insert(bytes.end(), body.begin(), body.end());
    bytes.insert(bytes.end(), table.begin(), table.end());
    return abc::CodeInfo{{start},
                         {start + kWord},
                         locals,
                         args,
                         static_cast<unsigned>(body.size()),
                         tries};
  };
  // One ordinary instance method with a single formal parameter.
  word(kPool + 4 * kWord, kNested);
  word(kLiteral, 8);
  bytes[kLiteral + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(kLiteral + 5, kName);
  bytes[kLiteral + 9] = static_cast<std::uint8_t>(abc::LiteralTag::kMethod);
  word(kLiteral + 10, kMethod);
  bytes[kLiteral + 14] =
      static_cast<std::uint8_t>(abc::LiteralTag::kMethodAffiliate);
  bytes[kLiteral + 15] = 1;
  bytes[kLiteral + 17] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger);
  word(kLiteral + 18, 1);
  text(kName, "run");
  const auto caller =
      derived ? code({Op(O::kLDA_V8), 4, Op(O::kSTA_V8), 0,
                      Op(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0,
                      0, 0, 1, 0, 0, 0, 0, Op(O::kRETURN)},
                     1, 4)
              : code({Op(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0,
                      0, 0, 1, 0, 0, 0, 0, Op(O::kRETURNUNDEFINED)},
                     1, 0);

  // The first strict comparison selects the allocation arm. Each later
  // choice depends on service(arrow). An earlier arrow must retain the
  // original generation of the cells even after a fresh allocation.
  constexpr std::uint8_t locals = 3, scratch = 0, selector = 1, callback = 2,
                         receiver = locals + 2, argument = locals + kImplicit;
  const auto last = static_cast<std::uint8_t>(size - 1);
  constexpr auto guard = O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16;
  Bytes body{Op(O::kLDA_V8), scratch,  Op(O::kLDAI_IMM32), key, 0, 0, 0,
             Op(O::kSTA_V8), selector, Op(O::kJMP_IMM8),   7};
  const auto repeat = body.size();
  body.insert(
      body.end(),
      {Op(O::kCALLARG1_IMM8_V8),
       0,
       callback,
       Op(O::kSTA_V8),
       selector,
       Op(O::kLDAI_IMM32),
       static_cast<std::uint8_t>(variant == Case::kNoFrame ? key + 1 : key),
       0,
       0,
       0,
       Op(O::kSTRICTNOTEQ_IMM8_V8),
       0,
       selector,
       Op(O::kJEQZ_IMM8),
       6,
       Op(O::kLDLEXVAR_IMM8_IMM8),
       static_cast<std::uint8_t>(variant == Case::kParentDepth),
       last,
       Op(O::kRETURN),
       Op(O::kLDA_V8),
       scratch,
       Op(O::kNEWLEXENV_IMM8),
       size,
       Op(O::kLDA_V8),
       receiver,
       Op(O::kSTLEXVAR_IMM8_IMM8),
       0,
       0,
       Op(O::kLDA_V8),
       argument,
       Op(O::kSTLEXVAR_IMM8_IMM8),
       0,
       last,
       Op(O::kDEFINEFUNC_IMM8_ID16_IMM8),
       0,
       3,
       0,
       1,
       Op(O::kSTA_V8),
       callback});
  const Bytes external{
      Op(O::kLDEXTERNALMODULEVAR_IMM8),
      static_cast<std::uint8_t>(variant == Case::kInvalidImport),
      Op(guard),
      static_cast<std::uint8_t>(static_cast<unsigned>(guard) >> kBits),
      2,
      0};
  if (variant == Case::kChildImport || variant == Case::kNoImport)
    body.insert(body.end(), {Op(O::kLDA_V8), argument});
  else
    body.insert(body.end(), external.begin(), external.end());
  const auto back = static_cast<std::uint8_t>(repeat - body.size());
  body.insert(body.end(), {Op(O::kJMP_IMM8), back});
  if (variant == Case::kBeforeEntry)
    body.insert(body.begin(), {Op(O::kLDLEXVAR_IMM8_IMM8), 0, 0});
  if (variant == Case::kBeforeCreation)
    body.insert(body.begin(), {Op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 4, 0, 0});
  Bytes table;
  std::uint8_t handler = 0;
  if (escape != Escape::kNone) {
    // Keep the Hole private during the call. Only successful completion
    // returns the token. The catch returns the original thrown value.
    constexpr auto check = O::kTHROW_IFNOTOBJECT_PREF_V8;
    body = {Op(escape == Escape::kMissing || escape == Escape::kDead
                   ? O::kLDUNDEFINED
                   : O::kLDHOLE),
            Op(O::kSTA_V8), scratch};
    if (escape == Escape::kCapture)
      body.insert(body.end(), {Op(O::kLDLEXVAR_IMM8_IMM8), 0, 0});
    if (escape == Escape::kChild)
      body.insert(body.end(), {Op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 3, 0, 1});
    if (escape == Escape::kNoImport)
      body.insert(body.end(), {Op(O::kLDA_V8), argument});
    else
      body.insert(body.end(), external.begin(), external.end());
    const auto start = static_cast<std::uint8_t>(body.size());
    body.insert(body.end(), {Op(O::kCALLARG1_IMM8_V8), 0, argument});
    std::uint8_t save = 0;
    if (escape != Escape::kCall) {
      body.insert(body.end(), {Op(O::kGETITERATOR_IMM8), 0});
      save = static_cast<std::uint8_t>(body.size());
      body.insert(
          body.end(),
          {Op(O::kSTA_V8), selector, Op(check),
           static_cast<std::uint8_t>(static_cast<unsigned>(check) >> kBits),
           selector});
    }
    const auto end = static_cast<std::uint8_t>(body.size());
    body.insert(body.end(), {Op(O::kLDA_V8), scratch, Op(O::kRETURN)});
    handler = static_cast<std::uint8_t>(body.size());
    body.push_back(Op(O::kRETURN));
    if (escape == Escape::kDead)
      body.insert(body.end(), {Op(O::kLDHOLE), Op(O::kRETURN)});
    // A syntactically valid handler covering only STA has no incoming
    // exceptional edge. The calls on either side do not enter this catch.
    if (escape == Escape::kOnlyStore)
      table = {save, 2, 1, 0, handler, 1};
    else if (escape != Escape::kNoTry)
      table = {start, static_cast<std::uint8_t>(end - start), 1, 0, handler, 1};
  }
  if (derived) Constructor(body, variant, external);
  const auto method = code(body, locals, kImplicit + 1, table);
  Bytes arrow;
  if (variant == Case::kChildImport) {
    arrow = external;
    arrow.insert(arrow.end(), {Op(O::kCALLARG0_IMM8), 0});
  }
  if (variant == Case::kWrite)
    arrow = {Op(O::kLDA_V8), kImplicit, Op(O::kSTLEXVAR_IMM8_IMM8), 0, last};
  if (variant == Case::kNested)
    arrow = {Op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 4, 0, 0, Op(O::kRETURN)};
  else
    arrow.insert(arrow.end(),
                 {Op(O::kLDLEXVAR_IMM8_IMM8),
                  static_cast<std::uint8_t>(variant == Case::kOuterRead),
                  variant == Case::kBadSlot ? size : last, Op(O::kRETURN)});
  if (derived) {
    arrow.clear();
    if (variant == Case::kWriteReceiver)
      arrow = {Op(O::kLDA_V8), kImplicit, Op(O::kSTLEXVAR_IMM4_IMM4), 0};
    arrow.insert(arrow.end(),
                 {Op(O::kLDLEXVAR_IMM8_IMM8),
                  static_cast<std::uint8_t>(variant == Case::kUnprovedOuter), 0,
                  Op(O::kRETURN)});
  }
  const auto child = code(
      arrow, 0, variant == Case::kBadArity ? kImplicit + 2 : kImplicit + 1);
  const auto nested = code({Op(O::kRETURNUNDEFINED)}, 0, kImplicit);
  char path[] = "/tmp/abcd-dynamic-method-XXXXXX";
  const auto fd = mkstemp(path);
  Check(fd >= 0);
  Check(write(fd, bytes.data(), bytes.size()) ==
        static_cast<ssize_t>(bytes.size()));
  Check(close(fd) == 0);
  auto file =
      std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.version = {12, 0, 6, 0};
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kRecord, kCode, {1, kType}, {5, kPool}, {}, {}});
  abc::RecordInfo record;
  record.offset = {kRecord};
  record.method_count = 5;
  record.field_count = 1;
  index.records.push_back(record);
  index.fields.push_back(
      {{kField},
       record.offset,
       {kModuleName},
       {},
       0,
       abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, kModule}});
  const auto add = [&](unsigned entity, std::optional<abc::CodeInfo> code_info,
                       std::string name) {
    abc::MethodInfo item{};
    item.offset = {entity};
    item.owner_offset = record.offset;
    item.code = code_info;
    item.name = std::move(name);
    item.name_utf16_length = item.name.size();
    if (entity == kChild || entity == kNested)
      item.access_flags = static_cast<unsigned>(abc::FunctionKind::kArrow)
                          << kKindShift;
    index.methods.push_back(std::move(item));
  };
  add(kCaller, caller, "caller");
  add(kCtor, derived ? std::optional{method} : std::nullopt, "Example");
  add(kMethod, derived ? std::optional{nested} : std::optional{method}, "run");
  add(kChild, child, "callback");
  add(kNested, nested, "nested");
  auto lookup =
      std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  auto roles = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  auto sites = std::get<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  auto classes = std::get<analysis::ClassMethodSites>(
      analysis::ClassMethodSites::Build(*file, header, index, lookup));
  auto range = classes.Find({kMethod});
  const bool has_child = escape == Escape::kNone || escape == Escape::kChild;
  Check(range.count == 1 &&
        sites.Find({kChild}).count == (has_child ? 1U : 0U));
  auto identity = MakeRouteInputIdentity(
      std::get<corpus::FileFingerprint>(file->Fingerprint()), header);
  identity.contract = variant == Case::kOldContract || escape == Escape::kV9
                          ? SourceContract::kLanguageSourceV9
                          : SourceContract::kLanguageSourceV10;
  auto modules = std::get<RecordModuleContext>(ReadRecordModuleContext(
      *file, header, index, record, abc::FilePackaging::kMerged));
  auto resolve = [&]() {
    if (!derived)
      return ClassTreeContext::Resolve(*file, header, index, lookup, roles,
                                       classes, range.first, identity);
    auto loaded = ReadFunctionValues(*file, header, index, {0}, identity,
                                     InputCaptureMode::kClosed);
    Check(std::holds_alternative<FileFunction>(loaded));
    const auto& parent = std::get<FileFunction>(loaded);
    Check(parent.values.classes.classes.size() == 1);
    return ClassTreeContext::ResolveConstructor(
        *file, header, index, lookup, roles, parent,
        parent.values.classes.classes.front().operation, identity);
  };
  auto resolved = resolve();
  Check(std::holds_alternative<ClassTreeContext>(resolved));
  FunctionContext context{std::get<ClassTreeContext>(std::move(resolved))};
  Check(context.Callable() == (derived ? CallableKind::kDerivedConstructor
                                       : CallableKind::kMethod) &&
        context.Mode() == Strictness::kStrict &&
        context.Frame().parameters == 1 &&
        context.Length() == (derived ? 0U : 1U));
  const auto dynamic =
      DynamicAsync::ReadMethod(*file, header, index, context, modules,
                               ModuleOwnerId{1}, lookup, roles, sites);
  if (derived) {
    if (variant != Case::kDerived) {
      Check(!dynamic);
    } else {
      Check(dynamic && dynamic->MatchesOwner(context));
      auto root = dynamic->BuildRoot(context, FunctionOwnerId{0}, dynamic);
      Check(root && root->abi && root->sources && dynamic->Covers(root->tree));
      const auto& tree = root->tree;
      Check(tree.callable == CallableKind::kDerivedConstructor &&
            tree.method == abc::EntityOffset{kCtor});
      std::vector<std::string> names;
      for (const auto& symbol : tree.symbols) {
        const auto& name = tree.names.at(symbol.name.value);
        names.emplace_back(name.begin(), name.end());
      }
      const auto printed = dynamic->Render(tree, names, "Example");
      Check(printed && printed->find("APPROXIMATE") != printed->npos);
      for (auto token : {"Reflect.construct", "new.target", "Reflect.apply",
                         "arguments", "service", "Example"})
        Check(printed->find(token) != printed->npos);
      Check(printed->find("super(") == printed->npos);
      Check(!dynamic->Render(tree, names));
    }
    Check(unlink(path) == 0);
    return;
  }

  const bool admitted =
      escape == Escape::kNone
          ? variant == Case::kRead || variant == Case::kWrite ||
                variant == Case::kChildImport
          : escape == Escape::kIterator || escape == Escape::kCall;
  if (!admitted) {
    Check(!dynamic);
    Check(unlink(path) == 0);
    return;
  }
  Check(dynamic && dynamic->MatchesOwner(context));
  const auto references = dynamic->FreeNames();
  Check(std::ranges::find(references, u"globalThis") != references.end() &&
        std::ranges::find(references, u"service") != references.end());
  auto root = dynamic->BuildRoot(context, FunctionOwnerId{0}, dynamic);
  Check(root && root->dynamic == dynamic && root->abi && root->sources);
  Check(root->sources->input_sites == dynamic->Body().instructions.size() &&
        root->sources->occurrences.size() == root->sources->input_sites);
  const auto& tree = root->tree;
  Check(dynamic->Covers(tree) && tree.method == abc::EntityOffset{kMethod} &&
        tree.callable == CallableKind::kMethod && tree.parameters.size() == 1 &&
        tree.modules.size() == 1 && root->abi->length == 1);
  std::vector<std::string> names;
  for (const auto& symbol : tree.symbols) {
    const auto& name = tree.names.at(symbol.name.value);
    names.emplace_back(name.begin(), name.end());
  }
  auto printed = dynamic->Render(tree, names);
  Check(printed && printed->find("APPROXIMATE") != printed->npos &&
        printed->find("service") != printed->npos &&
        printed->find("Reflect.apply") != printed->npos);
  if (escape == Escape::kNone) {
    Check(printed->find("((cells) =>") != printed->npos &&
          printed->find("this") != printed->npos);
    Check(printed->find("cells.slots[" + std::to_string(last) + "]") !=
          printed->npos);
  } else {
    const auto& raw = dynamic->Body();
    auto routes = std::get<analysis::ExceptionDispatch>(
        analysis::BuildExceptionDispatch(raw, header.profile));
    unsigned protected_sites = 0;
    for (const auto& site : raw.instructions) {
      const auto op = site.decoded.opcode;
      if (op != O::kCALLARG1_IMM8_V8 && op != O::kGETITERATOR_IMM8 &&
          op != O::kTHROW_IFNOTOBJECT_PREF_V8)
        continue;
      auto edge = routes.Find(site.offset);
      Check(edge && edge->handler_pc.value == handler);
      ++protected_sites;
    }
    Check(protected_sites == (escape == Escape::kCall ? 1U : 3U));
    Check(printed->find("Hole") != printed->npos &&
          printed->find(" = hole;") != printed->npos);
    // Nonthrowing copies can split one ABC try region across several
    // cases. Every throwing case must jump to the same payload return.
    const auto destination = [&](std::size_t operation) {
      Check(operation != printed->npos);
      const auto arm = printed->rfind("case '", operation);
      const auto guarded = printed->rfind("try {", operation);
      Check(arm < guarded && guarded < operation);
      constexpr std::string_view catch_prefix =
          "catch (reason) { pendingValue = reason; stage = ";
      const auto caught = printed->find(catch_prefix, operation);
      Check(caught < printed->find("case '", operation));
      const auto begin = caught + catch_prefix.size();
      const auto end = printed->find(';', begin);
      Check(end != printed->npos);
      return printed->substr(begin, end - begin);
    };
    const auto call = printed->find("Reflect.apply", printed->find("try {"));
    const auto target = destination(call);
    const auto label = printed->find("case " + target + ":");
    const auto result = printed->find("return pendingValue;", label);
    Check(label < result && result < printed->find("case '", label + 1));
    if (escape == Escape::kIterator) {
      const auto acquire = printed->find("Symbol.iterator", call);
      const auto check = printed->find("TypeError", acquire);
      Check(call < acquire && acquire < check);
      Check(destination(acquire) == target && destination(check) == target);
    }
  }
  Check(tree.home_object == HomeObjectBinding::kClass && !tree.inferred_name);
  root->tree.home_object = HomeObjectBinding::kNone;
  Check(!dynamic->Covers(tree) && !dynamic->Render(tree, names));
  root->tree.home_object = HomeObjectBinding::kClass;
  names.pop_back();
  Check(!dynamic->Render(tree, names));
  auto candidate =
      ModuleEnclosure::Build(*file, header, modules, identity, {1});
  Check(std::holds_alternative<ModuleEnclosure>(candidate));
  auto enclosure = std::get<ModuleEnclosure>(std::move(candidate));
  GlobalScope scope{};
  scope.module_enclosure = &enclosure;
  scope.family_destination = FamilySourceDestination::kJavaScriptModule;
  const auto prepare = [&](FamilySourceDestination destination) {
    FileFamily input{};
    input.members.push_back(FileFamilyMember{FamilyFunction{dynamic}});
    input.destination = destination;
    return FamilyTreeInput::Prepare(
        *file, header, index, std::move(input), context, &modules, {1}, &lookup,
        RecoveryMode::kCompleteOnly, nullptr, nullptr, &scope);
  };
  Check(std::holds_alternative<FamilyTreeFailure>(
      prepare(FamilySourceDestination::kCommonJs)));
  auto ready = prepare(scope.family_destination);
  Check(std::holds_alternative<FamilyTreeInput>(ready));
  auto built = std::get<FamilyTreeInput>(std::move(ready))
                   .Build(*file, header, index, context, &modules, {1}, &lookup,
                          RecoveryMode::kCompleteOnly, nullptr, &scope, {},
                          variant == Case::kWrite);
  Check(std::holds_alternative<ConstructedFamily>(built));
  auto& family = std::get<ConstructedFamily>(built);
  Check(family.members.size() == 1 && family.writes &&
        family.members.front().dynamic == dynamic);
  std::ostringstream output;
  auto draft =
      PrintClassFamilyDraft(family, *context.ClassContext(), output, &scope);
  Check(std::holds_alternative<PrintedFamilyDraft>(draft));
  const auto& rendered = std::get<PrintedFamilyDraft>(draft).members.front();
  Check(rendered.approximate && rendered.javascript_only &&
        !rendered.incomplete && rendered.module_binding &&
        output.str().find("APPROXIMATE") != std::string::npos &&
        output.str().find("run(") != std::string::npos &&
        output.str().find(escape == Escape::kNone ? "=>" : "catch (reason)") !=
            std::string::npos);
  std::ostringstream bad;
  Check(std::holds_alternative<TreePrintFailure>(
      PrintFamilyDraft(family, bad, &scope)));
  scope.family_destination = FamilySourceDestination::kCommonJs;
  Check(std::holds_alternative<TreePrintFailure>(
      PrintClassFamilyDraft(family, *context.ClassContext(), bad, &scope)));
  Check(unlink(path) == 0);
}
}  // namespace

int main() {
  for (auto variant :
       {Case::kDerived, Case::kBadSeed, Case::kBadCommitGuard,
        Case::kStaleReturn, Case::kWriteReceiver, Case::kUnprovedOuter})
    Verify(variant, 2, 7);
  for (auto example :
       {Escape::kIterator, Escape::kCall, Escape::kNoTry, Escape::kOnlyStore,
        Escape::kMissing, Escape::kDead, Escape::kNoImport, Escape::kCapture,
        Escape::kChild, Escape::kV9})
    Verify(Case::kRead, 2, 7, example);
  Verify(Case::kRead, 2, 7);
  Verify(Case::kWrite, 3, 29);
  Verify(Case::kChildImport, 4, 17);
  for (auto variant : {Case::kOuterRead, Case::kNested, Case::kOldContract,
                       Case::kNoFrame, Case::kParentDepth, Case::kBadSlot,
                       Case::kBeforeEntry, Case::kBeforeCreation,
                       Case::kBadArity, Case::kInvalidImport, Case::kNoImport})
    Verify(variant, 3, 7);
}

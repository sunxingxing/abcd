// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <unistd.h>

#include <algorithm>

#include "abcd/source/module_enclosure.h"
#include "analysis/ssa_fixture.h"
#include "dynamic_async.h"
#include "entry_literal.h"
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
constexpr unsigned kLiteral = 128, kName = 170, kSeed = 185, kShared = 330;
enum class Case {
  kRead,
  kWrite,
  kBadSlot,
  kBadDepth,
  kLocalWrite,
  kCtorWrite,
  kCtorLocal,
  kCtorBypass,
  kCtorOuter
};

void Verify(Case variant, std::string_view seed, std::uint8_t key, bool derived = false) {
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
  auto code = [&](const Bytes& body, std::uint8_t locals, std::uint8_t args) {
    // Every encoded ULEB in these small entities fits in one byte.
    Check(body.size() < 128);
    const auto start = static_cast<unsigned>(bytes.size());
    bytes.insert(bytes.end(),
                 {locals, args, static_cast<std::uint8_t>(body.size()), 0});
    bytes.insert(bytes.end(), body.begin(), body.end());
    return abc::CodeInfo{{start},
                         {start + kWord},
                         locals,
                         args,
                         static_cast<unsigned>(body.size()),
                         0};
  };
  // One ordinary instance method with a single formal parameter.
  word(kPool + 4 * kWord, kSeed);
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
  text(kSeed, seed);
  text(kShared, "isSharedModule");
  constexpr auto guard = O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16;
  constexpr auto high =
      static_cast<std::uint8_t>(static_cast<unsigned>(guard) >> kBits);
  // A saved entry accumulator has only dead reloads. After their projection
  // the module's first dispatch must choose the one-slot initialization.
  // Later visits are chosen by the unmodified external call result.
  Bytes entry{
      Op(O::kSTA_V8), 0, Op(O::kLDA_V8),   0, Op(O::kLDAI_IMM32), key, 0, 0, 0,
      Op(O::kSTA_V8), 1, Op(O::kJMP_IMM8), 12};
  const auto next = entry.size();
  entry.insert(entry.end(), {Op(O::kLDEXTERNALMODULEVAR_IMM8),
                             0,
                             Op(guard),
                             high,
                             2,
                             0,
                             Op(O::kCALLARG0_IMM8),
                             0,
                             Op(O::kSTA_V8),
                             1,
                             Op(O::kLDAI_IMM32),
                             key,
                             0,
                             0,
                             0,
                             Op(O::kSTRICTNOTEQ_IMM8_V8),
                             0,
                             1,
                             Op(O::kJEQZ_IMM8),
                             5,
                             Op(O::kLDA_V8),
                             0,
                             Op(O::kRETURNUNDEFINED),
                             Op(O::kLDA_V8),
                             0});
  const auto allocation = static_cast<unsigned>(entry.size());
  entry.insert(entry.end(),
               {Op(O::kNEWLEXENV_IMM8), 1, Op(O::kLDA_STR_ID16), 4, 0,
                Op(O::kSTLEXVAR_IMM4_IMM4), 0});
  if (derived)
    entry.insert(entry.end(), {Op(O::kLDEXTERNALMODULEVAR_IMM8), 0, Op(guard), high, 2, 0});
  else
    entry.push_back(Op(O::kLDHOLE));
  entry.insert(entry.end(), {Op(O::kSTA_V8),
                2, Op(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 0,
                0, 1, 0, 0, 0, 2});
  const auto repeat_entry = static_cast<std::uint8_t>(next - entry.size());
  entry.insert(entry.end(), {Op(O::kJMP_IMM8), repeat_entry});
  const auto caller = code(entry, 3, kImplicit);
  // A constructor can invalidate the class's captured module cell. A local
  // depth-zero write is safe only after a successful allocation on all paths.
  Bytes constructor;
  if (variant == Case::kCtorBypass)
    constructor = {Op(O::kLDEXTERNALMODULEVAR_IMM8),
                   0,
                   Op(guard),
                   high,
                   2,
                   0,
                   Op(O::kCALLARG0_IMM8),
                   0,
                   Op(O::kJEQZ_IMM8),
                   4};
  if (variant == Case::kCtorBypass || variant == Case::kCtorLocal ||
      variant == Case::kCtorOuter)
    constructor.insert(constructor.end(), {Op(O::kNEWLEXENV_IMM8), 1});
  if (!constructor.empty() || variant == Case::kCtorWrite)
    constructor.insert(
        constructor.end(),
        {Op(O::kLDTRUE), Op(O::kSTLEXVAR_IMM8_IMM8),
         static_cast<std::uint8_t>(variant == Case::kCtorOuter), 0});
  if (derived)
    constructor.insert(constructor.end(), {Op(O::kSUPERCALLTHISRANGE_IMM8_IMM8_V8), 0, 0, 0,
                                            Op(O::kRETURN)});
  else
    constructor.push_back(Op(O::kRETURNUNDEFINED));
  const auto ctor = code(constructor, 0, kImplicit);

  // The instance allocates a different environment. Its child reads slot
  // zero of the enclosing module, not this stored in the current frame.
  constexpr std::uint8_t size = 2;
  constexpr std::uint8_t locals = 3, scratch = 0, selector = 1, callback = 2,
                         receiver = locals + 2, argument = locals + kImplicit;
  const auto last = static_cast<std::uint8_t>(size - 1);
  Bytes body{Op(O::kLDA_V8), scratch,  Op(O::kLDAI_IMM32), key, 0, 0, 0,
             Op(O::kSTA_V8), selector, Op(O::kJMP_IMM8),   7};
  const auto repeat = body.size();
  body.insert(body.end(), {Op(O::kCALLARG1_IMM8_V8),
                           0,
                           callback,
                           Op(O::kSTA_V8),
                           selector,
                           Op(O::kLDAI_IMM32),
                           key,
                           0,
                           0,
                           0,
                           Op(O::kSTRICTNOTEQ_IMM8_V8),
                           0,
                           selector,
                           Op(O::kJEQZ_IMM8),
                           6,
                           Op(O::kLDLEXVAR_IMM8_IMM8),
                           0,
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
  body.insert(body.end(),
              {Op(O::kLDEXTERNALMODULEVAR_IMM8), 0, Op(guard), high, 2, 0});
  const auto back = static_cast<std::uint8_t>(repeat - body.size());
  body.insert(body.end(), {Op(O::kJMP_IMM8), back});
  const auto method = code(body, locals, kImplicit + 1);
  Bytes arrow;
  if (variant == Case::kWrite || variant == Case::kLocalWrite)
    arrow = {Op(O::kLDA_V8), kImplicit, Op(O::kSTLEXVAR_IMM8_IMM8),
             static_cast<std::uint8_t>(variant == Case::kWrite), 0};
  arrow.insert(
      arrow.end(),
      {Op(O::kLDLEXVAR_IMM8_IMM8),
       static_cast<std::uint8_t>(variant == Case::kBadDepth ? 2 : 1),
       static_cast<std::uint8_t>(variant == Case::kBadSlot), Op(O::kRETURN)});
  const auto child = code(arrow, 0, kImplicit + 1);
  char path[] = "/tmp/abcd-dynamic-entry-XXXXXX";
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
  record.method_count = 4;
  record.field_count = 2;
  index.records.push_back(record);
  index.fields.push_back(
      {{kField},
       record.offset,
       {kModuleName},
       {},
       0,
       abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, kModule}});
  index.fields.push_back(
      {{kField + 1},
       record.offset,
       {kShared},
       {},
       0,
       abc::FieldValue{abc::FieldValueEncoding::kSignedLeb, false}});
  const auto add = [&](unsigned entity, std::optional<abc::CodeInfo> code_info,
                       std::string name) {
    abc::MethodInfo item{};
    item.offset = {entity};
    item.owner_offset = record.offset;
    item.code = code_info;
    item.name = std::move(name);
    item.name_utf16_length = item.name.size();
    if (entity == kChild)
      item.access_flags = static_cast<unsigned>(abc::FunctionKind::kArrow)
                          << kKindShift;
    if (entity == kCtor)
      item.access_flags =
          static_cast<unsigned>(abc::FunctionKind::kBaseConstructor)
          << kKindShift;
    index.methods.push_back(std::move(item));
  };
  add(kCaller, caller, "func_main_0");
  add(kCtor, ctor, "Example");
  add(kMethod, method, "run");
  add(kChild, child, "callback");
  auto lookup =
      std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  auto roles = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  auto sites = std::get<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  auto classes = std::get<analysis::ClassMethodSites>(
      analysis::ClassMethodSites::Build(*file, header, index, lookup));
  auto range = classes.Find({kMethod});
  Check(range.count == 1 && sites.Find({kChild}).count == 1);
  auto identity = MakeRouteInputIdentity(
      std::get<corpus::FileFingerprint>(file->Fingerprint()), header);
  identity.contract = SourceContract::kLanguageSourceV10;
  auto modules = std::get<RecordModuleContext>(ReadRecordModuleContext(
      *file, header, index, record, abc::FilePackaging::kMerged));
  FunctionContext context{std::get<ClassTreeContext>(ClassTreeContext::Resolve(
      *file, header, index, lookup, roles, classes, range.first, identity,
      FamilySourceDestination::kJavaScriptModule))};
  EntryFrameAttempt attempt;
  auto read = ReadFunctionValues(
      *file, header, index, {0}, identity, InputCaptureMode::kConditional,
      &modules, nullptr, nullptr, FunctionBodyMode::kOriginal, nullptr, &lookup,
      0, {}, nullptr, nullptr, &attempt);
  Check(std::holds_alternative<FileFunction>(read));
  auto& source = std::get<FileFunction>(read);
  Check(attempt.allocation == abc::CodeOffset{allocation});
  const ClassCreator raw{source};
  const auto creator = raw.AsModuleEntry();
  const auto site = creator.Site(context);
  Check(site && source.input.IsCreatorOf(context, record.offset, *site));
  const auto operation = creator.Graph().input.sites.at(site->value);
  Check(operation.has_value());
  const auto frames = creator.EntryFramesAt(*operation);
  Check(frames.value == 1 &&
        frames.coverage == analysis::EntryFrameCoverage::kModuleChain);
  const auto literal = [&](ClassCreator input) {
    return ReadEntryLiteral(*file, header, index, lookup, input, context);
  };
  const std::u16string expected(seed.begin(), seed.end());
  Check(!literal({}) && !literal(raw));
  const bool protected_literal =
      variant != Case::kWrite && variant != Case::kCtorWrite &&
      variant != Case::kCtorBypass && variant != Case::kCtorOuter;
  const auto initial = literal(creator);
  FunctionContext ctor_context{std::get<ClassTreeContext>(ClassTreeContext::ResolveConstructor(
      *file, header, index, lookup, roles, creator, *operation, identity))};
  Check(ctor_context.Callable() == (derived ? CallableKind::kDerivedConstructor
                                           : CallableKind::kBaseConstructor));
  const auto ctor_literal = [&](ClassCreator input) {
    return ReadEntryLiteral(*file, header, index, lookup, input, ctor_context);
  };
  Check(!ctor_literal({}) && !ctor_literal(raw));
  if (derived && protected_literal)
    Check(ctor_literal(creator) == expected);
  else
    Check(!ctor_literal(creator));
  if (protected_literal)
    Check(initial == expected);
  else
    Check(!initial);

  // Reject a stale working view, even if it still names this class site.
  auto& instructions = source.body.instructions;
  auto load = std::ranges::find_if(instructions, [](const auto& item) {
    return item.decoded.opcode == O::kLDA_STR_ID16;
  });
  Check(load != instructions.end());
  auto& operand = load->decoded.operands[0].raw_bits;
  const auto original = operand;
  operand = 2;
  Check(!literal(creator));
  Check(!ctor_literal(creator));
  operand = original;
  Check(literal(creator) == initial);

  const auto with_creator = [&](ClassCreator input) {
    return DynamicAsync::ReadMethod(*file, header, index, context, modules,
                                    ModuleOwnerId{1}, lookup, roles, sites,
                                    input);
  };
  Check(!with_creator({}) && !with_creator(raw));
  auto dynamic = with_creator(creator);
  Check(unlink(path) == 0);
  if (!protected_literal || variant == Case::kBadDepth ||
      variant == Case::kBadSlot) {
    Check(!dynamic);
    return;
  }
  Check(dynamic && dynamic->MatchesOwner(context));
  auto root = dynamic->BuildRoot(context, FunctionOwnerId{0}, dynamic);
  Check(root && root->abi && root->sources && dynamic->Covers(root->tree));
  std::vector<std::string> names;
  for (const auto& symbol : root->tree.symbols) {
    const auto& name = root->tree.names.at(symbol.name.value);
    names.emplace_back(name.begin(), name.end());
  }
  const auto printed = dynamic->Render(root->tree, names);
  Check(printed && printed->find("APPROXIMATE") != printed->npos &&
        printed->find("service") != printed->npos &&
        printed->find("this") != printed->npos);
  const auto initial_position =
      printed->find("let cells = {slots: [\"" + std::string(seed) + "\"]}");
  const auto allocation_site =
      printed->find("previous: cells.slots", initial_position);
  const auto factory = printed->find("((cells) =>", allocation_site);
  const auto load_previous = printed->find("cells.previous[0]", factory);
  Check(initial_position < allocation_site && allocation_site < factory &&
        factory < load_previous && load_previous != printed->npos);
}
}  // namespace

int main() {
  for (auto variant : {Case::kRead, Case::kWrite, Case::kCtorLocal,
                       Case::kCtorWrite, Case::kCtorBypass, Case::kCtorOuter})
    Verify(variant, "iris", 23, true);
  Verify(Case::kRead, "amber", 7);
  Verify(Case::kRead, "violet", 39);
  for (auto variant : {Case::kWrite, Case::kBadSlot, Case::kBadDepth,
                       Case::kLocalWrite, Case::kCtorWrite, Case::kCtorLocal,
                       Case::kCtorBypass, Case::kCtorOuter})
    Verify(variant, "amber", 7);
}

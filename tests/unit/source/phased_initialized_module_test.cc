// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/class_tree.h"
#include "../../../src/source/family_file.h"
#include "../../../src/source/phased_function_file.h"
#include "../../../src/analysis/phased_value_import.h"
#include "analysis/ssa_fixture.h"
#include <unistd.h>
#include <algorithm>
#include <sstream>

namespace {
using namespace abcd;
using namespace abcd::source;
using namespace abcd::analysis;
constexpr std::uint32_t kPool = 64, kLiteral = 160, kKey = 4096, kCaller = 256,
    kCtor = 300, kReader = 340, kCode = 8192;
constexpr unsigned kByteBits = 8, kKindShift = 8, kUlebBits = 7;
constexpr std::uint8_t kUlebPayload = 0x7f, kContinuation = 0x80;
std::uint8_t Op(abc::Opcode op) {return static_cast<std::uint8_t>(op);}
void Uleb(std::vector<std::uint8_t>& out, std::uint32_t value) {
  do {auto byte = static_cast<std::uint8_t>(value & kUlebPayload); value >>= kUlebBits;
    out.push_back(byte | (value ? kContinuation : 0));} while (value);
}
abc::CodeInfo Append(std::vector<std::uint8_t>& bytes, std::span<const std::uint8_t> code,
    std::uint32_t locals, std::uint32_t args, bool caught = false) {
  const auto offset = static_cast<std::uint32_t>(bytes.size());
  Uleb(bytes, locals); Uleb(bytes, args); Uleb(bytes, code.size()); Uleb(bytes, caught ? 1 : 0);
  const auto start = static_cast<std::uint32_t>(bytes.size()); bytes.insert(bytes.end(), code.begin(), code.end());
  if (caught) {Uleb(bytes, 0); Uleb(bytes, code.size() - 1); Uleb(bytes, 1);
    Uleb(bytes, 0); Uleb(bytes, code.size() - 1); Uleb(bytes, 1);}
  return {{offset}, {start}, locals, args, static_cast<std::uint32_t>(code.size()), caught ? 1U : 0U};
}
// try { if (p && p(class {})) return true; return false; } catch { return; }
void LazyBaseClass() {
  using O = abc::Opcode;
  std::vector<std::uint8_t> bytes(kCode);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (unsigned i = 0; i < sizeof(value); ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (kByteBits * i));
  };
  word(kPool, kCtor); word(kPool + 4, kLiteral); word(kPool + 8, kCaller);
  word(kLiteral, 2);
  bytes[kLiteral + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger);
  const std::uint8_t outer[]{Op(O::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 2, 0, 1, Op(O::kRETURN)};
  const std::uint8_t ctor[]{Op(O::kRETURNUNDEFINED)};
  const std::uint8_t caller[]{
      Op(O::kLDA_V8), 4, Op(O::kISTRUE), Op(O::kJEQZ_IMM8), 26,
      Op(O::kLDHOLE), Op(O::kSTA_V8), 0,
      Op(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 0, 0, 1, 0, 0, 0, 0,
      Op(O::kSTA_V8), 0, Op(O::kLDA_V8), 4, Op(O::kCALLARG1_IMM8_V8), 0, 0,
      Op(O::kISTRUE), Op(O::kJEQZ_IMM8), 4, Op(O::kLDTRUE), Op(O::kRETURN),
      Op(O::kLDFALSE), Op(O::kRETURN), Op(O::kRETURNUNDEFINED)};
  const abc::CodeInfo code[]{Append(bytes, caller, 1, 4, true), Append(bytes, ctor, 0, 3),
      Append(bytes, outer, 0, 3)};
  char path[] = "/tmp/abcd-lazy-class-XXXXXX";
  auto fd = mkstemp(path); test::Check(fd >= 0);
  test::Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) && close(fd) == 0);
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  abc::Header header; header.kind = abc::AbcKind::kDynamic; header.layout = abc::DynamicLayout{};
  header.profile = abc::ProfileId::kDynamic1206; header.version = {12,0,6,0}; header.file_size = bytes.size();
  abc::MetadataIndex index; index.regions.push_back({kCaller, static_cast<std::uint32_t>(bytes.size()), {}, {3, kPool}, {}, {}});
  index.methods.resize(3); const std::uint32_t offsets[]{kCaller, kCtor, kReader};
  for (std::size_t i = 0; i < 3; ++i) {
    auto& method = index.methods[i]; method.offset = {offsets[i]}; method.owner_offset = {128}; method.code = code[i];
    method.name = i == 1 ? "Base" : "create"; method.name_utf16_length = method.name.size();
    method.access_flags = static_cast<std::uint32_t>(i < 2 ? abc::FunctionKind::kBaseConstructor : abc::FunctionKind::kNone) << kKindShift;
  }
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(*file, header, index, lookup));
  const auto functions = std::get<FunctionCreationSites>(FunctionCreationSites::Build(*file, header, index, lookup));
  const auto classes = std::get<ClassMethodSites>(ClassMethodSites::Build(*file, header, index, lookup));
  auto identity = MakeRouteInputIdentity(std::get<corpus::FileFingerprint>(file->Fingerprint()), header);
  identity.contract = SourceContract::kLanguageSourceV2;
  const auto sites = functions.Find({kCaller}); test::Check(sites.count == 1);
  FunctionContext context{std::get<CreationTreeContext>(CreationTreeContext::Resolve(
      *file, header, index, lookup, roles, functions, sites.first, identity))};
  const auto read = [&] {
    return std::get<FileFamily>(ReadFunctionFamily(*file, header, index, lookup, roles, functions,
        context.Position(), identity, nullptr, &context, {}, FamilyClassMode::kReject, nullptr, {}, nullptr, &classes));
  };
  const auto family = read();
  const GlobalScope globals{};
  auto prepared = std::get<FamilyTreeInput>(FamilyTreeInput::Prepare(
      *file, header, index, read(), context, nullptr, {}, &lookup, RecoveryMode::kCompleteOnly, nullptr, nullptr, &globals));
  auto trees = std::get<ConstructedFamily>(std::move(prepared).Build(
      *file, header, index, context, nullptr, {}, &lookup, RecoveryMode::kCompleteOnly, nullptr, &globals));
  test::Check(std::holds_alternative<FamilyWrites>(VerifyFamilyWrites(index, family, trees, &lookup)));
  auto& tree = trees.members.front().tree;
  test::Check(!tree.hole);
  const auto& graph = family.members.front().function.Graph();
  unsigned holes = 0;
  for (const auto& placement : tree.operations) {
    if (std::holds_alternative<ValueHole>(graph.ops[placement.operation.value].operation)) {
      test::Check(std::holds_alternative<AnchorId>(placement.node));
      ++holes;
    }
  }
  test::Check(holes == 1);
  unsigned created = 0;
  for (auto& node : tree.expressions) {
    auto* cls = std::get_if<ClassExpr>(&node.expression);
    if (!cls) continue;
    test::Check(!cls->heritage);
    auto definition = std::const_pointer_cast<ClassTree>(cls->definition);
    definition->phase_binding.reset();
    test::Check(std::holds_alternative<FamilyWriteFailure>(VerifyFamilyWrites(index, family, trees, &lookup)));
    ++created;
  }
  test::Check(created == 1);
  test::Check(unlink(path) == 0);
}
void Run(bool initialized, bool late = false, std::uint32_t count = 1) {
  std::vector<std::uint8_t> bytes(kCode);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (unsigned i = 0; i < sizeof(value); ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (kByteBits * i));
  };
  word(kPool, kCtor); word(kPool + sizeof(kCtor), kLiteral);
  // An actual class member reads a local module slot inside its own catch.
  // Initializing after class creation never grants an entry premise.
  word(kLiteral, 8); auto at = kLiteral + sizeof(std::uint32_t);
  for (std::uint32_t i = 0; i < 1; ++i) {
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kString); word(at, kKey); at += sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kMethod); word(at, kReader); at += sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kMethodAffiliate); bytes[at++] = 1; bytes[at++] = 0;
    bytes[kKey] = 9; std::copy_n("body", 4, bytes.begin() + kKey + 1);
  }
  bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger); word(at, 1);
  std::vector<std::uint8_t> caller{Op(abc::Opcode::kLDHOLE), Op(abc::Opcode::kSTA_V8), 0,
      Op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 0, 0, 1, 0, 0, 0, 0,
      Op(abc::Opcode::kRETURN)};
  constexpr std::uint8_t kModuleSlot = 7;
  const std::uint8_t store[]{Op(abc::Opcode::kLDAI_IMM32), 42, 0, 0, 0,
      Op(abc::Opcode::kSTMODULEVAR_IMM8), kModuleSlot};
  if (initialized && !late) caller.insert(caller.begin(), std::begin(store), std::end(store));
  if (late) caller.insert(caller.end() - 1, std::begin(store), std::end(store));
  const std::uint8_t ctor[]{Op(abc::Opcode::kRETURNUNDEFINED)};
  std::vector<std::uint8_t> reader;
  for (std::uint32_t read = 0; read < count; ++read)
    reader.insert(reader.end(), {Op(abc::Opcode::kLDLOCALMODULEVAR_IMM8), kModuleSlot});
  reader.insert(reader.end(), {Op(abc::Opcode::kRETURN), Op(abc::Opcode::kRETURNUNDEFINED)});
  const abc::CodeInfo code[]{Append(bytes, caller, 1, 3), Append(bytes, ctor, 0, 3),
      Append(bytes, reader, 1, 4, true)};
  char path[] = "/tmp/abcd-class-member-gap-XXXXXX";
  auto fd = mkstemp(path); test::Check(fd >= 0);
  test::Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) && close(fd) == 0);
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  abc::Header header; header.kind = abc::AbcKind::kDynamic; header.layout = abc::DynamicLayout{};
  header.profile = abc::ProfileId::kDynamic1206; header.version = {12,0,6,0}; header.file_size = bytes.size();
  abc::MetadataIndex index; index.regions.push_back({kCaller, static_cast<std::uint32_t>(bytes.size()), {}, {2, kPool}, {}, {}});
  index.methods.resize(3); const std::uint32_t offsets[]{kCaller, kCtor, kReader};
  for (std::size_t i = 0; i < 3; ++i) {
    auto& method = index.methods[i]; method.offset = {offsets[i]}; method.owner_offset = {128}; method.code = code[i];
    method.name = i == 1 ? "Known" : "body"; method.name_utf16_length = method.name.size();
    method.access_flags = static_cast<std::uint32_t>(i < 2 ? abc::FunctionKind::kBaseConstructor : abc::FunctionKind::kNone) << kKindShift;
  }
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(*file, header, index, lookup));
  const auto functions = std::get<FunctionCreationSites>(FunctionCreationSites::Build(*file, header, index, lookup));
  const auto classes = std::get<ClassMethodSites>(ClassMethodSites::Build(*file, header, index, lookup));
  const auto identity = MakeRouteInputIdentity(std::get<corpus::FileFingerprint>(file->Fingerprint()), header);
  const auto creator = std::get<FileFunction>(ReadFunctionValues(*file, header, index, {0}, identity, InputCaptureMode::kClosed));
  const auto creation = creator.values.classes.classes.front().operation;
  const auto occurrence = classes.Find({kReader}); test::Check(occurrence.count == 1);
  const FunctionContext context{std::get<ClassTreeContext>(ClassTreeContext::Resolve(
      *file, header, index, lookup, roles, classes, occurrence.first, identity))};
  const ParentModuleInput parent{creator.input, {creator.values.graph.origins[
      creator.values.graph.ops[creation.value].origin.value].site.value}};
  // Exercise ordinary entry facts against the same parent, without the catch.
  const auto ordinary = FunctionInput::Build(identity, {kReader}, creator.input.Record(),
      test::Body(std::span(reader).first(reader.size() - 1)), context.Frame(),
      InputCaptureMode::kConditional, &context, &parent);
  if (initialized && !late) {
    // Model a phased creator whose cleanup shortened the code preceding
    // the class. The ordinary constructor still inherits the original PC.
    auto resolved = ClassTreeContext::ResolveConstructor(*file, header, index, lookup, roles,
                                                         creator, creation, identity);
    auto& constructor = std::get<ClassTreeContext>(resolved);
    auto& site = *const_cast<ClassConstructorSite*>(constructor.Constructor());
    const auto working = site.pc;
    const abc::CodeOffset original{working.value + 5};
    site.original_pc = original;
    const FunctionContext owner{std::move(constructor)};
    const auto& slots = creator.input.InitializedModulesBefore(parent.creation);
    const auto build = [&](abc::CodeOffset pc) {
      const InheritedModuleInput inherited{slots, identity, creator.input.Record(), creator.input.Method(), pc};
      return FunctionInput::Build(identity, {kCtor}, creator.input.Record(),
          test::Body(std::span(reader).first(reader.size() - 1)), owner.Frame(),
          InputCaptureMode::kConditional, &owner, nullptr, GlobalReadValues::kUnknown, &inherited);
    };
    const auto inherited = build(original);
    const auto& input = std::get<FunctionInput>(inherited);
    const auto premises = input.InitializedModuleReads();
    test::Check(premises.size() == count);
    for (const auto& read : premises)
      test::Check(read.creation_pc == original && !read.store);
    const auto verify = [&](abc::CodeOffset pc) {
      return VerifyInheritedModuleReads(slots, creator.input.Method(), pc, input.EntryModules(), premises);
    };
    test::Check(std::holds_alternative<std::uint64_t>(verify(original)));
    test::Check(std::get<FunctionInputError>(verify(working)) == FunctionInputError::kModuleOwner);
    test::Check(std::holds_alternative<FunctionInputFailure>(build(working)));
    const auto& child = std::get<FunctionInput>(ordinary);
    const auto reads = child.InitializedModuleReads();
    test::Check(reads.size() == count);
    for (std::uint32_t i = 0; i < count; ++i) {
      test::Check(reads[i].instruction == InstructionId{i} &&
                  reads[i].store == InstructionId{1} && reads[i].creator == creator.input.Method());
    }
    test::Check(std::holds_alternative<std::uint64_t>(
        VerifyInitializedModuleReads(parent.parent, parent.creation, child)));
  } else {
    test::Check(std::holds_alternative<FunctionInputFailure>(ordinary));
  }
  auto result = FilePhasedFunction::Read(*file, header, index, context, nullptr,
      InputCaptureMode::kConditional, &parent);
  if (!initialized || late) test::Check(std::holds_alternative<PhasedFileFailure>(result));
  else {
    test::Check(std::holds_alternative<FilePhasedFunction>(result));
    const auto& child = std::get<FilePhasedFunction>(result);
    test::Check(child.InitializedModuleReads().size() == count);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyInitializedModuleReads(
        parent.parent, parent.creation, child)));
    const auto& graph = child.Phases().Graph();
    const auto phases = child.Phases().TreeInput(child.Body()).input;
    test::Check(!graph.guarded_catches && !graph.environment_renewal);
    test::Check(!phases.environments.demand && !phases.environments.renewal);
    auto guards = std::get<ModuleGuards>(BuildPhasedModuleGuards(phases, graph));
    test::Check(guards.pairs.size() == count);
    for (const auto& read : guards.pairs) test::Check(!read.guard);
    std::vector<ModuleEvaluation> bindings;
    for (const auto& read : guards.pairs)
      bindings.push_back({read, std::get<ValueModuleRead>(graph.ops[read.read.value].operation), {{1}, {7}}});
    const auto evaluation = BuildPhasedEvaluationPlan(graph, IncomingCells::kReject, {}, bindings);
    test::Check(std::holds_alternative<EvaluationPlan>(evaluation));
    auto altered_proof = phases.proof; altered_proof.initialized_modules = {};
    const PhasedValueInput altered{phases.flow, phases.ssa, phases.environments, phases.values, altered_proof, phases.frame};
    test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(graph, altered)));
    guards.pairs.pop_back();
    test::Check(std::holds_alternative<ModuleGuardError>(VerifyPhasedModuleGuards(phases, graph, guards)));
    auto missing = parent; missing.creation = {0};
    test::Check(std::holds_alternative<PhasedFileFailure>(FilePhasedFunction::Read(*file, header, index,
        context, nullptr, InputCaptureMode::kConditional, &missing)));
  }
  test::Check(unlink(path) == 0);
}
}
int main() {LazyBaseClass(); Run(true); Run(false); Run(true, true); Run(true, false, 200); Run(true, false, 201);}

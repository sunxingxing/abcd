// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/module_capture_prefix.h"
#include "../../../src/source/family_cells.h"
#include "../../../src/source/default_body.h"
#include "../../../src/source/default_functions.h"
#include "../../../src/source/capture_requirement.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>
#include <unistd.h>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
constexpr std::uint32_t kPool = 64, kParent = 256, kMiddle = 300, kChild = 340, kCode = 512;
constexpr unsigned kByteBits = 8, kKindShift = 8, kUlebBits = 7;
constexpr std::uint8_t kUlebPayload = 0x7f, kContinuation = 0x80;
std::uint8_t Op(abc::Opcode value) { return static_cast<std::uint8_t>(value); }
void Uleb(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
  do {
    auto byte = static_cast<std::uint8_t>(value & kUlebPayload); value >>= kUlebBits;
    bytes.push_back(byte | (value ? kContinuation : 0));
  } while (value);
}
abc::CodeInfo Append(std::vector<std::uint8_t>& bytes, std::vector<std::uint8_t> code, bool caught,
    std::uint32_t parameters = 0, std::uint32_t protected_start = 0,
    std::vector<std::uint8_t> recovery = {}) {
  const auto handler = static_cast<std::uint32_t>(code.size());
  if (caught && recovery.empty()) recovery.push_back(Op(abc::Opcode::kRETURNUNDEFINED));
  code.insert(code.end(), recovery.begin(), recovery.end());
  const auto offset = static_cast<std::uint32_t>(bytes.size());
  constexpr std::uint32_t kLocals = 1, kImplicitArguments = 3;
  Uleb(bytes, kLocals); Uleb(bytes, kImplicitArguments + parameters); Uleb(bytes, code.size()); Uleb(bytes, caught ? 1 : 0);
  const auto start = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), code.begin(), code.end());
  if (caught) {
    Uleb(bytes, protected_start); Uleb(bytes, handler - protected_start); Uleb(bytes, 1);
    Uleb(bytes, 0); Uleb(bytes, handler); Uleb(bytes, recovery.size());
  }
  return {{offset}, {start}, kLocals, kImplicitArguments + parameters, static_cast<std::uint32_t>(code.size()), caught ? 1U : 0U};
}
struct ProtectedBody {
  std::vector<std::uint8_t> code;
  std::uint32_t start;
  std::vector<std::uint8_t> recovery;
};
enum class ForwardObject { kAbsent, kData, kEscape };
enum class Access { kNone, kGuarded, kRead, kWrite };
void AccessCode(std::vector<std::uint8_t>& code, Access access, std::uint8_t depth = 0) {
  if (access == Access::kNone) return;
  if (access == Access::kWrite) code.push_back(Op(abc::Opcode::kLDUNDEFINED));
  code.insert(code.end(), {Op(access == Access::kWrite ? abc::Opcode::kSTLEXVAR_IMM4_IMM4 :
      abc::Opcode::kLDLEXVAR_IMM4_IMM4), depth}); // imm4 depth, slot zero.
  if (access == Access::kGuarded) {
    constexpr auto guard = static_cast<std::uint16_t>(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
    code.insert(code.end(), {static_cast<std::uint8_t>(guard), static_cast<std::uint8_t>(guard >> kByteBits), 0, 0});
  }
}
void CreationCode(std::vector<std::uint8_t>& code, std::uint8_t target) {
  code.insert(code.end(), {Op(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8), 0, target, 0, 0});
}
// File-backed input owners over hand-assembled decoded semantics. The middle
// is deliberately imported through the phased route without a user handler;
// this is the working IR shape left by async completion normalization. No
// source receipt or compiler-layout admission is manufactured by this test.
struct Fixture {
  char path[64] = "/tmp/abcd-family-cells-XXXXXX";
  std::unique_ptr<corpus::AbcFile> file;
  abc::Header header;
  abc::MetadataIndex index;
  std::optional<abc::MethodLookup> lookup;
  std::optional<MethodRoleIndex> roles;
  std::optional<FunctionCreationSites> sites;
  RouteInputIdentity identity;

  Fixture(Access own, Access child, bool caught, unsigned creations = 1,
      SourceContract contract = SourceContract::kLanguageSourceV1,
      Access default_capture = Access::kNone, bool local_environment = false,
      bool signature_default = false, bool signature_local = false,
      std::optional<ProtectedBody> protected_body = {}, ForwardObject object = ForwardObject::kAbsent) {
    const bool entry = default_capture != Access::kNone;
    std::vector<std::uint8_t> bytes(kCode);
    const auto word = [&](std::size_t at, std::uint32_t value) {
      for (unsigned i = 0; i < sizeof(value); ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (kByteBits * i));
    };
    word(kPool, kMiddle); word(kPool + sizeof(kMiddle), kChild);
    std::vector<std::uint8_t> parent{Op(abc::Opcode::kNEWLEXENV_IMM8), 1};
    CreationCode(parent, 0);
    parent.insert(parent.end(), {Op(abc::Opcode::kDEBUGGER), Op(abc::Opcode::kLDUNDEFINED),
        Op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0, Op(abc::Opcode::kRETURNUNDEFINED)});
    if (object != ForwardObject::kAbsent) {
      // A primitive data literal at slot 2 and a property name at slot 3.
      constexpr std::uint32_t literal = 400, key = 440;
      word(kPool + 8, literal); word(kPool + 12, key);
      word(literal, 4);
      bytes[literal + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
      word(literal + 5, key);
      bytes[literal + 9] = static_cast<std::uint8_t>(abc::LiteralTag::kNull);
      bytes[key] = 3; bytes[key + 1] = 'v';
      using O = abc::Opcode;
      parent = {Op(O::kNEWLEXENV_IMM8), 1};
      CreationCode(parent, 0);
      parent.insert(parent.end(), {Op(O::kSTA_V8), 5,
          Op(O::kCREATEOBJECTWITHBUFFER_IMM8_ID16), 0, 2, 0, Op(O::kSTA_V8), 0,
          Op(O::kLDA_V8), std::uint8_t(object == ForwardObject::kEscape ? 5 : 4),
          Op(O::kDEFINEPROPERTYBYNAME_IMM8_ID16_V8), 1, 3, 0, 0,
          Op(O::kLDA_V8), 4, Op(O::kCALLARG1_IMM8_V8), 2, 0,
          Op(O::kLDUNDEFINED), Op(O::kSTLEXVAR_IMM4_IMM4), 0, Op(O::kRETURNUNDEFINED)});
    }
    std::vector<std::uint8_t> middle;
    if (local_environment) middle.insert(middle.end(), {Op(abc::Opcode::kNEWLEXENV_IMM8), 1});
    constexpr std::uint8_t kFirstParameter = 4;
    if (entry) {
      middle = {Op(abc::Opcode::kLDA_V8), kFirstParameter, Op(abc::Opcode::kSTA_V8), 0,
          Op(abc::Opcode::kLDUNDEFINED), Op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8), 0, 0};
      const auto branch = middle.size();
      middle.insert(middle.end(), {Op(abc::Opcode::kJNEZ_IMM8), 0});
      AccessCode(middle, default_capture);
      middle.insert(middle.end(), {Op(abc::Opcode::kSTA_V8), kFirstParameter});
      middle[branch + 1] = static_cast<std::uint8_t>(middle.size() - branch);
    }
    AccessCode(middle, own, local_environment ? 1 : 0);
    for (unsigned i = 0; i < creations; ++i) CreationCode(middle, 1);
    if (entry) middle.insert(middle.end(), {Op(abc::Opcode::kLDA_V8), kFirstParameter, Op(abc::Opcode::kRETURN)});
    else middle.push_back(Op(abc::Opcode::kRETURNUNDEFINED));
    if(signature_default) {
      middle={Op(abc::Opcode::kNEWLEXENV_IMM8),1,Op(abc::Opcode::kLDA_V8),kFirstParameter,
          Op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0,Op(abc::Opcode::kLDLEXVAR_IMM4_IMM4),0,
          Op(abc::Opcode::kSTA_V8),0,Op(abc::Opcode::kLDUNDEFINED),Op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8),0,0};
      const auto branch=middle.size();middle.insert(middle.end(),{Op(abc::Opcode::kJNEZ_IMM8),0});
      CreationCode(middle,1);middle.insert(middle.end(),{Op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});
      middle[branch+1]=static_cast<std::uint8_t>(middle.size()-branch);
      for (unsigned i = 1; i < creations; ++i) CreationCode(middle, 1);
      middle.push_back(Op(abc::Opcode::kRETURNUNDEFINED));
    }
    std::vector<std::uint8_t> leaf; AccessCode(leaf, child, signature_default?(signature_local?0:1):(local_environment ? 1 : 0));
    // A real throwing operation makes the handler reachable independently of
    // the lexical access (which Round B will project as an extra throw point).
    if (caught) leaf.insert(leaf.end(), {Op(abc::Opcode::kLDA_V8), 1, Op(abc::Opcode::kCALLARG0_IMM8), 0});
    leaf.push_back(Op(abc::Opcode::kRETURNUNDEFINED));
    const abc::CodeInfo codes[]{Append(bytes, parent, false, object == ForwardObject::kAbsent ? 0 : 2),
        protected_body ? Append(bytes, protected_body->code, true, 0, protected_body->start, protected_body->recovery)
                       : Append(bytes, middle, false, (entry||signature_default) ? 1 : 0), Append(bytes, leaf, caught)};
    const auto fd = mkstemp(path); test::Check(fd >= 0);
    test::Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) && close(fd) == 0);
    file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
    header.kind = abc::AbcKind::kDynamic; header.layout = abc::DynamicLayout{};
    header.profile = abc::ProfileId::kDynamic1206; header.version = {12, 0, 6, 0}; header.file_size = bytes.size();
    index.regions.push_back({kParent, static_cast<std::uint32_t>(bytes.size()), {}, {object == ForwardObject::kAbsent ? 2U : 4U, kPool}, {}, {}});
    const std::uint32_t offsets[]{kParent, kMiddle, kChild};
    for (unsigned i = 0; i < 3; ++i) {
      abc::MethodInfo method{}; method.offset = {offsets[i]}; method.owner_offset = {128}; method.code = codes[i];
      method.name = "body"; method.name_utf16_length = method.name.size();
      method.access_flags = static_cast<std::uint32_t>(abc::FunctionKind::kBaseConstructor) << kKindShift;
      index.methods.push_back(std::move(method));
    }
    lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
    roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(*file, header, index, *lookup));
    sites = std::get<FunctionCreationSites>(FunctionCreationSites::Build(*file, header, index, *lookup));
    identity = MakeRouteInputIdentity(std::get<corpus::FileFingerprint>(file->Fingerprint()), header);
    identity.contract = contract;
  }
  ~Fixture() { test::Check(unlink(path) == 0); }
  FamilyFunction Read(abc::MethodPosition method, bool phased) const {
    if (!phased) return std::get<FileFunction>(ReadFunctionValues(*file, header, index, method, identity, InputCaptureMode::kConditional));
    const auto found = sites->Find(index.methods[method.value].offset);
    test::Check(found.count != 0);
    const FunctionContext context{std::get<CreationTreeContext>(CreationTreeContext::Resolve(
        *file, header, index, *lookup, *roles, *sites, found.first, identity))};
    auto result = FilePhasedFunction::Read(*file, header, index, context, nullptr, InputCaptureMode::kConditional);
    test::Check(std::holds_alternative<FilePhasedFunction>(result));
    return std::get<FilePhasedFunction>(std::move(result));
  }
  FamilyCreation Edge(const FamilyFunction& parent, FamilyId owner, InstructionId site) const {
    if (const auto* phase = parent.Phase()) {
      const auto input = phase->Phases().TreeInput(phase->Body()).input;
      for (std::size_t n = 0; n < input.flow.nodes.size(); ++n) {
        const auto& node = input.flow.nodes[n];
        if (node.instruction != site || node.phase != ExceptionPhase::kBefore) continue;
        auto binding = std::get<CreationBinding>(BindExceptionCreation(*file, header, index, *lookup,
            parent.Method(), parent.Body(), input.flow, input.environments, {static_cast<std::uint32_t>(n)}));
        for (std::size_t op = 0; op < parent.Graph().ops.size(); ++op) {
          const auto& operation = parent.Graph().ops[op];
          if (std::holds_alternative<ValueFunctionCreation>(operation.operation) &&
              parent.Graph().origins[operation.origin.value].site.value == site.value)
            return {owner, site, std::move(binding), {}, OpId{static_cast<std::uint32_t>(op)}};
        }
      }
      test::Check(false);
    }
    return {owner, site, std::get<CreationBinding>(BindCreation(*file, header, index, *lookup,
        parent.Method(), parent.Body(), parent.Normal().input.Proof().environments, site.value)), {}, {}};
  }
  FileFamily Family(bool phased_middle, bool caught) const {
    FileFamily family;
    family.members.push_back({Read({0}, false)});
    auto edge = Edge(family.members[0].function, {0}, family.members[0].function.Children().front());
    family.members.push_back({Read({1}, phased_middle), {}, std::move(edge)});
    for (auto site : family.members[1].function.Children()) {
      auto child = Edge(family.members[1].function, {1}, site);
      family.members.push_back({Read({2}, caught), {}, std::move(child)});
    }
    return family;
  }
};
void SignatureDemand(bool local,Access access) {
  Fixture fixture(Access::kNone,access,false,1,SourceContract::kLanguageSourceV1,Access::kNone,false,true,local);
  auto family=fixture.Family(false,false);auto& function=family.members[1].function;
  auto& values=function.Normal().values;const auto parameters=std::get<ParameterPlan>(BuildParameterPlan(values.graph,1));
  auto projected=DefaultBody::BuildCellParameter(values.graph,*values.environments,*values.cells,parameters,0);
  test::Check(std::holds_alternative<DefaultBody>(projected));
  function.SetDefaults(std::get<DefaultBody>(std::move(projected)));values.graph=function.Defaults()->Graph();
  const auto* retained = values.graph.ops.data();
  function.RetirePrivateInput();
  test::Check(function.Graph().ops.data() == retained);
  values.environments=std::get<ValueEnvironments>(BuildValueEnvironments(values.graph));
  values.cells=std::get<CellPlan>(BuildCellPlan(values.graph,*values.environments));
  const auto result=PlanFamilyCells(family);test::Check(std::holds_alternative<std::monostate>(result));
  const auto* cells=function.Cells();test::Check(cells&&cells->binding_demands.size()==1&&cells->demands.empty());
  const auto cell=FindCell(*cells,cells->binding_demands[0]);test::Check(cell.has_value());
  test::Check(std::holds_alternative<std::uint64_t>(VerifyCellPlan(values.graph,*values.environments,*cells)));
  const auto evaluated = BuildEvaluationPlan(values.graph, IncomingCells::kConditional,
      {}, {}, {}, {}, ClosureWrites::kLanguage, {}, {}, {}, nullptr, {}, {}, nullptr, {}, {}, cells->binding_demands);
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  const auto& evaluation = std::get<EvaluationPlan>(evaluated);
  test::Check(evaluation.cells && evaluation.cells->cells.binding_demands.size() == cells->binding_demands.size());
  test::Check(FindCell(evaluation.cells->cells, cells->binding_demands[0]) == cell);
  test::Check(FindCell(*cells, evaluation.cells->cells.binding_demands[0]) == cell);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(values.graph, evaluation)));
  const auto& child=family.members[2];const auto& edge=*child.incoming;
  const auto binding=BindCaptureCells(fixture.index,function.NormalCapture(),child.function.Capture(),edge.site,edge.creation);
  test::Check(std::holds_alternative<CaptureCells>(binding));const auto& proof=std::get<CaptureCells>(binding);
  test::Check(proof.targets.size()==1&&std::get<ParentCell>(proof.targets[0].target).cell==cell);
  const auto rebound = std::get<CapturedFunctionBinding>(BindCaptureEvaluation(fixture.index,
      function.NormalCapture(), child.function.Capture(), edge.site, edge.creation,
      proof, family.Owner({1}), family.Owner({2})));
  const auto split = std::get<DefaultFunctions>(PartitionDefaultFunctions(*function.Defaults(), {&rebound.binding, 1}));
  test::Check(split.body.empty() && split.signature.size() == 1);
  test::Check(split.signature[0].binding.captures == rebound.binding.captures);
  auto wrong_capture = split; ++wrong_capture.signature[0].binding.captures[0].value;
  test::Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(*function.Defaults(),
      {&rebound.binding, 1}, wrong_capture)) == DefaultSignatureError::kPlacement);

  test::Check(std::holds_alternative<std::uint64_t>(VerifyDefaultFunctions(*function.Defaults(), {&rebound.binding, 1}, split)));

  test::Check(std::holds_alternative<std::uint64_t>(VerifyCaptureCells(fixture.index,function.NormalCapture(),child.function.Capture(),edge.site,edge.creation,proof)));
  if(local) {
    test::Check(std::holds_alternative<AllocatedCell>(cells->binding_demands[0]));
    test::Check(function.Capture().Input().Captures().empty()&&cells->cells[cell->value].count==1);
  } else {
    test::Check(std::get<IncomingCell>(cells->binding_demands[0]).depth==CapturedDepth{0});
    test::Check(cells->cells[cell->value].count==0&&function.Capture().Input().Captures().size()==1);
    const auto& parent_edge=*family.members[1].incoming;
    test::Check(std::holds_alternative<CaptureCells>(BindCaptureCells(fixture.index,family.members[0].function.NormalCapture(),function.Capture(),parent_edge.site,parent_edge.creation)));
  }

  test::Check(std::holds_alternative<std::monostate>(PlanFamilyCells(family)));

  auto saved=std::move(*function.Defaults());function.Defaults().reset();
  test::Check(std::get<CaptureCellFailure>(PlanFamilyCells(family))==CaptureCellError::kCreation);
  function.SetDefaults(std::move(saved));test::Check(std::holds_alternative<std::monostate>(PlanFamilyCells(family)));
}
std::pair<std::uint64_t, std::size_t> SignaturePartition(unsigned count) {
  Fixture fixture(Access::kNone, Access::kNone, false, count,
      SourceContract::kLanguageSourceV1, Access::kNone, false, true);
  auto function = fixture.Read({1}, false);
  auto& values = function.Normal().values;
  const auto parameters = std::get<ParameterPlan>(BuildParameterPlan(values.graph, 1));
  const auto body = std::get<DefaultBody>(DefaultBody::BuildCellParameter(
      values.graph, *values.environments, *values.cells, parameters, 0));
  std::vector<FunctionBinding> bindings;
  for (const auto site : function.Children()) {
    // These are conditional family obligations, not invented source children.
    // Capture correspondence is exercised with actual rebound edges separately.
    const auto operation = values.graph.input.sites[site.value]; test::Check(operation.has_value());
    bindings.push_back({*operation, {static_cast<std::uint32_t>(bindings.size() + 1)}});
  }
  test::Check(bindings.size() == count);
  const auto built = PartitionDefaultFunctions(body, bindings);
  test::Check(std::holds_alternative<DefaultFunctions>(built));
  const auto& split = std::get<DefaultFunctions>(built);
  test::Check(split.body.size() == count - 1 && split.signature.size() == 1);
  test::Check(split.signature[0].parameter == ParameterId{0});
  test::Check(split.signature[0].binding.Key() == bindings[0].Key());
  const auto evaluated = BuildEvaluationPlan(body.Graph(), IncomingCells::kReject, split.body);
  test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
  const auto& evaluation = std::get<EvaluationPlan>(evaluated);
  test::Check(evaluation.functions.size() == split.body.size());
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(body.Graph(), evaluation)));
  test::Check(std::holds_alternative<EvaluationFailure>(BuildEvaluationPlan(
      body.Graph(), IncomingCells::kReject, bindings)));

  test::Check(std::holds_alternative<std::uint64_t>(VerifyDefaultFunctions(body, bindings, split)));

  test::Check(std::holds_alternative<DefaultFunctions>(PartitionDefaultFunctions(body, bindings)));

  test::Check(std::holds_alternative<std::uint64_t>(VerifyDefaultFunctions(body, bindings, split)));

  auto buffered = bindings; buffered.front().property = 0;
  test::Check(std::get<DefaultSignatureError>(PartitionDefaultFunctions(body, buffered)) == DefaultSignatureError::kPlacement);
  auto missing = bindings; missing.erase(missing.begin());
  test::Check(std::get<DefaultSignatureError>(PartitionDefaultFunctions(body, missing)) == DefaultSignatureError::kPlacement);
  auto duplicate = bindings; duplicate.insert(duplicate.begin(), bindings.front());
  test::Check(std::get<DefaultSignatureError>(PartitionDefaultFunctions(body, duplicate)) == DefaultSignatureError::kPlacement);
  auto wrong = split; wrong.signature[0].parameter = {1};
  test::Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(body, bindings, wrong)) == DefaultSignatureError::kPlacement);
  wrong = split; ++wrong.signature[0].binding.child.value;
  test::Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(body, bindings, wrong)) == DefaultSignatureError::kPlacement);
  wrong = split; wrong.signature[0].binding.captures.push_back({0});
  test::Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(body, bindings, wrong)) == DefaultSignatureError::kPlacement);
  wrong = split; wrong.body.push_back(wrong.signature[0].binding);
  test::Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(body, bindings, wrong)) == DefaultSignatureError::kPlacement);
  if (count > 1) {
    wrong = split; ++wrong.body[0].child.value;
    test::Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(body, bindings, wrong)) == DefaultSignatureError::kPlacement);
    std::swap(bindings[0], bindings[1]);
    test::Check(std::get<DefaultSignatureError>(PartitionDefaultFunctions(body, bindings)) == DefaultSignatureError::kPlacement);
  }
  return {split.signature.size() + split.body.size(),
      split.signature.capacity() * sizeof(split.signature[0]) + split.body.capacity() * sizeof(split.body[0])};
}
void Forwarding(bool phase, Access own, Access child, bool caught, CaptureDomain expected, unsigned creations = 1,
    SourceContract contract = SourceContract::kLanguageSourceV1, bool local_environment = false) {
  Fixture fixture(own, child, caught, creations, contract, Access::kNone, local_environment);
  auto family = fixture.Family(phase, caught);
  const auto original = family.members[1].function.Capture().OriginalInput().Captures();
  test::Check(original.size() == (own == Access::kNone ? 0U : 1U));
  if (phase) test::Check(family.members[1].function.Phase()->Body().tries.empty());
  if (caught) {
    const auto& strict = family.members[2].function;
    test::Check(strict.Phase() && !strict.Body().tries.empty());
    test::Check(strict.Capture().OriginalInput().Captures().front().domain == CaptureDomain::kLanguage);
  }
  const auto result = PlanFamilyCells(family);
  test::Check(std::holds_alternative<std::monostate>(result));
  const auto& middle = family.members[1].function;
  const auto uses = middle.Capture().Input().Captures();
  test::Check(uses.size() == 1 && uses.front().domain == expected);
  test::Check(uses.front().cell.depth == CapturedDepth{0});
  test::Check(middle.Cells()->demands.size() == creations);
  for (std::size_t i = 1; i < middle.Cells()->demands.size(); ++i)
    test::Check(middle.Cells()->demands[i - 1].creation != middle.Cells()->demands[i].creation);
  if (!original.empty()) test::Check(original.front().domain ==
      (own == Access::kGuarded ? CaptureDomain::kGuarded :
       CaptureDomain::kSourceAccess));
  const auto& edge = *family.members[1].incoming;
  const auto bound = BindCaptureCells(fixture.index, family.members[0].function.NormalCapture(),
      middle.Capture(), edge.site, edge.creation);
  if (expected == CaptureDomain::kLanguage) {
    // The refusal is the parent initialization obligation, not phase import.
    const auto& error = std::get<CaptureCellFailure>(bound);
    test::Check(error.kind == CaptureCellError::kInput);
    const auto& cause = std::get<CaptureFailure>(error.cause);
    test::Check(cause.kind == CaptureError::kScope && std::get<ScopeError>(cause.cause) == ScopeError::kInitialization);
    test::Check(cause.occurrence && cause.occurrence->ordinal == 0 &&
        cause.occurrence->requested == CaptureDomain::kLanguage && cause.occurrence->source);
    // A pure forward or strengthened local use points to its strict descendant,
    // never to the parent's creation PC or the forwarding function's entry.
    if (original.empty() || original.front().domain != CaptureDomain::kLanguage) {
      test::Check(cause.occurrence->source->method == abc::EntityOffset{kChild} &&
          cause.occurrence->source->pc && cause.occurrence->source->working_pc);
    }

  } else {
    const auto& cells = std::get<CaptureCells>(bound);
    test::Check(cells.deferred.size() == 1);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyCaptureCells(fixture.index,
        family.members[0].function.NormalCapture(), middle.Capture(), edge.site, edge.creation, cells)));
  }
  if (!phase && !original.empty()) {
    auto forged = *middle.Storage();
    forged.uses.front().domain = original.front().domain == CaptureDomain::kSourceAccess
        ? CaptureDomain::kGuarded : CaptureDomain::kDefined;
    const CaptureChild altered{CaptureFunction{middle.Normal().input, middle.Normal().values, &forged}};
    test::Check(std::get<CaptureCellFailure>(BindCaptureCells(fixture.index,
        family.members[0].function.NormalCapture(), altered, edge.site, edge.creation)) == CaptureCellError::kBinding);
  }
  test::Check(std::holds_alternative<std::monostate>(PlanFamilyCells(family)));
}
void RequirementLattice() {
  using D = CaptureDomain;
  constexpr D domains[]{D::kGuarded, D::kSourceAccess, D::kLanguage, D::kDefined};
  constexpr D joined[][4]{
      {D::kGuarded, D::kSourceAccess, D::kLanguage, D::kDefined},
      {D::kSourceAccess, D::kSourceAccess, D::kLanguage, D::kDefined},
      {D::kLanguage, D::kLanguage, D::kLanguage, D::kDefined},
      {D::kDefined, D::kDefined, D::kDefined, D::kDefined}};
  constexpr bool strengthens[][4]{{true, true, true, false}, {false, true, true, false},
      {false, false, true, false}, {false, false, false, true}};
  for (unsigned a = 0; a < std::size(domains); ++a)
    for (unsigned b = 0; b < std::size(domains); ++b) {
      test::Check(JoinCaptureRequirement(domains[a], domains[b]) == joined[a][b]);
      test::Check(StrengthensCaptureRequirement(domains[a], domains[b]) == strengthens[a][b]);
      for (auto c : domains)
        test::Check(JoinCaptureRequirement(JoinCaptureRequirement(domains[a], domains[b]), c) ==
            JoinCaptureRequirement(domains[a], JoinCaptureRequirement(domains[b], c)));
    }
}
void EntryDemand(Access own, Access initializer) {
  Fixture fixture(own, Access::kRead, false, 0, SourceContract::kLanguageSourceV1, initializer);
  auto family = fixture.Family(false, false);
  auto& function = family.members[1].function;
  auto& values = function.Normal().values;
  const auto parameters = std::get<ParameterPlan>(BuildParameterPlan(values.graph, 1));
  const auto candidates = std::get<DefaultCandidates>(FindDefaultCandidates(values.graph, parameters, 0));
  const bool guarded = initializer == Access::kGuarded;
  test::Check(candidates.capture && candidates.capture->guard.has_value() == guarded);
  auto projected = DefaultBody::BuildCaptured(values.graph, *values.environments, *values.cells, parameters, candidates, 0);
  test::Check(std::holds_alternative<DefaultBody>(projected));
  function.SetDefaults(std::get<DefaultBody>(std::move(projected)));
  values.graph = function.Defaults()->Graph();
  values.environments = std::get<ValueEnvironments>(BuildValueEnvironments(values.graph));
  // Same residual reconstruction as family default projection. The signature
  // and remaining body accesses retain their own domain requirements.
  values.cells.reset();
  test::Check(std::holds_alternative<std::monostate>(PlanFamilyCells(family)));
  test::Check(function.Cells()->entry_demands.size() == 1);
  const auto uses = function.Capture().Input().Captures();
  test::Check(!uses.empty());
  const auto& edge = *family.members[1].incoming;
  const auto binding = BindCaptureCells(fixture.index,
      family.members[0].function.NormalCapture(), function.Capture(), edge.site, edge.creation);
  if (guarded) {
    test::Check(uses.front().domain == CaptureDomain::kGuarded);
    if (own == Access::kRead) test::Check(uses.back().domain == CaptureDomain::kSourceAccess);
    const auto* cells = std::get_if<CaptureCells>(&binding);
    test::Check(cells && !cells->deferred.empty());
    return;
  }
  for (const auto& use : uses) test::Check(use.domain == CaptureDomain::kLanguage);
  const auto& error = std::get<CaptureCellFailure>(binding);
  test::Check(error.kind == CaptureCellError::kInput);
  const auto cause = std::get<CaptureFailure>(error.cause);
  test::Check(cause.kind == CaptureError::kScope && std::get<ScopeError>(cause.cause) == ScopeError::kInitialization);
}
void RetireNormalInputs() {
  Fixture fixture(Access::kRead, Access::kRead, false);
  auto first = fixture.Read({0}, false);
  auto sibling = fixture.Read({0}, false);
  const auto* sibling_ops = sibling.Graph().ops.data();
  const auto* sites = first.Graph().input.sites.data();
  const auto* values = first.Graph().input.values.data();
  const auto method = first.Method();
  const auto record = first.Record();
  test::Check(sites && values && first.Graph().ops.data() != sibling_ops);
  first.RetirePrivateInput();
  first.RetirePrivateInput();
  test::Check(first.Method() == method && first.Record() == record);
  auto retry = fixture.Read({0}, false);
  test::Check(retry.Graph().input.sites.data() == sites && retry.Graph().input.values.data() == values);
  test::Check(retry.Graph().input.sites == sibling.Graph().input.sites);
  test::Check(retry.Graph().input.values == sibling.Graph().input.values);
  test::Check(sibling.Graph().ops.data() == sibling_ops && !VerifyValueUses(sibling.Graph()));
  test::Check(!VerifyValueUses(retry.Graph()));
}
void MissingMapping() {
  Fixture fixture(Access::kRead, Access::kRead, true);
  auto family = fixture.Family(true, true);
  // Not a creation in the phased WORKING graph. This must fail typed instead
  // of silently dropping the descendant Language obligation.
  family.members[2].incoming->phase_operation = OpId{static_cast<std::uint32_t>(family.members[1].function.Graph().ops.size())};
  test::Check(std::get<CaptureCellFailure>(PlanFamilyCells(family)) == CaptureCellError::kCell);
}
void PrivateClosurePrefix() {
  enum class Exposure { kNone, kCall, kLoad, kSibling, kDebugger, kCatch };
  constexpr std::uint8_t kClosureSlot = 0x10;
  for (auto exposure : {Exposure::kNone, Exposure::kCall, Exposure::kLoad,
                        Exposure::kSibling, Exposure::kDebugger, Exposure::kCatch}) {
    // An arbitrary callback supplies the value of slot zero. Until it
    // commits, only the closure in slot one has access to this new frame.
    std::vector<std::uint8_t> code{Op(abc::Opcode::kNEWLEXENV_IMM8), 2};
    CreationCode(code, 1);
    code.insert(code.end(), {Op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), kClosureSlot});
    if (exposure == Exposure::kSibling) CreationCode(code, 1);
    if (exposure == Exposure::kDebugger) code.push_back(Op(abc::Opcode::kDEBUGGER));
    if (exposure == Exposure::kLoad)
      code.insert(code.end(), {Op(abc::Opcode::kLDLEXVAR_IMM4_IMM4), kClosureSlot});
    else if (exposure != Exposure::kCall)
      code.insert(code.end(), {Op(abc::Opcode::kLDA_V8), 3});
    const auto start = static_cast<std::uint32_t>(code.size());
    code.insert(code.end(), {Op(abc::Opcode::kCALLARG0_IMM8), 0, Op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0,
        Op(abc::Opcode::kLDLEXVAR_IMM4_IMM4), kClosureSlot, Op(abc::Opcode::kRETURN)});
    std::vector<std::uint8_t> recovery;
    if (exposure == Exposure::kCatch)
      recovery = {Op(abc::Opcode::kLDLEXVAR_IMM4_IMM4), kClosureSlot, Op(abc::Opcode::kRETURN)};
    Fixture fixture(Access::kNone, Access::kRead, false, 1, kSourceContract,
        Access::kNone, false, false, false, ProtectedBody{std::move(code), start, std::move(recovery)});
    const auto middle = fixture.Read({1}, true);
    const auto& phase = *middle.Phase();
    const auto prefix = std::get<PhasedCapturePrefixes>(BuildPhasedCapturePrefixes(
        *fixture.file, fixture.header, fixture.index, *fixture.lookup, fixture.index.methods[1], nullptr, phase));
    const auto& cells = phase.Locals().plan.cells;
    const auto target = std::find_if(cells.begin(), cells.end(), [](const auto& cell) { return !cell.slot.value; });
    test::Check(target != cells.end());
    const auto index = static_cast<std::size_t>(target - cells.begin());
    const bool accepted = index < prefix.initializations.size() && prefix.initializations[index];
    test::Check(accepted == (exposure == Exposure::kNone));
  }
}
}  // namespace
int main() {
  // Only the grandchild reads the cell. Discovery has no obligation for
  // the middle function until its child has forwarded the request.
  for (const auto object : {ForwardObject::kData, ForwardObject::kEscape}) {
    Fixture fixture(Access::kNone, Access::kRead, true, 1, kSourceContract, Access::kNone,
        false, false, false, {}, object);
    auto family = ReadFunctionFamily(*fixture.file, fixture.header, fixture.index,
        *fixture.lookup, *fixture.roles, *fixture.sites, {0}, fixture.identity);
    if (object == ForwardObject::kData) {
      const auto& members = std::get<FileFamily>(family).members;
      test::Check(members.size() == 3 && members.front().function.Normal().module_capture_prefix);
    } else {
      const auto& error = std::get<FamilyFileFailure>(family);
      test::Check(std::holds_alternative<CaptureCellFailure>(error.cause));
    }
  }
  PrivateClosurePrefix();
  RetireNormalInputs();
  std::pair<std::uint64_t, std::size_t> previous_partition{};
  for (auto count : {1U, 2U, 200U, 201U, 400U, 800U}) {
    const auto cost = SignaturePartition(count);
    if (count >= 400) {
      test::Check(cost.first < 3 * previous_partition.first);
      test::Check(cost.second < 3 * previous_partition.second);
    }
    previous_partition = cost;
  }
  for(bool local:{false,true})for(auto access:{Access::kRead,Access::kWrite})SignatureDemand(local,access);
  RequirementLattice();
  MissingMapping();
  for (const auto initializer : {Access::kGuarded, Access::kRead})
    for (const auto own : {Access::kNone, Access::kGuarded, Access::kRead}) EntryDemand(own, initializer);
  Forwarding(true, Access::kRead, Access::kRead, true, CaptureDomain::kLanguage);
  Forwarding(true, Access::kRead, Access::kWrite, true, CaptureDomain::kLanguage);
  Forwarding(false, Access::kGuarded, Access::kWrite, false, CaptureDomain::kSourceAccess);
  Forwarding(false, Access::kRead, Access::kRead, true, CaptureDomain::kLanguage);
  Forwarding(false, Access::kGuarded, Access::kGuarded, false, CaptureDomain::kGuarded);
  Forwarding(false, Access::kRead, Access::kGuarded, false, CaptureDomain::kSourceAccess);
  for (const auto contract : {SourceContract::kLanguageSourceV5, SourceContract::kLanguageSourceV1})
    for (const auto access : {Access::kRead, Access::kWrite})
      Forwarding(true, Access::kRead, access, true, CaptureDomain::kLanguage, 1, contract);
  Forwarding(true, Access::kRead, Access::kRead, true, CaptureDomain::kLanguage, 2,
      SourceContract::kLanguageSourceV1, true);
  for (const bool phase : {false, true}) {
    Forwarding(phase, Access::kNone, Access::kGuarded, false, CaptureDomain::kGuarded);
    Forwarding(phase, Access::kNone, Access::kWrite, false, CaptureDomain::kSourceAccess);
    Forwarding(phase, Access::kNone, Access::kRead, true, CaptureDomain::kLanguage, 2);
  }
  for (const auto count : {200U, 201U, 402U, 804U}) {
    Forwarding(true, Access::kNone, Access::kWrite, false, CaptureDomain::kSourceAccess, count);
  }
}

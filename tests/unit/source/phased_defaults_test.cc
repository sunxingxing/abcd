// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/family_file.h"
#include "../../../src/source/module_aliases.h"
#include "../../../src/source/runtime_name.h"
#include "analysis/ssa_fixture.h"

#include "abcd/analysis/exception_modules.h"
#include <algorithm>

using namespace abcd;
using namespace abcd::source;
using test::Check;
namespace {
template <class T, class... E>
T Take(std::variant<T, E...> v) {
  Check(std::holds_alternative<T>(v));
  return std::get<T>(std::move(v));
}
void LocalModuleDefault() {
  using namespace analysis;
  using abc::Opcode;
  const auto op = [](Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr auto guard = Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16;
  // async function read(x = limit) { return x; }
  auto body = test::Body({op(Opcode::kLDUNDEFINED), op(Opcode::kSTRICTEQ_IMM8_V8), 0, 0,
      op(Opcode::kJEQZ_IMM8), 10, op(Opcode::kLDLOCALMODULEVAR_IMM8), 2,
      op(guard), static_cast<std::uint8_t>(static_cast<std::uint16_t>(guard) >> 8), 3, 0,
      op(Opcode::kSTA_V8), 0, op(Opcode::kLDA_V8), 0, op(Opcode::kRETURN)});
  const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  RouteInputIdentity identity{};
  identity.profile = abc::ProfileId::kDynamic1206;
  const auto flow = Take<ExceptionFlow>(BuildExceptionFlow(body, identity.profile, frame.registers));
  const auto ssa = Take<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  std::vector<EntryValueFact> entries;
  for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& v = ssa.Values()[i];
    if (std::holds_alternative<abc::RegisterId>(v.slot) && std::holds_alternative<MethodEntry>(v.origin))
      entries.push_back({{i}, ValueKinds::Language()});
  }
  const auto modules = Take<ExceptionModules>(ProveExceptionModules(flow, ssa));
  const auto env = Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto values = Take<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, entries, PendingExceptionValues::kLanguage, modules.loads));
  const auto proof = Take<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = Take<ValueProgram>(ImportPhasedValues(input));
  const auto regions = Take<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto guards = Take<ModuleGuards>(BuildPhasedModuleGuards(input, graph));
  Check(guards.pairs.size() == 1 && guards.pairs.front().guard);
  const auto& pair = guards.pairs.front();
  const auto read = std::get<ValueModuleRead>(graph.ops[pair.read.value].operation);
  ModuleAliases aliases{};
  aliases.identity = identity;
  aliases.owner = {3};
  const ModuleSymbol target{aliases.owner, {6}};
  aliases.evaluations.push_back({pair, read, target});
  PhasedParameterSource source{identity, {}, CallableKind::kAsyncFunction, graph, input, regions, nullptr};
  const auto prove = [&] { return Take<PhasedParameterCertificate>(ProvePhasedParameterDefaults(source, body, frame, 0)); };
  Check(prove().defaults.empty());
  source.modules = &aliases;
  const auto good = prove();
  Check(good.defaults.size() == 1);
  const auto& fallback = std::get<PhasedModuleRead>(good.defaults.front().fallback);
  Check(fallback.read == pair.read && fallback.guard == pair.guard && fallback.target == target);
  Take<std::uint64_t>(VerifyPhasedParameterDefaults(source, body, frame, good));
  auto changed = good;
  std::get<PhasedModuleRead>(changed.defaults.front().fallback).target.symbol = {7};
  Check(std::holds_alternative<PhasedParameterError>(VerifyPhasedParameterDefaults(source, body, frame, changed)));
  aliases.evaluations[0].pair.approximate = true;
  Check(prove().defaults.empty());
  aliases.evaluations[0].pair = pair;
  aliases.evaluations[0].pair.guard.reset();
  Check(prove().defaults.empty());
  aliases.evaluations[0].pair = pair;
  aliases.evaluations[0].target.owner = {4};
  Check(prove().defaults.empty());
}
void BooleanDefault(std::uint8_t value, bool invert, bool barrier = false) {
  using namespace analysis;
  using abc::Opcode;
  const auto op = [](Opcode code) { return static_cast<std::uint8_t>(code); };
  // The missing arm materializes its predicate in two separate stores.
  auto body = test::Body({op(Opcode::kLDUNDEFINED), op(Opcode::kSTRICTEQ_IMM8_V8), 0, 0,
      op(Opcode::kJEQZ_IMM8), 18, op(Opcode::kLDAI_IMM32), value, 0, 0, 0,
      op(Opcode::kISTRUE), op(invert ? Opcode::kJNEZ_IMM8 : Opcode::kJEQZ_IMM8), 7,
      op(barrier ? Opcode::kDEBUGGER : Opcode::kLDTRUE), op(Opcode::kSTA_V8), 0, op(Opcode::kJMP_IMM8), 5,
      op(Opcode::kLDFALSE), op(Opcode::kSTA_V8), 0, op(Opcode::kLDA_V8), 0, op(Opcode::kRETURN)});
  const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  RouteInputIdentity identity{};
  identity.profile = abc::ProfileId::kDynamic1206;
  const auto flow = Take<ExceptionFlow>(BuildExceptionFlow(body, identity.profile, frame.registers));
  const auto ssa = Take<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
  std::vector<EntryValueFact> entries;
  for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& v = ssa.Values()[i];
    if (std::holds_alternative<abc::RegisterId>(v.slot) && std::holds_alternative<MethodEntry>(v.origin))
      entries.push_back({{i}, ValueKinds::Language()});
  }
  const auto env = Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto values = Take<ExceptionValueFlow>(ExceptionValueFlow::Build(
      flow, ssa, entries, PendingExceptionValues::kLanguage));
  const auto proof = Take<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, proof, frame};
  const auto graph = Take<ValueProgram>(ImportPhasedValues(input));
  const auto regions = Take<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const PhasedParameterSource source{identity, {}, CallableKind::kFunction, graph, input, regions, nullptr};
  const auto result = ProvePhasedParameterDefaults(source, body, frame, 0);
  if (barrier) {
    const auto* reduced = std::get_if<PhasedParameterCertificate>(&result);
    Check(!reduced || reduced->defaults.empty());
    return;
  }
  auto good = Take<PhasedParameterCertificate>(result);
  Check(good.defaults.size() == 1);
  const bool expected = (value != 0) != invert;
  Check(std::get<SpecialValue>(good.defaults[0].fallback) == (expected ? SpecialValue::kTrue : SpecialValue::kFalse));
  Take<std::uint64_t>(VerifyPhasedParameterDefaults(source, body, frame, good));
  auto altered = body;
  altered.instructions[5].decoded.opcode = invert ? Opcode::kJEQZ_IMM8 : Opcode::kJNEZ_IMM8;
  Check(std::holds_alternative<PhasedParameterError>(VerifyPhasedParameterDefaults(source, altered, frame, good)));
  good.defaults[0].fallback = expected ? SpecialValue::kFalse : SpecialValue::kTrue;
  Check(std::holds_alternative<PhasedParameterError>(VerifyPhasedParameterDefaults(source, body, frame, good)));
}
}  // namespace
int main(int argc, char** argv) {
  Check(argc == 2);
  LocalModuleDefault();
  for (bool invert : {false, true}) {
    BooleanDefault(0, invert);
    BooleanDefault(1, invert);
    BooleanDefault(17, invert);
    BooleanDefault(0, invert, true);
  }
  auto file =
      Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
  auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  auto header = Take<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  auto index = Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  auto lookup =
      Take<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  auto roles = Take<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  auto functions = Take<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  auto identity = MakeRouteInputIdentity(hash, header);
  identity.contract = SourceContract::kLanguageSourceV2;
  unsigned tested = 0, captured = 0, with_iterator = 0;
  for (const auto& method : index.methods) {
    const auto name = RuntimeName(method);
    if (name != "plain" && name != "captured" && name != "multiple" &&
        name != "scale200" && name != "scale201" && name != "scale400" &&
        name != "scale800" && name != "gather")
      continue;
    const bool iterator_defaults = name == "gather";
    auto method_identity = identity;
    if (iterator_defaults) method_identity.contract = kSourceContract;
    const auto sites = functions.Find(method.offset);
    Check(sites.count == 1);
    FunctionContext context{Take<CreationTreeContext>(
        CreationTreeContext::Resolve(*file, header, index, lookup, roles,
                                     functions, sites.first, method_identity))};
    std::optional<RecordModuleContext> record_module;
    std::optional<PhasedModuleBinding> modules;
    if (iterator_defaults) {
      const auto record = std::ranges::find(index.records, method.owner_offset,
                                           &abc::RecordInfo::offset);
      Check(record != index.records.end());
      record_module.emplace(Take<RecordModuleContext>(ReadRecordModuleContext(
          *file, header, index, *record, abc::FilePackaging::kMerged)));
      modules.emplace(PhasedModuleBinding{*file, header, index, *record_module, {}});
    }
    auto input = Take<FilePhasedFunction>(
        FilePhasedFunction::Read(*file, header, index, context,
                                 modules ? &*modules : nullptr));
    const auto owner = input.ParameterDefaults();
    Check(owner != nullptr);
    const auto good = owner->Evidence();
    const auto check = [&](const PhasedParameterCertificate& c) {
      return VerifyPhasedParameterDefaults(owner->Original(), owner->Body(),
                                           owner->Frame(), c);
    };
    const auto verified = Take<std::uint64_t>(check(good));
    if (iterator_defaults) {
      const auto protocol = input.Phases().ForOfInput();
      Check(protocol && &protocol->body == &input.Body());
      Check(!owner->Original().control && good.defaults.size() == 3);
      const auto replay = Take<PhasedParameterCertificate>(
          ProvePhasedParameterDefaults(owner->Original(), owner->Body(),
                                      owner->Frame(), good.length));
      Check(replay.prefix == good.prefix && replay.defaults.size() == good.defaults.size());
      auto copied = owner->Body();
      Take<std::uint64_t>(VerifyPhasedParameterDefaults(
          owner->Original(), copied, owner->Frame(), good));
      copied.instructions.pop_back();
      Check(std::get<PhasedParameterError>(VerifyPhasedParameterDefaults(
                owner->Original(), copied, owner->Frame(), good)) ==
            PhasedParameterError::kInput);
      const auto residual = Take<PhasedParameterResidual>(owner->Residual());
      Check(residual.body.instructions.size() ==
            owner->Body().instructions.size());
      ++with_iterator;
      continue;
    }
    const auto residual = Take<PhasedParameterResidual>(owner->Residual());
    const auto& original = owner->Body();
    for (const auto& d : good.defaults) {
      const auto& branch = residual.body.instructions[d.decision.value];
      const auto& immediate = branch.decoded.operands[0];
      const auto mask = immediate.width_bits == 64
                            ? UINT64_MAX
                            : (std::uint64_t{1} << immediate.width_bits) - 1;
      Check(branch.decoded.branch_delta.has_value() &&
            immediate.raw_bits ==
                (static_cast<std::uint64_t>(*branch.decoded.branch_delta) &
                 mask));
    }
    auto bad = good;
    ++bad.defaults.front().ordinal;
    Check(std::get<PhasedParameterError>(check(bad)) ==
          PhasedParameterError::kOrdinal);
    bad = good;
    std::swap(bad.defaults.front().provided, bad.defaults.front().missing);
    Check(std::get<PhasedParameterError>(check(bad)) ==
          PhasedParameterError::kDecision);
    bad = good;
    ++bad.defaults.front().entry.value;
    Check(std::get<PhasedParameterError>(check(bad)) ==
          PhasedParameterError::kCorrespondence);
    if (!good.defaults.front().initialized.empty()) {
      bad = good;
      ++bad.defaults.front().initialized.front().value;
      Check(std::get<PhasedParameterError>(check(bad)) ==
            PhasedParameterError::kCorrespondence);
    }
    if (!good.defaults.front().captures.empty()) {
      bad = good;
      ++bad.defaults.front().captures.front().commit.value;
      Check(std::get<PhasedParameterError>(check(bad)) ==
            PhasedParameterError::kCapture);
      ++captured;
    }
    const auto exact =
        Take<PhasedParameterCertificate>(ProvePhasedParameterDefaults(
            owner->Original(), owner->Body(), owner->Frame(), good.length));
    Check(exact.prefix == good.prefix && exact.defaults.size() == good.defaults.size() &&
          exact.length_marker == good.length_marker && exact.formals == good.formals);
    std::cout << *name << " defaults=" << good.defaults.size()
              << " instructions=" << owner->Body().instructions.size()
              << " prefix=" << exact.prefix.size() << '\n';
    ++tested;
  }
  Check((tested == 3 && captured == 1 && with_iterator == 0) ||
        (tested == 1 && captured == 0 && with_iterator == 0) ||
        (tested == 0 && captured == 0 && with_iterator == 1));
}
